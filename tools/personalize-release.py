#!/usr/bin/env python3
"""Privately personalize the one-time USB bootstrap filesystem."""
import argparse
import ast
import datetime
import hashlib
import json
import os
from pathlib import Path
import shutil
import stat
import subprocess
import sys


ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
from tools import ota_bundle
FLASH_BYTES = 16 * 1024 * 1024
MERGED_IMAGE_BYTES = 0xF60000
WIFI_KEYS = {"SSID", "WIFI_PASSWORD", "WEBREPL_PASSWORD"}
API_KEYS = {"TOKEN"}


def sha256(path):
    digest = hashlib.sha256()
    with path.open("rb") as source:
        for block in iter(lambda: source.read(1024 * 1024), b""):
            digest.update(block)
    return digest.hexdigest()


def read_private_secrets(path, allowed_keys=None):
    path = Path(path)
    if path.is_symlink() or not path.is_file():
        raise ValueError("private secrets input must be a regular file")
    if stat.S_IMODE(path.stat().st_mode) & 0o077:
        raise ValueError("private secrets file must be mode 0600 or stricter")
    module = ast.parse(path.read_text(encoding="utf-8"), filename=str(path))
    result = {}
    allowed_keys = WIFI_KEYS if allowed_keys is None else allowed_keys
    for node in module.body:
        if not isinstance(node, ast.Assign) or len(node.targets) != 1 or \
                not isinstance(node.targets[0], ast.Name):
            raise ValueError("private secrets file may contain literal assignments only")
        name = node.targets[0].id
        if name not in allowed_keys:
            raise ValueError("private secrets file contains an unsupported setting")
        try:
            value = ast.literal_eval(node.value)
        except (ValueError, TypeError) as exc:
            raise ValueError("private secrets values must be string literals") from exc
        if not isinstance(value, str):
            raise ValueError("private secrets values must be strings")
        result[name] = value
    return result


def collect_secrets(path, api_path=None):
    values = read_private_secrets(path) if path else {}
    api_values = read_private_secrets(api_path, API_KEYS) if api_path else {}
    values.setdefault("SSID", os.environ.get("COFFEE_WIFI_SSID", ""))
    values.setdefault("WIFI_PASSWORD", os.environ.get("COFFEE_WIFI_PASSWORD", ""))
    token = api_values.get("TOKEN") or os.environ.get("COFFEE_API_TOKEN", "")
    values.setdefault("WEBREPL_PASSWORD", os.environ.get("COFFEE_WEBREPL_PASSWORD", ""))
    ssid = values["SSID"]
    password = values["WIFI_PASSWORD"]
    if not ssid:
        raise ValueError("Wi-Fi SSID is required to create a deployable image")
    if len(ssid) > 32 or len(password) > 64:
        raise ValueError("Wi-Fi settings exceed CoreS3 limits")
    if len(token) != 64 or any(char not in "0123456789abcdef" for char in token):
        raise ValueError("a 64-character lowercase API token is required")
    if not values["WEBREPL_PASSWORD"]:
        raise ValueError("private WebREPL password must be supplied for local preservation")
    values["TOKEN"] = token
    return values


def private_write(path, text):
    path.parent.mkdir(mode=0o700, parents=True, exist_ok=True)
    path.write_text(text, encoding="utf-8")
    os.chmod(path, 0o600)


def copy_public_checksums(root, manifest):
    files = [path for path in sorted(root.rglob("*"))
             if path.is_file() and path.name != "SHA256SUMS" and
             path.relative_to(root).as_posix() !=
             "recovery/legacy-webrepl-password.secret"]
    lines = ["%s  %s\n" % (sha256(path), path.relative_to(root)) for path in files]
    (root / "SHA256SUMS").write_text("".join(lines), encoding="utf-8")


