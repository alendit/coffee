#!/usr/bin/env python3
"""Run the release stack gates, preserving the original firmware ELF."""

import argparse
from contextlib import redirect_stdout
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
    """Keep the per-cycle frame gate in addition to the complete worker bound."""
    if __package__:
        from .check_storage_startup_stack import _compiled_frame, _parse_frames, _parse_symbols, _run
    else:
        from check_storage_startup_stack import _compiled_frame, _parse_frames, _parse_symbols, _run
    symbols = _parse_symbols(_run([
        str(toolchain / "xtensa-esp32s3-elf-nm"), "-C", "-S", str(elf)]))
    matches = [symbol for symbol in symbols if "coffee::brew::runtime::" in symbol[2]
               and symbol[2].endswith("::cycle")]
    if len(matches) != 1:
        raise RuntimeError("expected one compiled brew cycle, got %d" % len(matches))
    frames = _parse_frames(_run([
        str(toolchain / "xtensa-esp32s3-elf-readelf"), "--debug-dump=frames", str(elf)]))
    frame = _compiled_frame(frames, matches[0], "brew cycle")
    if frame > 1024:
        raise RuntimeError("brew cycle frame is %d B; budget is 1024 B" % frame)
    return frame


def verify_rust_bounds(rust, *, recovery=False):
    """Check the graph's local proof obligations without running objdump.

    Positive frames and equality at each node force the peak to decrease
    strictly down a call chain. Even a mutually recursive cycle therefore
    cannot pass. This checks arithmetic, not completeness of disassembly.
    """
    if __package__:
        from . import check_rust_stack as spec, check_telemetry_stack as task, check_platform_stack
    else:
        import check_rust_stack as spec
        import check_telemetry_stack as task
        import check_platform_stack
    graph = rust["functions"]
    leaves = {hex(addr): item[2] for addr, item in spec.ROM_LEAVES.items()}
    if rust["rom_sha256"] != spec.ROM_SHA256 or rust["rom_leaf_bytes"] != leaves:
        raise ValueError("unexpected ROM stack evidence")
    if set(graph).intersection(leaves) or rust["internal_budget_bytes"] != spec.MAX_INTERNAL_BYTES:
        raise ValueError("unexpected firmware or stack budget")
    entries, retained = {}, {}
    required = spec.RECOVERY_ROOTS if recovery else spec.ROOTS
    allowed = required if recovery else required | spec.DIAGNOSTICS
    # Use the *recorded* peaks to order the proof. A higher or equal child
    # (or a missing node) cannot have a checked value when the parent runs.
    checked = dict(leaves)
    for addr, node in sorted(graph.items(), key=lambda item: item[1]["peak_bytes"]):
        name, frame = node["name"], node["frame_bytes"]
        children = node["callees"]
        if (type(frame) is not int or frame < 16 or frame % 16
                or any(child not in checked for child in children)):
            raise ValueError(f"invalid frame or call graph at {name}")
        peak = frame + max((checked[c] for c in children), default=0)
        if node["peak_bytes"] != peak:
            raise ValueError(f"incorrect internal peak for {name}")
        checked[addr] = peak
        native = node["platform_callees"]
        if recovery and native or set(native.values()) - spec.DIRECT_IMPORTS:
            raise ValueError(f"unapproved platform import in {name}")
        dispatch = name == spec.PRESSURE or name in spec.CALLBACKS or bool(native)
        if node["excludes_external_callback"] is not dispatch:
            raise ValueError(f"incorrect callback classification for {name}")
        below = max((retained.get(c, 0) for c in children), default=0)
        if dispatch or below:
            retained[addr] = frame + below
        if name in allowed:
            if name in entries:
                raise ValueError(f"duplicate entry {name}")
            entries[name] = peak
    external = {graph[a]["name"]: size for a, size in retained.items()
                if graph[a]["name"] in entries}
    if (not required.issubset(entries) or entries != rust["entry_peaks_bytes"]
            or external != rust["retained_at_callback_bytes"]
            or max(entries.values()) != rust["max_internal_bytes"]
            or max(entries.values()) > spec.MAX_INTERNAL_BYTES):
        raise ValueError("inconsistent Rust entry bounds")
    if recovery:
        if set(entries) != required or external:
            raise ValueError("unexpected recovery entry or external callback")
        print(f"Recovery Rust internal peak {max(entries.values())} B. No callbacks.")
        return
    paths = rust["selected_task_paths"]
    if (not paths or rust["port_reserve_bytes"] < task.FIXED_PORT_RESERVE_BYTES
            or rust["irq_reserve_bytes"] < task.MINIMUM_IRQ_ADMISSION_BYTES):
        raise ValueError("missing paths or inadequate stack reserves")
    for path, values in paths.items():
        if not 0 < values["depth_bytes"] <= values["available_bytes"]:
            raise ValueError(f"invalid task budget for {path}")
    check_platform_stack.verify(rust)
    if __package__:
        from .check_storage_startup_stack import verify_storage
    else:
        from check_storage_startup_stack import verify_storage
    verify_storage(rust)
    limits = rust["required_external_subtree_limits_bytes"]
    pending = set(check_platform_stack.SUPERVISOR_TABLE) - check_platform_stack.SUPERVISOR
    if set(limits) != pending | {"each_gatt_callback"} or min(limits.values()) <= 0:
        raise ValueError("missing external callback allowance")
    margin, path = min((v["available_bytes"] - v["depth_bytes"], k) for k, v in paths.items())
    print(f"{len(entries) - len(external)} closed Rust entries, {len(external)} with callbacks. "
          f"Internal peak {max(entries.values())} B.")
    print(f"{len(paths)} selected task paths. Smallest reported margin {margin} B on {path}.")
    print("Required external subtree limits (bytes)", limits)


