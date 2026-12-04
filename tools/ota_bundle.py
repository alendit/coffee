"""Build and validate the OTA-only and one-time USB bootstrap artifacts."""

import hashlib
from pathlib import Path

from tools.ota_layout import EXPECTED, FLASH_BYTES, validate_partition_csv


BOOTSTRAP_BYTES = 0xF60000
COMPONENTS = {
    "bootloader": (0x000000, 0x008000),
    "partition_table": (0x008000, 0x001000),
    "nvs": (0x009000, 0x006000),
    "main": EXPECTED["ota_0"][2:],
    "recovery": EXPECTED["ota_1"][2:],
    "user_fs": EXPECTED["vfs"][2:],
}


def sha256(path):
    digest = hashlib.sha256()
    with Path(path).open("rb") as source:
        for block in iter(lambda: source.read(1024 * 1024), b""):
            digest.update(block)
    return digest.hexdigest()


def assemble_bootstrap(components, output, partition_csv):
    validate_partition_csv(partition_csv)
    if set(components) != set(COMPONENTS):
        raise ValueError("bootstrap must contain every boot component exactly once")
    paths = {name: Path(path) for name, path in components.items()}
    for name, (_, limit) in COMPONENTS.items():
        path = paths[name]
        size = path.stat().st_size
        if size == 0 or size > limit:
            raise ValueError("%s binary does not fit its %d-byte region" %
                             (name, limit))

    output = Path(output)
    output.parent.mkdir(mode=0o700, parents=True, exist_ok=True)
    with output.open("wb") as destination:
        destination.write(b"\xff" * BOOTSTRAP_BYTES)
        for name, (offset, _) in COMPONENTS.items():
            destination.seek(offset)
            with paths[name].open("rb") as source:
                for block in iter(lambda: source.read(1024 * 1024), b""):
                    destination.write(block)
        destination.flush()
    if output.stat().st_size != BOOTSTRAP_BYTES:
        raise ValueError("bootstrap image does not stop before preserved storage")
    return {name: {"offset": hex(offset), "limit": limit,
                   "bytes": paths[name].stat().st_size,
                   "sha256": sha256(paths[name])}
            for name, (offset, limit) in COMPONENTS.items()}


def verify_bootstrap(path, components):
    path = Path(path)
    if path.stat().st_size != BOOTSTRAP_BYTES:
        raise ValueError("bootstrap length would overwrite preserved storage")
    with path.open("rb") as image:
        for name, (offset, limit) in COMPONENTS.items():
            source = Path(components[name])
            size = source.stat().st_size
            if size > limit:
                raise ValueError("%s binary exceeds its layout region" % name)
            image.seek(offset)
            with source.open("rb") as expected:
                for block in iter(lambda: expected.read(1024 * 1024), b""):
                    if image.read(len(block)) != block:
                        raise ValueError("bootstrap component mismatch: %s" % name)
        image.seek(BOOTSTRAP_BYTES)
        if image.read(1):
            raise ValueError("bootstrap contains bytes beyond preserved-storage boundary")
    return True
