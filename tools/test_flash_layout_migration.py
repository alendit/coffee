"""Exercise the actual pinned LittleFS and NVS formats during migration."""
import binascii
import hashlib
import json
import os
from pathlib import Path
import struct
import subprocess
import tempfile
import unittest

from tools import migrate_flash_layout as migration, ota_layout
from tools import test_atomic_release as atomic_test_support


@unittest.skipUnless(os.environ.get("COFFEE_BUILD_WORKSPACE"),
                     "set COFFEE_BUILD_WORKSPACE to the pinned build workspace")
class FlashLayoutMigrationTests(unittest.TestCase):
    def test_real_filesystem_and_nvs_survive_relayout(self):
        workspace = Path(os.environ["COFFEE_BUILD_WORKSPACE"])
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            config = root / "config"
            config.mkdir()
            (config / "hardware.json").write_text('{"schema":"configuration"}')
            (config / "coffee_secrets.py").write_text('SSID="private fixture"\n')
            (config / "workspace_secrets.py").write_text('TOKEN="private fixture"\n')
            (config / "user-ui").mkdir()
            for index in range(3):
                (config / "user-ui" / ("source-%d.py" % index)).write_bytes(bytes([index]) * 20480)
            for name in (".coffee-boot.log", ".coffee-boot.previous.log"):
                (config / name).write_bytes(b"journal\n" * 2341)
            (config / "user-ui/state0.json").write_text('{"state":"override"}')
            for cache in ("releases", "browser"):
                (config / cache).mkdir()
                (config / cache / "old-cache").write_bytes(b"retired" * 100000)
            image = root / "old-user.bin"
            packed = subprocess.run([str(workspace / "uiflow/tools/littlefs/prebuilt/littlefs2"),
                "-c", "-b", "cores3", "-i", str(config), "-o", str(image), "-s", "0x3be000"],
                capture_output=True)
            self.assertEqual(packed.returncode, 0, packed.stderr)
            parser = migration.load_module("migration_test_nvs", workspace /
                "esp-idf/components/nvs_flash/nvs_partition_tool/nvs_parser.py")
            blob = root / "slots.bin"
            blob.write_bytes(b"old authority" * 400)
            csv = root / "nvs.csv"
            csv.write_text("key,type,encoding,value\ncoffee,namespace,,\n"
                "target,data,i32,940\nslots,data,string,keep this other namespace\n"
                "coffee_usb_poc,namespace,,\nslots,file,binary,%s\n" % blob)
            nvs = root / "nvs.bin"
            python = next((workspace / "idf-tools/python_env").glob("*/bin/python"))
            generated = subprocess.run([str(python), "-m", "esp_idf_nvs_partition_gen",
                "generate", str(csv), str(nvs), "0x6000"], capture_output=True)
            self.assertEqual(generated.returncode, 0, generated.stderr)
            before = nvs.read_bytes()
            after, erased = migration.clear_ota_authority(before, parser)
            self.assertGreater(erased, 1, "both blob chunks and their index must be erased")
            original = parser.NVS_Partition("old", bytearray(before))
            edited = parser.NVS_Partition("new", bytearray(after))
            retained_before = [(p.start_address, e.index, bytes(e.raw))
                for p in original.pages for e in p.entries if e.state == "Written" and
                not (e.metadata["namespace"] == 2 and e.key == "slots")]
            retained_after = [(p.start_address, e.index, bytes(e.raw))
                for p in edited.pages for e in p.entries if e.state == "Written"]
            self.assertEqual(retained_before, retained_after)
            changed = {i for i, (a, b) in enumerate(zip(before, after)) if a != b}
            self.assertTrue(all(32 <= i % 4096 < 64 for i in changed))

            parts = migration.load_module("migration_test_partitions", workspace /
                "esp-idf/components/partition_table/gen_esp32part.py")
            legacy = parts.PartitionTable.from_csv("""nvs,data,nvs,0x9000,0x6000,
phy_init,data,phy,0xf000,0x1000,
ota_0,app,ota_0,0x10000,0x990000,
sys,data,fat,0x9a0000,0x100000,
ota_1,app,ota_1,0xaa0000,0x100000,
vfs,data,fat,0xba0000,0x3be000,
otadata,data,ota,0xf5e000,0x2000,
storage,data,spiffs,0xf60000,0xa0000,
""")
            backup = bytearray(b"\xff" * ota_layout.FLASH_BYTES)
            table = legacy.to_binary()
            backup[0x8000:0x8000 + len(table)] = table
            backup[0x9000:0xf000] = before
            backup[0xf000:0x10000] = b"R" * 4096
            backup[0xba0000:0xf5e000] = image.read_bytes()
            flash = root / "flash.bin"
            flash.write_bytes(backup)
            digest = hashlib.sha256(backup).hexdigest()
            bundle = root / "bundle"
            atomic_test_support.AtomicReleaseTests()._bundle(bundle, personalized=False)
            output = root / "private-migration"
            report = migration.prepare(bundle, flash, workspace, output)
            self.assertEqual(report["source_backup_sha256"], digest)
            self.assertEqual(hashlib.sha256(flash.read_bytes()).hexdigest(), digest)
            target = (output / "bootstrap.bin").read_bytes()
            self.assertEqual(target[0x9000:0xf000], after)
            self.assertEqual(target[0xf000:0x10000], b"R" * 4096)
            self.assertEqual(len(target), 0xf60000, "preserved storage is outside the write")
            seq, _, state, crc = struct.unpack("<I20sII", target[0xf5e000:0xf5e020])
            self.assertEqual((seq, state), (1, 2))
            self.assertEqual(crc, binascii.crc32(struct.pack("<I", seq), 0xffffffff) & 0xffffffff)
            self.assertEqual((output / "bootstrap/user-fs.bin").stat().st_size, 0x4e000)
            self.assertIn("verified 9 files", report["configuration_verification"])
            self.assertEqual((output / "bootstrap.bin").stat().st_mode & 0o777, 0o600)
            self.assertTrue(json.loads((output / "manifest.json").read_text())["personalized"])
            resizer = root / "resize"
            migration.build_resizer(workspace, resizer)
            undersized = root / "too-small.bin"
            failed = subprocess.run([str(resizer), str(image), str(undersized), "0x10000"],
                                    capture_output=True)
            self.assertNotEqual(failed.returncode, 0)
            self.assertFalse(undersized.exists(), "an incomplete configuration must not be emitted")
            self.assertEqual(hashlib.sha256(flash.read_bytes()).hexdigest(), digest)


if __name__ == "__main__":
    unittest.main()