def personalize(args):
    base = Path(args.bundle).resolve()
    manifest_path = base / "manifest.json"
    manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    if manifest.get("artifact_schema") != "coffee-cores3-ota-v1" or \
            manifest.get("personalization_required") is not True:
        raise ValueError("input must be the credential-free base artifact")
    sums_path = base / "SHA256SUMS"
    for line in sums_path.read_text(encoding="utf-8").splitlines():
        expected, name = line.split("  ", 1)
        item = base / name
        if not item.is_file() or sha256(item) != expected:
            raise ValueError("base artifact checksum mismatch")

    secrets_value = collect_secrets(args.private_secrets, args.api_secrets)
    output = Path(args.output).resolve()
    if output == base or base in output.parents:
        raise ValueError("personalized output must be outside the base artifact")
    output.mkdir(mode=0o700, parents=True, exist_ok=False)
    os.chmod(output, 0o700)
    shutil.copytree(base, output, dirs_exist_ok=True)
    workspace = Path(args.workspace).resolve()
    m5stack = workspace / "uiflow" / "m5stack"
    idf_path = workspace / "esp-idf"
    if not m5stack.is_dir() or not idf_path.is_dir():
        raise ValueError("pinned build workspace is required for personalization")
    idf_environment = Path(os.environ.get("IDF_PATH", "")).resolve()
    if idf_environment != idf_path:
        raise ValueError("source the pinned ESP-IDF export.sh before personalization")

    user_fs = m5stack / "fs" / "user"
    if not user_fs.is_dir():
        raise ValueError("build workspace is missing staged stable launchers")
    private_write(user_fs / "coffee_secrets.py",
                  "SSID = %s\nWIFI_PASSWORD = %s\n" % (
                      json.dumps(secrets_value["SSID"], ensure_ascii=True),
                      json.dumps(secrets_value["WIFI_PASSWORD"], ensure_ascii=True)))
    private_write(user_fs / "workspace_secrets.py",
                  "TOKEN = %s\n" % json.dumps(secrets_value["TOKEN"]))
    if secrets_value["WEBREPL_PASSWORD"]:
        private_write(output / "recovery" / "legacy-webrepl-password.secret",
                      secrets_value["WEBREPL_PASSWORD"] + "\n")

    build_name = manifest.get("build_name", "build-coffee-atomic")
    cmake_args = "-DUSER_C_MODULES=%s -DMICROPY_FROZEN_MANIFEST=%s" % (
        m5stack / "cmodules" / "cmodules.cmake",
        ROOT / "firmware" / "native_transport" / "manifest.py")
    subprocess.run([
        "make", "BOARD=M5STACK_CoreS3", "BUILD=" + build_name,
        "CMAKE_ARGS=" + cmake_args, "pack_all",
    ], cwd=m5stack, check=True)
    build_dir = m5stack / build_name
    user_fs_image = build_dir / "fs-user.bin"
    if not user_fs_image.is_file() or \
            user_fs_image.stat().st_size > ota_bundle.COMPONENTS["user_fs"][1]:
        raise ValueError("personalized filesystem does not fit the vfs partition")
    user_fs_destination = output / "bootstrap" / "user-fs.bin"
    shutil.copyfile(user_fs_image, user_fs_destination)
    os.chmod(user_fs_destination, 0o600)

    component_paths = {
        "bootloader": output / "bootstrap" / "bootloader.bin",
        "partition_table": output / "bootstrap" / "partition-table.bin",
        "nvs": output / "bootstrap" / "nvs.bin",
        "main": output / "bootstrap" / "main.bin",
        "recovery": output / "bootstrap" / "recovery.bin",
        "user_fs": user_fs_destination,
    }
    bootstrap_path = output / "bootstrap.bin"
    components = ota_bundle.assemble_bootstrap(
        component_paths, bootstrap_path,
        ROOT / "firmware" / "partitions_coffee_ota.csv")
    ota_bundle.verify_bootstrap(bootstrap_path, component_paths)
    os.chmod(bootstrap_path, 0o600)

    manifest["personalization_required"] = False
    manifest["personalized"] = True
    manifest["bootstrap"] = {
        "path": "bootstrap.bin", "bytes": bootstrap_path.stat().st_size,
        "sha256": sha256(bootstrap_path), "write_offset": "0x0",
        "writes_through": "0xf5ffff", "components": components,
    }
    manifest["wifi_configured"] = True
    (output / "manifest.json").write_text(
        json.dumps(manifest, indent=2, sort_keys=True) + "\n", encoding="utf-8")
    copy_public_checksums(output, manifest)
    print("Personalized USB bootstrap saved privately.")
    print("No credential values were written to stdout.")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bundle", required=True, type=Path)
    parser.add_argument("--workspace", required=True, type=Path)
    parser.add_argument("--private-secrets", type=Path,
                        help="mode-0600 Python file of literal credential assignments")
    parser.add_argument("--api-secrets", type=Path,
                        help="mode-0600 file containing only the API TOKEN assignment")
    parser.add_argument("--output", required=True, type=Path,
                        help="new private output directory; must not already exist")
    args = parser.parse_args()
    try:
        personalize(args)
    except (OSError, ValueError, subprocess.CalledProcessError) as exc:
        parser.error(str(exc))


if __name__ == "__main__":
    main()