def verify_receipt(elf, receipt, *, recovery=False):
    report = json.loads(receipt.read_text())
    if (report["result"] != "PASS" or
            report["elf_sha256"] != hashlib.sha256(elf.read_bytes()).hexdigest()):
        raise ValueError("receipt does not record a pass for this firmware ELF")
    verify_rust_bounds(report["rust"], recovery=recovery)
    if recovery:
        if __package__:
            from . import check_recovery_stack
        else:
            import check_recovery_stack
        check_recovery_stack.verify(report["rust"])
    print("PASS: ELF identity and recorded Rust stack arithmetic. "
          "Rerun the full gate to verify the disassembly.")


def check_recovery(elf, toolchain):
    if __package__:
        from . import check_rust_stack, check_storage_startup_stack as stack
    else:
        import check_rust_stack
        import check_storage_startup_stack as stack
    symbols = stack._parse_symbols(stack._run([
        str(toolchain / "xtensa-esp32s3-elf-nm"), "-C", "-S", str(elf)]))
    frames = stack._parse_frames(stack._run([
        str(toolchain / "xtensa-esp32s3-elf-readelf"), "--debug-dump=frames", str(elf)]))
    rust = {}
    check_rust_stack.check(toolchain / "xtensa-esp32s3-elf-objdump", elf,
                           symbols, frames, rust, recovery=True)
    verify_rust_bounds(rust, recovery=True)
    if __package__:
        from . import check_recovery_stack
    else:
        import check_recovery_stack
    check_recovery_stack.check(toolchain / "xtensa-esp32s3-elf-objdump", elf,
                               symbols, frames, rust)
    return rust


def check(elf, toolchain, output, *, recovery=False):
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
        if recovery:
            rust = check_recovery(analysis, toolchain)
        else:
            evidence = Path(directory) / "rust.json"
            log = output / "check_telemetry_stack.log"
            with log.open("w") as stream:
                completed = subprocess.run(
                    [sys.executable, str(ROOT / "tools/check_telemetry_stack.py"),
                     str(analysis), "--toolchain-dir", str(toolchain),
                     "--rust-evidence", str(evidence)],
                    stdout=stream, stderr=subprocess.STDOUT)
            if completed.returncode:
                raise RuntimeError(f"check_telemetry_stack failed; see {log}")
            rust = json.loads(evidence.read_text())
            if __package__:
                from . import check_storage_startup_stack as storage
            else:
                import check_storage_startup_stack as storage
            log = output / "check_storage_startup_stack.log"
            with log.open("w") as stream, redirect_stdout(stream):
                if storage._check_elf(analysis, toolchain, rust):
                    raise RuntimeError(f"check_storage_startup_stack failed; see {log}")
            brew_frame = check_brew_cycle_frame(analysis, toolchain)
            verify_rust_bounds(rust)
            (output / "check_brew_cycle_frame.log").write_text(
                "PASS: brew cycle frame %d B; budget 1024 B\n" % brew_frame)
        if hashlib.sha256(elf.read_bytes()).hexdigest() != original_hash:
            raise ValueError("original firmware ELF changed during stack checks")
    receipt.write_text(json.dumps({"result": "PASS", "elf_sha256": original_hash,
                                   "rust": rust,
                                   "protected_sections": protected}, indent=2) + "\n")
    print("PASS: %s stack evidence in %s" % ("recovery firmware" if recovery else "main firmware", output))


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("elf", type=Path)
    parser.add_argument("--toolchain-dir", type=Path)
    parser.add_argument("--recovery", action="store_true", help="check the recovery image Rust planner")
    parser.add_argument("--output-dir", type=Path)
    parser.add_argument("--verify-receipt", type=Path, metavar="RESULT_JSON",
                        help="check the ELF hash and graph arithmetic without Xtensa tools")
    args = parser.parse_args(argv)
    try:
        if args.verify_receipt:
            if args.toolchain_dir or args.output_dir:
                parser.error("--verify-receipt cannot be combined with a fresh analysis")
            verify_receipt(args.elf, args.verify_receipt, recovery=args.recovery)
        else:
            if not args.toolchain_dir or not args.output_dir:
                parser.error("analysis requires --toolchain-dir and --output-dir")
            check(args.elf, args.toolchain_dir, args.output_dir, recovery=args.recovery)
    except (OSError, ValueError, RuntimeError, TypeError, KeyError, subprocess.CalledProcessError) as error:
        print("ERROR: %s" % error, file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
