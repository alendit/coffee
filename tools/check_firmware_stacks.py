#!/usr/bin/env python3
"""Run the release stack gates, preserving the original firmware ELF."""

import argparse
import hashlib
import json
from pathlib import Path
import struct
import subprocess
import sys
import tempfile


ROOT = Path(__file__).resolve().parents[1]


def elf_sections(path):
    """Read the pinned target's ELF32 section identity without extra packages."""
    raw = Path(path).read_bytes()
    if len(raw) < 52 or raw[:7] != b"\x7fELF\x01\x01\x01":
        raise ValueError("stack analysis requires ELF32 little-endian")
    offset = struct.unpack_from("<I", raw, 32)[0]
    size, count, names_index = struct.unpack_from("<HHH", raw, 46)
    if size != 40 or not count or names_index >= count or offset + size * count > len(raw):
        raise ValueError("invalid ELF section table")
    sections = [struct.unpack_from("<10I", raw, offset + size * index)
                for index in range(count)]

    def contents(section):
        start, length = section[4:6]
        if start + length > len(raw):
            raise ValueError("truncated ELF section")
        return raw[start:start + length]

    names = contents(sections[names_index])
    result = {}
    for section in sections:
        name_offset = section[0]
        end = names.find(b"\0", name_offset)
        if name_offset >= len(names) or end < 0:
            raise ValueError("invalid ELF section name")
        name = names[name_offset:end].decode("ascii")
        if name in result:
            raise ValueError("duplicate ELF section name: " + name)
        # SHT_NOBITS occupies runtime memory but has no file payload.
        payload = b"" if section[1] == 8 else contents(section)
        result[name] = {"type": section[1], "flags": section[2],
                        "address": section[3], "size": section[5],
                        "sha256": hashlib.sha256(payload).hexdigest()}
    return result


def verify_analysis_copy(original, analysis):
    before, after = elf_sections(original), elf_sections(analysis)
    if ".xt.prop" in after or set(after) != set(before) - {".xt.prop"}:
        raise ValueError("analysis copy must remove only .xt.prop")
    if before.get(".xt.prop", {}).get("flags", 0) & 2:
        raise ValueError("cannot remove an allocated .xt.prop section")
    # Offsets and section indexes can change after objcopy. Runtime addresses,
    # flags, sizes and bytes must not; retain the exact unwind data as well.
    protected = {name: value for name, value in before.items()
                 if value["flags"] & 2 or name == ".debug_frame"}
    if ".debug_frame" not in protected:
        raise ValueError("ELF has no .debug_frame stack evidence")
    if any(after.get(name) != value for name, value in protected.items()):
        raise ValueError("analysis copy changed allocated sections or .debug_frame")
    return protected


def check_brew_cycle_frame(elf, toolchain):
    """Prevent bulk snapshots returning to the recurring brew frame.

    This is a frame regression gate, not a bound on the dynamically loaded
    algorithm or every call path of the brew task. The previous local copies
    occupied a 1856 B frame on its 4096 B stack.
    """
    if __package__:
        from .check_storage_startup_stack import _compiled_frame, _parse_frames, _parse_symbols, _run
    else:
        from check_storage_startup_stack import _compiled_frame, _parse_frames, _parse_symbols, _run
    symbols = _parse_symbols(_run([
        str(toolchain / "xtensa-esp32s3-elf-nm"), "-C", "-S", str(elf)]))
    matches = [symbol for symbol in symbols if symbol[2] == "cycle"]
    if len(matches) != 1:
        raise RuntimeError("expected one compiled brew cycle, got %d" % len(matches))
    frames = _parse_frames(_run([
        str(toolchain / "xtensa-esp32s3-elf-readelf"), "--debug-dump=frames", str(elf)]))
    frame = _compiled_frame(frames, matches[0], "brew cycle")
    if frame > 1024:
        raise RuntimeError("brew cycle frame is %d B; budget is 1024 B" % frame)
    return frame


def check(elf, toolchain, output):
    elf, toolchain, output = elf.resolve(), toolchain.resolve(), output.resolve()
    output.mkdir(parents=True, exist_ok=True)
    receipt = output / "result.json"
    receipt.unlink(missing_ok=True)
    original_hash = hashlib.sha256(elf.read_bytes()).hexdigest()
    with tempfile.TemporaryDirectory(prefix="coffee-stack-analysis-") as directory:
        analysis = Path(directory) / "micropython.elf"
        # Xtensa property metadata can label actual instructions as data. Strip
        # it only in a disposable, verified analysis copy, never in the image.
        subprocess.run([str(toolchain / "xtensa-esp32s3-elf-objcopy"),
                        "--remove-section=.xt.prop", str(elf), str(analysis)], check=True)
        protected = verify_analysis_copy(elf, analysis)
        evidence = Path(directory) / "rust.json"
        for gate in ("check_telemetry_stack", "check_storage_startup_stack"):
            log = output / (gate + ".log")
            options = ["--rust-evidence", str(evidence)] if gate == "check_telemetry_stack" else []
            with log.open("w") as stream:
                completed = subprocess.run(
                    [sys.executable, str(ROOT / "tools" / (gate + ".py")),
                     str(analysis), "--toolchain-dir", str(toolchain), *options],
                    stdout=stream, stderr=subprocess.STDOUT)
            if completed.returncode:
                raise RuntimeError("%s failed; see %s" % (gate, log))
        brew_frame = check_brew_cycle_frame(analysis, toolchain)
        rust = json.loads(evidence.read_text())
        (output / "check_brew_cycle_frame.log").write_text(
            "PASS: brew cycle frame %d B; budget 1024 B\n" % brew_frame)
        if hashlib.sha256(elf.read_bytes()).hexdigest() != original_hash:
            raise ValueError("original firmware ELF changed during stack checks")
    receipt.write_text(json.dumps({"result": "PASS", "elf_sha256": original_hash,
                                   "rust": rust,
                                   "protected_sections": protected}, indent=2) + "\n")
    print("Rust graph covers %d linked entries and %d functions. Maximum internal stack is %d B."
          % (len(rust["entry_peaks_bytes"]), len(rust["functions"]), rust["max_internal_bytes"]))
    print("Selected task paths depend on external subtree limits (bytes)",
          rust["required_external_subtree_limits_bytes"])
    print("PASS: telemetry/storage stack gates and brew cycle frame; evidence: %s" % output)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("elf", type=Path)
    parser.add_argument("--toolchain-dir", type=Path, required=True)
    parser.add_argument("--output-dir", type=Path, required=True)
    args = parser.parse_args(argv)
    try:
        check(args.elf, args.toolchain_dir, args.output_dir)
    except (OSError, ValueError, RuntimeError, subprocess.CalledProcessError) as error:
        print("ERROR: %s" % error, file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
