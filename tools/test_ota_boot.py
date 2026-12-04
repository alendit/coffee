"""Host checks for id-selected release extraction and rollback preservation."""

import importlib.util
import binascii
import struct as host_struct
import sys
from pathlib import Path
import tempfile
import types
import unittest
from unittest import mock

from tools import release_payload
from tools.release_payload import build_payload


ROOT = Path(__file__).resolve().parents[1]
BOOT_SUPPORT = ROOT / "firmware" / "ota" / "ota_boot.py"


class FakeRelease:
    def __init__(self, payload, release_id):
        self.payload = payload
        self.identity = release_id
        self.fail_after = None
        self.maximum_read = 0

    def release_id(self):
        return self.identity

    def size(self):
        return len(self.payload)

    def read(self, offset, length):
        self.maximum_read = max(self.maximum_read, length)
        if self.fail_after is not None and offset >= self.fail_after:
            raise OSError("injected release read failure")
        return self.payload[offset:offset + length]


class OtaBootTests(unittest.TestCase):
    def load_boot(self, release, root):
        spec = importlib.util.spec_from_file_location("coffee_ota_boot", BOOT_SUPPORT)
        module = importlib.util.module_from_spec(spec)
        fake_module = types.SimpleNamespace(
            release_id=release.release_id, size=release.size, read=release.read)
        micro_struct = types.SimpleNamespace(
            pack=host_struct.pack,
            unpack=host_struct.unpack,
            calcsize=host_struct.calcsize,
        )
        self.assertFalse(hasattr(micro_struct, "Struct"))
        with mock.patch.dict(sys.modules, {"coffee_release": fake_module,
                                           "struct": micro_struct,
                                           "ubinascii": binascii}):
            spec.loader.exec_module(module)
        module._ROOT = str(root / "flash" / "releases")
        return module

    def test_payload_larger_than_one_megabyte_installs_in_bounded_chunks(self):
        with tempfile.TemporaryDirectory(prefix="coffee-ota-large-release-") as directory:
            root = Path(directory)
            path = "controller/main.py"
            path_bytes = path.encode("utf-8")
            content = b"x" * (release_payload.MAX_PAYLOAD_BYTES -
                release_payload.ENTRY.size - len(path_bytes))
            self.assertGreater(len(content), 1024 * 1024)
            payload, release_id, _ = build_payload({path: content})
            release = FakeRelease(payload, release_id)
            boot = self.load_boot(release, root)
            installed = Path(boot.install())
            self.assertEqual((installed / path).stat().st_size, len(content))
            self.assertEqual((installed / path).read_bytes(), content)
            self.assertLessEqual(release.maximum_read, boot._CHUNK_BYTES)

    def test_extraction_keeps_ordinary_edits_and_launcher_uses_selected_main(self):
        with tempfile.TemporaryDirectory(prefix="coffee-ota-boot-") as directory:
            root = Path(directory)
            marker = root / "ran-main.txt"
            files = {
                "controller/boot.py": b"boot_value = 'release-a'\n",
                "controller/main.py": (
                    "with open(%r, 'w') as output:\n"
                    "    output.write('release-a')\n" % str(marker)).encode(),
                "controller/workspace.py": b"workspace = 'release-a'\n",
                "browser/index.html": b"<html>release-a</html>\n",
            }
            payload, release_id, _ = build_payload(files)
            boot = self.load_boot(FakeRelease(payload, release_id), root)
            release = Path(boot.install())
            self.assertEqual((release / "controller" / "main.py").read_bytes(),
                             files["controller/main.py"])
            edited = release / "controller" / "workspace.py"
            edited.write_bytes(b"workspace = 'human edit'\n")
            original_path = list(sys.path)
            try:
                boot.run("main.py")
            finally:
                sys.path[:] = original_path
            self.assertEqual(marker.read_text(), "release-a")
            self.assertEqual(boot.install(), str(release))
            self.assertEqual(edited.read_bytes(), b"workspace = 'human edit'\n")
            self.assertEqual((release / ".installed").read_text(), release_id + "\n")

    def test_failed_new_release_extraction_leaves_old_release_available(self):
        with tempfile.TemporaryDirectory(prefix="coffee-ota-retry-") as directory:
            root = Path(directory)
            old_payload, old_id, _ = build_payload({
                "controller/main.py": b"version = 'old'\n",
                "browser/index.html": b"old UI\n",
            })
            old_boot = self.load_boot(FakeRelease(old_payload, old_id), root)
            old_dir = Path(old_boot.install())

            new_payload, new_id, _ = build_payload({
                "controller/main.py": b"version = 'new'\n",
                "browser/index.html": b"new UI\n",
            })
            new_release = FakeRelease(new_payload, new_id)
            new_boot = self.load_boot(new_release, root)
            new_release.fail_after = (
                new_boot._HEADER_SIZE + new_boot._ENTRY_SIZE)
            with self.assertRaisesRegex(OSError, "injected"):
                new_boot.install()
            self.assertTrue((old_dir / ".installed").is_file())
            self.assertEqual((old_dir / "controller" / "main.py").read_bytes(),
                             b"version = 'old'\n")
            self.assertFalse((Path(new_boot._ROOT) / new_id).exists())

            new_release.fail_after = None
            new_dir = Path(new_boot.install())
            self.assertEqual((new_dir / "controller" / "main.py").read_bytes(),
                             b"version = 'new'\n")
            self.assertTrue((old_dir / ".installed").is_file())


if __name__ == "__main__":
    unittest.main()
