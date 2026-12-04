#!/usr/bin/env python3
"""Stage the pinned SQLite amalgamation after verifying its upstream archive."""

import argparse
import hashlib
import os
from pathlib import Path
import tempfile
from urllib.request import urlopen
import zipfile


URL = "https://www.sqlite.org/2026/sqlite-amalgamation-3540100.zip"
ARCHIVE_SHA3_256 = (
    "92281c86e2957f9b9305890f9ac04204caa7b677cc868dc326d942689df28e30"
)
FILES = ("sqlite3.c", "sqlite3.h", "sqlite3ext.h")


def digest(path):
    result = hashlib.sha3_256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            result.update(block)
    return result.hexdigest()


def stage(destination):
    destination = Path(destination).resolve()
    destination.mkdir(parents=True, exist_ok=True)
    archive = destination / "sqlite-amalgamation-3540100.zip"
    if not archive.exists():
        with tempfile.NamedTemporaryFile(
                prefix="sqlite-amalgamation-", suffix=".zip",
                dir=destination, delete=False) as temporary:
            temporary_path = Path(temporary.name)
            try:
                with urlopen(URL, timeout=60) as response:
                    while True:
                        block = response.read(1024 * 1024)
                        if not block:
                            break
                        temporary.write(block)
                temporary.flush()
                os.fsync(temporary.fileno())
                if digest(temporary_path) != ARCHIVE_SHA3_256:
                    raise ValueError("SQLite archive SHA3-256 does not match pin")
                os.replace(temporary_path, archive)
            finally:
                temporary_path.unlink(missing_ok=True)
    if digest(archive) != ARCHIVE_SHA3_256:
        raise ValueError("existing SQLite archive SHA3-256 does not match pin")

    with zipfile.ZipFile(archive) as bundle:
        names = set(bundle.namelist())
        prefix = "sqlite-amalgamation-3540100/"
        staged = {}
        for name in FILES:
            member = prefix + name
            if member not in names:
                raise ValueError("pinned SQLite archive is missing " + name)
            staged[name] = bundle.read(member)
    for name, content in staged.items():
        target = destination / name
        with tempfile.NamedTemporaryFile(
                prefix=name + ".", dir=destination, delete=False) as temporary:
            temporary.write(content)
            temporary.flush()
            os.fsync(temporary.fileno())
            temporary_path = Path(temporary.name)
        os.replace(temporary_path, target)
    (destination / "PINNED-SOURCE").write_text(
        "SQLite 3.54.1 amalgamation\n"
        "URL: %s\nSHA3-256: %s\n" % (URL, ARCHIVE_SHA3_256),
        encoding="ascii")
    return destination


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--destination", required=True, type=Path)
    args = parser.parse_args()
    path = stage(args.destination)
    print(path)


if __name__ == "__main__":
    main()
