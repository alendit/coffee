#!/usr/bin/env python3
"""Validate, dry-run, or USB-bootstrap the CoreS3 OTA partition layout."""
import argparse
import hashlib
import json
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile


BOOTSTRAP_BYTES = 0xF60000
ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
from tools import ota_bundle


def _project_tool(module, executable):
    candidates = (
        ROOT / ".venv" / "bin" / executable,
        ROOT / ".venv" / "Scripts" / (executable + ".exe"),
    )
    for candidate in candidates:
        if candidate.is_file():
            return str(candidate)
    return shlex.join([sys.executable, "-m", module])


def digest(path):
    value = hashlib.sha256()
    with path.open("rb") as source:
        for block in iter(lambda: source.read(1024 * 1024), b""):
            value.update(block)
    return value.hexdigest()


def validate_bundle(root):
    root = Path(root).resolve()
    manifest_path = root / "manifest.json"
    manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    if manifest.get("artifact_schema") != "coffee-cores3-ota-v1":
        raise ValueError("unsupported release bundle")
    bootstrap = manifest["bootstrap"]
    image = root / bootstrap["path"]
    if image.stat().st_size != BOOTSTRAP_BYTES or \
            image.stat().st_size != bootstrap["bytes"] or \
            digest(image) != bootstrap["sha256"]:
        raise ValueError("bootstrap image failed its size or digest check")
    if manifest.get("preserved_storage") != {
            "offset": "0xf60000", "bytes": "0x0a0000"}:
        raise ValueError("bootstrap does not preserve internal storage")
    component_paths = {
        "bootloader": "bootstrap/bootloader.bin",
        "partition_table": "bootstrap/partition-table.bin",
        "nvs": "bootstrap/nvs.bin",
        "main": "bootstrap/main.bin",
        "recovery": "bootstrap/recovery.bin",
        "user_fs": "bootstrap/user-fs.bin",
    }
    for name, relative in component_paths.items():
        path = root / relative
        expected = bootstrap["components"][name]
        if path.stat().st_size != expected["bytes"] or \
                digest(path) != expected["sha256"]:
            raise ValueError("bootstrap component checksum mismatch: %s" % name)
    ota_bundle.verify_bootstrap(
        image, {name: root / relative for name, relative in component_paths.items()})
    ota_manifest_path = root / manifest["ota"]["manifest"]
    if digest(ota_manifest_path) != manifest["ota"]["manifest_sha256"]:
        raise ValueError("OTA manifest digest mismatch")
    ota_manifest = json.loads(ota_manifest_path.read_text(encoding="utf-8"))
    ota_firmware = root / "ota" / ota_manifest["firmware"]["path"]
    if ota_manifest.get("release_id") != manifest.get("release_id") or \
            digest(ota_firmware) != ota_manifest["firmware"]["sha256"] or \
            ota_firmware.stat().st_size != ota_manifest["firmware"]["bytes"]:
        raise ValueError("OTA main image failed identity or digest validation")
    if digest(root / component_paths["main"]) != digest(ota_firmware):
        raise ValueError("bootstrap main image differs from public OTA image")
    sums_path = root / "SHA256SUMS"
    for line in sums_path.read_text(encoding="utf-8").splitlines():
        expected, name = line.split("  ", 1)
        path = root / name
        if not path.is_file() or digest(path) != expected:
            raise ValueError("bundle file checksum mismatch: %s" % name)
    return root, manifest


def command_for(image, port, esptool):
    command = shlex.split(esptool)
    command.extend(["--chip", "esp32s3", "--port", port, "--baud", "460800",
                    "--before", "no-reset", "--after", "watchdog-reset",
                    "write-flash", "0x0", str(image)])
    return command


def repair_command_for(root, port, esptool):
    # Use validated layout constants, never caller-supplied flash offsets.
    command = command_for(root / "bootstrap/main.bin", port, esptool)[:-2]
    for name in ("main", "recovery"):
        command.extend([hex(ota_bundle.COMPONENTS[name][0]),
                        str(root / ("bootstrap/%s.bin" % name))])
    return command


