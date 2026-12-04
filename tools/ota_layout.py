"""Validation for the single-main plus SD-backed recovery flash layout."""

import csv
from pathlib import Path


FLASH_BYTES = 16 * 1024 * 1024
EXPECTED = {
    "nvs": ("data", "nvs", 0x9000, 0x6000),
    "phy_init": ("data", "phy", 0xF000, 0x1000),
    "ota_0": ("app", "ota_0", 0x10000, 0xE00000),
    "ota_1": ("app", "ota_1", 0xE10000, 0x100000),
    "vfs": ("data", "fat", 0xF10000, 0x4E000),
    "otadata": ("data", "ota", 0xF5E000, 0x2000),
    "storage": ("data", "spiffs", 0xF60000, 0x0A0000),
}


def parse_partition_csv(path):
    rows = {}
    with Path(path).open("r", encoding="utf-8", newline="") as source:
        for row in csv.reader(source):
            if not row or row[0].lstrip().startswith("#"):
                continue
            if len(row) < 5:
                raise ValueError("partition row has fewer than five fields")
            name, kind, subtype, offset, size = [item.strip() for item in row[:5]]
            if name in rows:
                raise ValueError("partition name is duplicated: %s" % name)
            rows[name] = (kind, subtype, int(offset, 0), int(size, 0))
    return rows


def validate_partition_csv(path):
    rows = parse_partition_csv(path)
    if rows != EXPECTED:
        raise ValueError("partition table does not match the accepted OTA layout")
    intervals = sorted((offset, offset + size, name)
                       for name, (_, _, offset, size) in rows.items())
    for index, (start, end, name) in enumerate(intervals):
        if start < 0 or end > FLASH_BYTES or start >= end:
            raise ValueError("partition %s is outside 16 MiB flash" % name)
        if index and intervals[index - 1][1] > start:
            raise ValueError("partition %s overlaps the preceding partition" % name)
    return rows


def validate_app_image(path, partition_name):
    rows = validate_partition_csv(Path(__file__).resolve().parents[1] /
                                  "firmware" / "partitions_coffee_ota.csv")
    if partition_name not in ("ota_0", "ota_1"):
        raise ValueError("application must target ota_0 or ota_1")
    size = Path(path).stat().st_size
    limit = rows[partition_name][3]
    if size == 0 or size > limit:
        raise ValueError("%s image is outside its %d-byte slot" %
                         (partition_name, limit))
    return size
