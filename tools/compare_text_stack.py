#!/usr/bin/env python3
"""Compare linked formatting frames in two local ESP32-S3 firmware ELFs.

This measures selected formatting portions, not whole-task stack high water.
Before: caller -> snprintf -> _svfprintf_r (deeper libc omitted).
After: caller -> deepest linked coffee_text helper chain (ROM calls omitted).
Actual compiled edges are required. Unrelated I/O/error lookup callees are not
part of this comparison. Source changes must already be committed and stamped
before building either input. Inspection copies never become release images.
"""
import argparse
import hashlib
import json
from pathlib import Path
import tempfile

if __package__:
    from .check_storage_startup_stack import (
        _compiled_call_edges, _compiled_frame, _parse_frames, _parse_symbols, _run,
    )
else:
    from check_storage_startup_stack import (
        _compiled_call_edges, _compiled_frame, _parse_frames, _parse_symbols, _run,
    )


ROOTS = {
    "storage error copy": "::copy_error(",
    "data-plane status copy": "::status_error(",
    "storage diagnostic": "::copy_db_error(",
    "VFS error": "::remember_error(",
    "VFS detail": "::remember_file_error(",
    "capture JSON": "coffee_capture_record_jsonl",
    "capture timing": "append_timing_json",
    "journal diagnostic": "coffee_ota_journal_format_load_error",
    "JSON unsigned integer": "::Writer::unsigned_number(",
    "JSON signed integer": "::Writer::signed_number(",
}
RECOVERY_ROOTS = {
    "recovery image path": "image_path",
    "recovery transaction error": "app_main",
}


class Image:
    def __init__(self, elf, toolchain, scratch):
        self.original = elf
        self.elf = scratch
        self.objdump = toolchain / "xtensa-esp32s3-elf-objdump"
        # .xt.prop suppresses literal-pool decoding in the packaged ELF. Remove
        # metadata only from a temporary inspection copy; preserve input bytes.
        _run([str(toolchain / "xtensa-esp32s3-elf-objcopy"),
              "--remove-section=.xt.prop", str(elf), str(scratch)])
        self.symbols = _parse_symbols(_run([
            str(toolchain / "xtensa-esp32s3-elf-nm"), "-S", "-C", str(elf)]))
        self.frames = _parse_frames(_run([
            str(toolchain / "xtensa-esp32s3-elf-readelf"),
            "--debug-dump=frames", str(elf)]))
        self.edge_cache = {}

    def select(self, pattern):
        found = [s for s in self.symbols if (
            pattern in s[2] if "::" in pattern else pattern == s[2])]
        if len(found) > 1:
            raise RuntimeError("ambiguous symbol: " + pattern)
        return found[0] if found else None

    def frame(self, symbol):
        return _compiled_frame(self.frames, symbol, symbol[2])

    def targets(self, symbol):
        if symbol[0] not in self.edge_cache:
            self.edge_cache[symbol[0]] = tuple(target for _, target in
                _compiled_call_edges(self.objdump, self.elf, symbol))
        return self.edge_cache[symbol[0]]

    def helper_path(self, root, visited=()):
        if root[0] in visited:
            raise RuntimeError("recursive text helper")
        paths = [[(root[2], self.frame(root))]]
        for target in self.targets(root):
            if not target.startswith("coffee_text_"):
                continue
            if "+0x" in target:
                continue  # A jump to a block inside the same function.
            # Static helpers can have one copy per translation unit. Use the
            # largest matching linked chain if names alone are ambiguous.
            matches = [s for s in self.symbols if s[2] == target]
            if not matches:
                raise RuntimeError("missing linked text helper: " + target)
            for child in matches:
                paths.append([(root[2], self.frame(root))] +
                             self.helper_path(child, visited + (root[0],)))
        return max(paths, key=lambda path: sum(frame for _, frame in path))


def compare(before, after, roots=ROOTS):
    formatter = before.select("snprintf")
    engine = before.select("_svfprintf_r")
    if formatter is None or engine is None or \
            engine[2] not in before.targets(formatter):
        raise RuntimeError("snprintf -> _svfprintf_r edge not verified")
    rows = []
    for label, pattern in roots.items():
        old, new = before.select(pattern), after.select(pattern)
        if old is None or new is None:
            rows.append({"path": label, "status": "symbol absent or inlined"})
            continue
        if "snprintf" not in before.targets(old):
            raise RuntimeError("baseline formatter edge missing: " + label)
        if any("printf" in target for target in after.targets(new)):
            raise RuntimeError("formatter remains in changed path: " + label)
        old_path = [(s[2], before.frame(s)) for s in (old, formatter, engine)]
        new_path = after.helper_path(new)
        old_depth = sum(frame for _, frame in old_path)
        new_depth = sum(frame for _, frame in new_path)
        rows.append({
            "path": label, "before_frames": old_path, "after_frames": new_path,
            "before_bytes": old_depth, "after_bytes": new_depth,
            "linked_frame_reduction_bytes": old_depth - new_depth,
        })
    return rows


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("before", type=Path)
    parser.add_argument("after", type=Path)
    parser.add_argument("--toolchain-dir", required=True, type=Path)
    parser.add_argument("--recovery", action="store_true")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="coffee-text-stack-") as directory:
        scratch = Path(directory)
        before = Image(args.before, args.toolchain_dir, scratch / "before.elf")
        after = Image(args.after, args.toolchain_dir, scratch / "after.elf")
        result = {
            "scope": "selected linked formatting frames; not task high water",
            "excluded": ["ROM frames", "libc callees below _svfprintf_r",
                         "unrelated caller branches and I/O"],
            "before_sha256": hashlib.sha256(args.before.read_bytes()).hexdigest(),
            "after_sha256": hashlib.sha256(args.after.read_bytes()).hexdigest(),
            "paths": compare(before, after, RECOVERY_ROOTS if args.recovery else ROOTS),
        }
        print(json.dumps(result, indent=2))


if __name__ == "__main__":
    main()