def recovery_command_for(root, port, esptool):
    # Write only the validated recovery component at the fixed ota_1 offset.
    recovery = root / "bootstrap/recovery.bin"
    command = command_for(recovery, port, esptool)[:-2]
    command.extend([hex(ota_bundle.COMPONENTS["recovery"][0]), str(recovery)])
    return command


def probe_command(port, esptool):
    command = shlex.split(esptool)
    command.extend(["--chip", "esp32s3", "--port", port, "--baud", "460800",
                    "--before", "no-reset", "--after", "no-reset",
                    "--no-stub", "chip-id"])
    return command


def execute_deployment(image, port, esptool, runner=None, repair_root=None,
                       recovery_root=None):
    if repair_root is not None and recovery_root is not None:
        raise ValueError("repair_root and recovery_root are mutually exclusive")
    runner = runner or subprocess.run
    runner(probe_command(port, esptool), check=True)
    app_root = recovery_root or repair_root
    if app_root is not None:
        expected = (app_root / "bootstrap/partition-table.bin").read_bytes()
        with tempfile.TemporaryDirectory() as temporary:
            readback = Path(temporary) / "partitions.bin"
            read_command = shlex.split(esptool) + ["--chip", "esp32s3", "--port", port,
                "--baud", "460800", "--before", "no-reset", "--after", "no-reset",
                "read-flash", "0x8000", hex(len(expected)), str(readback)]
            runner(read_command, check=True)
            if readback.read_bytes() != expected:
                raise ValueError("device partition table differs from bundle; use the layout migration")
    if recovery_root is not None:
        command = recovery_command_for(recovery_root, port, esptool)
    elif repair_root is not None:
        command = repair_command_for(repair_root, port, esptool)
    else:
        command = command_for(image, port, esptool)
    runner(command, check=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("bundle", type=Path, help="path to a built artifact directory")
    parser.add_argument("--port", help="CoreS3 serial port; omit to print the command")
    parser.add_argument("--esptool",
                        default=_project_tool("esptool", "esptool"),
                        help="esptool executable or command prefix")
    parser.add_argument("--execute", action="store_true",
                        help="write the personalized bootstrap through 0xf5ffff")
    app_write = parser.add_mutually_exclusive_group()
    app_write.add_argument("--repair-apps", action="store_true",
                           help="replace only main and recovery; preserve NVS, filesystems and boot metadata")
    app_write.add_argument("--recovery-only", action="store_true",
                           help="replace only the fixed ota_1 recovery partition; preserve current boot selection and other partitions")
    args = parser.parse_args()
    try:
        root, manifest = validate_bundle(args.bundle)
        if not args.recovery_only and (manifest.get("personalization_required") or
                                       not manifest.get("personalized")):
            raise ValueError("base bundle is credential-free; personalize it before USB bootstrap")
        image = root / manifest["bootstrap"]["path"]
        if args.execute and not args.port:
            raise ValueError("--port is required with --execute")
        port = args.port or "<PORT>"
        probe = probe_command(port, args.esptool)
        if args.recovery_only:
            command = recovery_command_for(root, port, args.esptool)
        elif args.repair_apps:
            command = repair_command_for(root, port, args.esptool)
        else:
            command = command_for(image, port, args.esptool)
        print("Bundle verified: %s" % root)
        if args.recovery_only:
            print("Selected recovery image SHA-256: %s" %
                  manifest["bootstrap"]["components"]["recovery"]["sha256"])
        else:
            print("Selected USB bootstrap SHA-256: %s" %
                  manifest["bootstrap"]["sha256"])
        print("ROM preflight: " + shlex.join(probe))
        print("Command: " + shlex.join(command))
        if args.execute:
            execute_deployment(image, port, args.esptool,
                               repair_root=root if args.repair_apps else None,
                               recovery_root=root if args.recovery_only else None)
    except (OSError, ValueError, KeyError, subprocess.CalledProcessError) as exc:
        parser.error(str(exc))


if __name__ == "__main__":
    main()
