"""Prepare a private compact-layout USB bundle from a full flash backup.

This command works offline. It never opens a device or performs a flash write.
"""
import argparse
import binascii
import importlib.util
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
from tools import ota_bundle, ota_layout
LEGACY_VFS = (0xBA0000, 0x3BE000)


def load_module(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def clear_ota_authority(raw, parser):
    """Erase the old slots key using IDF's parsed entry/bitmap representation.

    All settings and entry contents remain byte-identical. Only the two-bit
    states of slots entries (including blob chunks) change Written -> Erased.
    """
    partition = parser.NVS_Partition("nvs", bytearray(raw))
    namespaces = set()
    for page in partition.pages:
        if not page.is_empty and page.header["crc"]["original"] != page.header["crc"]["computed"]:
            raise ValueError("NVS page checksum mismatch")
        for entry in page.entries:
            if entry.state == "Written" and entry.metadata["namespace"] == 0 and \
                    entry.key == "coffee_usb_poc":
                namespaces.add(entry.data["value"])
    result = bytearray(raw)
    removed = 0
    for page in partition.pages:
        for entry in page.entries:
            if entry.state != "Written" or entry.metadata["namespace"] not in namespaces or \
                    entry.key != "slots":
                continue
            crc = entry.metadata["crc"]
            if crc["original"] != crc["computed"]:
                raise ValueError("OTA authority entry checksum mismatch")
            for index in range(entry.index, entry.index + entry.metadata["span"]):
                if index >= 126:
                    raise ValueError("OTA authority entry extends beyond its NVS page")
                offset = page.start_address + 32 + index // 4
                result[offset] &= ~(3 << (2 * (index % 4)))
            removed += 1
    return bytes(result), removed


def build_resizer(workspace, output):
    littlefs = Path(workspace) / "uiflow/micropython/lib/littlefs"
    subprocess.run(["cc", "-std=c99", "-O2", "-Wall", "-Wextra", "-Werror",
        "-DLFS2_NO_DEBUG", "-DLFS2_NO_WARN", "-DLFS2_NO_ERROR", "-I", str(littlefs),
        str(ROOT / "tools/littlefs_resize.c"), str(littlefs / "lfs2.c"),
        str(littlefs / "lfs2_util.c"), "-o", str(output)], check=True,
        capture_output=True)


def prepare(bundle, backup, workspace, output):
    deploy = load_module("coffee_deploy_migration", ROOT / "tools/deploy-workspace.py")
    bundle, manifest = deploy.validate_bundle(bundle)
    backup = Path(backup).resolve()
    data = backup.read_bytes()
    if len(data) != ota_layout.FLASH_BYTES:
        raise ValueError("migration requires an exact full 16 MiB flash backup")
    workspace = Path(workspace).resolve()
    partitions = load_module("coffee_migration_partitions", workspace /
        "esp-idf/components/partition_table/gen_esp32part.py")
    table = partitions.PartitionTable.from_binary(data[0x8000:0x9000])
    old = {part.name: (part.offset, part.size) for part in table}
    if old.get("vfs") != LEGACY_VFS or any(
            old.get(name) != ota_layout.EXPECTED[name][2:]
            for name in ("nvs", "phy_init", "otadata", "storage")):
        raise ValueError("backup is not the supported pre-frozen Coffee flash layout")
    output = Path(output).resolve()
    if output == bundle or bundle in output.parents or output.exists():
        raise ValueError("migration output must be a new directory outside the input bundle")
    parser = load_module("coffee_migration_nvs", workspace /
        "esp-idf/components/nvs_flash/nvs_partition_tool/nvs_parser.py")
    nvs_offset, nvs_size = old["nvs"]
    nvs, erased = clear_ota_authority(data[nvs_offset:nvs_offset + nvs_size], parser)
    output.mkdir(mode=0o700, parents=True)
    os.chmod(output, 0o700)
    shutil.copytree(bundle, output, dirs_exist_ok=True)
    with tempfile.TemporaryDirectory(dir=output) as temporary:
        temporary = Path(temporary)
        original = temporary / "old-user.bin"
        offset, size = old["vfs"]
        original.write_bytes(data[offset:offset + size])
        resizer = temporary / "littlefs-resize"
        build_resizer(workspace, resizer)
        resized = output / "bootstrap/user-fs.bin"
        completed = subprocess.run([str(resizer), str(original), str(resized),
            hex(ota_layout.EXPECTED["vfs"][3])], check=True, capture_output=True, text=True)
    (output / "bootstrap/nvs.bin").write_bytes(nvs)
    components = {name: output / "bootstrap" / filename for name, filename in {
        "bootloader": "bootloader.bin", "partition_table": "partition-table.bin",
        "nvs": "nvs.bin", "main": "main.bin", "recovery": "recovery.bin",
        "user_fs": "user-fs.bin"}.items()}
    image_path = output / "bootstrap.bin"
    metadata = ota_bundle.assemble_bootstrap(components, image_path,
        ROOT / "firmware/partitions_coffee_ota.csv")
    # A USB-installed image starts as VALID ota_0. The SDK selection CRC covers
    # the sequence field, as in ESP-IDF otatool.py. SD authority is provisioned
    # through the ordinary API after the new runtime is confirmed available.
    sequence = struct.pack("<I", 1)
    selection = sequence + b"\xff" * 20 + struct.pack("<II", 2,
        binascii.crc32(sequence, 0xFFFFFFFF) & 0xFFFFFFFF)
    with image_path.open("r+b") as image:
        image.seek(old["phy_init"][0])
        image.write(data[old["phy_init"][0]:sum(old["phy_init"])])
        image.seek(ota_layout.EXPECTED["otadata"][2])
        image.write(selection)
    ota_bundle.verify_bootstrap(image_path, components)
    manifest["personalization_required"] = False
    manifest["personalized"] = True
    manifest["bootstrap"].update(bytes=image_path.stat().st_size,
        sha256=ota_bundle.sha256(image_path), components=metadata)
    report = {"source_backup_sha256": ota_bundle.sha256(backup),
        "source_vfs": {"offset": hex(offset), "bytes": size},
        "target_vfs": {"offset": hex(ota_layout.EXPECTED["vfs"][2]),
                       "bytes": ota_layout.EXPECTED["vfs"][3]},
        "configuration_verification": completed.stdout.strip(),
        "ota_authority_entries_erased": erased,
        "ota_reprovision_required": True,
        "preserved": ["non-cache /flash files", "NVS settings", "phy_init", "storage", "SD"],
        "omitted": ["/flash/releases", "/flash/browser", "old SD OTA authority key"]}
    manifest["layout_migration"] = report
    (output / "manifest.json").write_text(json.dumps(manifest, indent=2, sort_keys=True) + "\n")
    for path in output.rglob("*"):
        if path.is_file(): os.chmod(path, 0o600)
        elif path.is_dir(): os.chmod(path, 0o700)
    lines = []
    for line in (output / "SHA256SUMS").read_text().splitlines():
        _, name = line.split("  ", 1)
        lines.append("%s  %s" % (ota_bundle.sha256(output / name), name))
    (output / "SHA256SUMS").write_text("\n".join(lines) + "\n")
    deploy.validate_bundle(output)
    return report


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("bundle", type=Path)
    parser.add_argument("--flash-backup", type=Path, required=True)
    parser.add_argument("--workspace", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    try:
        report = prepare(args.bundle, args.flash_backup, args.workspace, args.output)
    except (OSError, ValueError, subprocess.CalledProcessError) as exc:
        parser.error("migration preparation failed: " + type(exc).__name__ +
                     (": " + str(exc) if isinstance(exc, ValueError) else ""))
    print(report["configuration_verification"])
    print("Private migration bundle prepared; no device was accessed.")
    print("After USB installation, provision SD OTA with the new running release.")


if __name__ == "__main__":
    main()
