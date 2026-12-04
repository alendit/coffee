"""Run the production flash stream and source decoder in pinned MicroPython.

COFFEE_MICROPYTHON_DIR=/path/to/uiflow/micropython python -m unittest \
    tools.test_embedded_release
"""
import hashlib
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

from tools import build_release_bundle as builder, release_payload


ROOT = Path(__file__).resolve().parents[1]


@unittest.skipUnless(os.environ.get("COFFEE_MICROPYTHON_DIR"),
                     "set COFFEE_MICROPYTHON_DIR to the pinned UIFlow MicroPython")
class EmbeddedReleaseTests(unittest.TestCase):
    def test_native_streams_and_frozen_source_decoder(self):
        micropython = Path(os.environ["COFFEE_MICROPYTHON_DIR"]).resolve()
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            module = root / "modules" / "release"
            module.mkdir(parents=True)
            native = ROOT / "firmware" / "native_transport"
            files = builder.release_sources(ROOT)
            files["controller/brew/algorithm.so"] = b"\x7fELF\0binary\xff\0"
            packed = builder.embedded_sources(files)
            payload, release_id, _ = release_payload.build_payload(packed)
            (module / "payload.c").write_text(
                release_payload.render_c_source(payload, release_id) +
                'const char coffee_firmware_version[] = "test";\n'
                'const char coffee_firmware_version_marker[] = '
                '"COFFEE_FIRMWARE_VERSION:test";\n')
            # The warmed pinned checkout may include Coffee's ESP startup
            # instrumentation. It has no hardware/RTC owner in the Unix port.
            (module / "host_diagnostics.c").write_text(
                '#include <stdbool.h>\n'
                'bool coffee_startup_diagnostics_compile_enter(const char *p) '
                '{ (void)p; return false; }\n'
                'void coffee_startup_diagnostics_compile_return(const char *p) '
                '{ (void)p; }\n')
            (module / "micropython.mk").write_text(
                'SRC_USERMOD_C += %s/coffee_release.c\n'
                'SRC_USERMOD_LIB_C += %s/release_asset.c\n'
                'SRC_USERMOD_LIB_C += $(USERMOD_DIR)/payload.c\n'
                'SRC_USERMOD_LIB_C += $(USERMOD_DIR)/host_diagnostics.c\n'
                'CFLAGS_USERMOD += -I%s\n' % (native, native, native))
            manifest = root / "manifest.py"
            manifest.write_text('freeze_as_mpy(%r, "release_assets.py")\n' %
                                str(ROOT / "firmware"))
            build = root / "build"
            command = ["make", "-C", str(micropython / "ports" / "unix"),
                "-j4", "BUILD=" + str(build), "VARIANT=standard",
                "USER_C_MODULES=" + str(root / "modules"),
                "FROZEN_MANIFEST=" + str(manifest),
                "MICROPY_PY_BTREE=0", "MICROPY_PY_FFI=0", "MICROPY_PY_SSL=0"]
            compiled = subprocess.run(command, capture_output=True, text=True,
                                      timeout=300)
            self.assertEqual(compiled.returncode, 0,
                             compiled.stdout[-5000:] + compiled.stderr[-5000:])
            # Verify every generated index entry against its original bytes,
            # including compressed source, empty EOF reads and binary data.
            expected = {name: (len(data), hashlib.sha256(data).hexdigest())
                        for name, data in packed.items()}
            guest = root / "check.py"
            guest.write_text('''import sys, hashlib, binascii
sys.path.insert(0, ".frozen")
import coffee_release, release_assets
assert coffee_release.release_id() == %r
assert coffee_release.version() == "test"
for path, (size, digest) in %r.items():
    with coffee_release.open(path) as f:
        assert f.tell() == 0
        f.seek(0, 2)
        assert f.tell() == size
        assert f.read(1) == b""
        f.seek(0)
        data = bytearray(size)
        assert f.readinto(data) == size
        assert binascii.hexlify(hashlib.sha256(data).digest()).decode() == digest
        f.seek(-min(size, 3), 2)
        assert f.read() == data[-3:]
    try:
        f.read(1)
        raise AssertionError("closed stream remained readable")
    except OSError:
        pass
try:
    coffee_release.open("browser/missing")
    raise AssertionError("missing asset opened")
except OSError:
    pass
for path, (size, digest) in %r.items():
    source = release_assets.source_bytes(path.split("/")[-1], size)
    assert len(source) == size
    assert binascii.hexlify(hashlib.sha256(source).digest()).decode() == digest
assert len(release_assets.source_bytes("display_ui.py", 12)) == 13
print("embedded streams and frozen source decoder passed")
''' % (release_id, expected,
       {name: (len(data), hashlib.sha256(data).hexdigest())
        for name, data in files.items() if name.endswith(".py")}))
            # No controller directory or extracted asset exists at runtime.
            checked = subprocess.run([str(build / "micropython"), str(guest)],
                                     cwd=root, capture_output=True, text=True,
                                     timeout=30)
            self.assertEqual(checked.returncode, 0, checked.stdout + checked.stderr)
            self.assertIn("embedded streams and frozen source decoder passed",
                          checked.stdout)


if __name__ == "__main__":
    unittest.main()
