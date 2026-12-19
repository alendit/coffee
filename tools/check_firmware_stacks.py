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


def _elf_headers(raw):
    if len(raw) < 52 or raw[:7] != b"\x7fELF\x01\x01\x01":
        raise ValueError("stack analysis requires ELF32 little-endian")
    offset = struct.unpack_from("<I", raw, 32)[0]
    size, count, names_index = struct.unpack_from("<HHH", raw, 46)
    if size != 40 or not count or names_index >= count or offset + size * count > len(raw):
        raise ValueError("invalid ELF section table")
    sections = [struct.unpack_from("<10I", raw, offset + size * index)
                for index in range(count)]

    return sections, sections[names_index]


def _contents(raw, section):
    start, length = section[4:6]
    if start + length > len(raw):
        raise ValueError("truncated ELF section")
    return raw[start:start + length]


def elf_sections(path):
    """Read the pinned target's ELF32 section identity without extra packages."""
    raw = Path(path).read_bytes()
    sections, names_section = _elf_headers(raw)
    names = _contents(raw, names_section)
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
        payload = b"" if section[1] == 8 else _contents(raw, section)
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
        if set(native.values()) - (spec.RECOVERY_DRIVERS if recovery else spec.DIRECT_IMPORTS):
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
    pending = [a for a, n in graph.items() if n["name"] in entries]
    reached = set()
    while pending:
        addr = pending.pop()
        if addr in reached or addr not in graph:
            continue
        reached.add(addr)
        pending.extend(graph[addr]["callees"])
    if reached != graph.keys():
        raise ValueError("detached Rust stack evidence")
    external = {graph[a]["name"]: size for a, size in retained.items()
                if graph[a]["name"] in entries}
    if (not required.issubset(entries) or entries != rust["entry_peaks_bytes"]
            or external != rust["retained_at_callback_bytes"]
            or max(entries.values()) != rust["max_internal_bytes"]
            or any(peak > spec.INTERNAL_CAPS.get(name, spec.MAX_INTERNAL_BYTES)
                   for name, peak in entries.items())):
        raise ValueError("inconsistent Rust entry bounds")
    if recovery:
        if set(entries) != required or set(external) != spec.RECOVERY_CALLERS.keys():
            raise ValueError("unexpected recovery entry or driver caller")
        if {name for node in graph.values() for name in node["platform_callees"].values()} != spec.RECOVERY_DRIVERS:
            raise ValueError("missing recovery driver calls")
        print(f"Recovery Rust internal peak {max(entries.values())} B. Checking all direct drivers.")
        return
    # Diagnostic entries run under the radio lock. A new platform
    # callback would escape the entry bound even if its own frame fits.
    diagnostics = spec.DIAGNOSTICS.intersection(entries)
    if diagnostics and diagnostics != spec.DIAGNOSTICS:
        raise ValueError("incomplete Bluetooth diagnostic entry set")
    if diagnostics.intersection(external):
        raise ValueError("Bluetooth diagnostic entry reaches a platform callback")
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
    name = min(limits, key=limits.get)
    print(f"{len(limits)} conditional storage subtrees. Tightest limit {limits[name]} B at {name}.")
    for task in ("watch", "receiver", "start", "trial", "shutdown"):
        for name, size in sorted(rust[f"required_{task}_subtree_limits_bytes"].items()):
            print(f"{task} requires a complete bound of {size} B or less at {name}.")
    margin, path = min((v["available_bytes"] - v["depth_bytes"], k) for k, v in paths.items())
    print(f"{len(entries) - len(external)} closed Rust entries, {len(external)} with callbacks. "
          f"Internal peak {max(entries.values())} B.")
    print(f"{len(paths)} selected task paths. Smallest reported margin {margin} B on {path}.")
    print("Required external subtree limits (bytes)", limits)


def verify_linked_frames(raw, rust, recovery):
    """Independently read windowed ENTRY instructions and public symbol addresses.

    This pass uses the unmodified ELF. ROM veneers and their bodies live in
    the separate pinned ROM, whose disassembly is checked by the full gate.
    """
    if __package__:
        from . import check_rust_stack as spec
    else:
        import check_rust_stack as spec

    sections, _ = _elf_headers(raw)
    text = [(s[3], _contents(raw, s)) for s in sections if s[1] == 1 and s[2] & 6 == 6]
    symbols, = [s for s in sections if s[1] == 2]  # SHT_SYMTAB
    if (symbols[9] != 16 or symbols[6] >= len(sections) or symbols[5] % 16
            or sections[symbols[6]][1] != 3):
        raise ValueError("invalid ELF32 symbol table")
    names = _contents(raw, sections[symbols[6]])
    linked = {}
    wifi_tables = []
    for off, pc, size, info, _, index in struct.iter_unpack("<IIIBBH", _contents(raw, symbols)):
        if (index < len(sections) and info & 15 == 1 and size == 480
                and names.startswith(b"g_wifi_osi_funcs\0", off)):
            section = sections[index]
            delta = pc - section[3]
            if section[1] == 1 and section[2] & 2 and 0 <= delta <= section[5] - size:
                wifi_tables.append(_contents(raw, section)[delta:delta+size])
        if index >= len(sections) or sections[index][2] & 6 != 6 or info & 15 != 2:
            continue
        end = names.find(b"\0", off)
        if end < 0:
            raise ValueError("invalid ELF32 function name")
        name = names[off:end].decode("utf-8")
        linked.setdefault(name, set()).add(pc)

    expected = spec.RECOVERY_ROOTS if recovery else spec.ROOTS | (linked.keys() & spec.DIAGNOSTICS)
    if expected != rust["entry_peaks_bytes"].keys():
        raise ValueError("Rust entries do not match the linked image")
    platform = rust["recovery" if recovery else "platform"]
    boundaries = platform.get("storage_boundaries", {}) | platform.get("receiver_boundaries", {})
    prefix = {}
    callers = platform["prefix"] if recovery else platform["main_prefix"] | platform["capture_boot_frames"]
    for name, size in callers.items():
        if len(linked.get(name, ())) != 1:
            raise ValueError(f"unverified startup caller {name}")
        prefix[hex(next(iter(linked[name])))] = {"frame_bytes": size, "name": name}

    def instruction_bytes(pc, name, size=3):
        words = [body[pc-base:pc-base+size] for base, body in text
                 if 0 <= pc-base <= len(body)-size]
        if len(words) != 1:
            raise ValueError(f"unmapped or ambiguous executable address for {name}")
        return words[0]

    def frame(pc, name):
        # ENTRY a1, imm12 * 8. Dynamic allocations are checked separately.
        instruction = int.from_bytes(instruction_bytes(pc, name), "little")
        if instruction & 0xFFF != 0x136:
            raise ValueError(f"linked ENTRY frame mismatch at {name}")
        return (instruction >> 12) * 8

    shutdown_graph = {} if recovery else platform["wifi_stop"]
    terminal = {} if recovery else platform["hardware_reset"]
    sockets = {} if recovery else platform["socket_walk"]["functions"]
    cuts = {} if recovery else platform["socket_walk"]["cuts"]
    if not recovery:
        for name, pc in platform["socket_walk"]["netconn"].items():
            if linked.get(name) != {int(pc, 16)}:
                raise ValueError(f"unverified netconn symbol {name}")
    for group in (rust["functions"], platform["functions"], shutdown_graph, terminal,
                  sockets, cuts, boundaries, prefix):
        native = any(group is graph for graph in (platform["functions"], shutdown_graph, terminal, sockets))
        for addr, node in group.items():
            pc = int(addr, 16)
            name = node["name"]
            if group is sockets and addr in platform["socket_walk"]["dispatch"]:
                site = int(platform["socket_walk"]["dispatch"][addr], 16)
                if linked.get(name) != {pc} or instruction_bytes(site, name) != bytes.fromhex("e00800"):
                    raise ValueError(f"unverified socket CALLX8 in {name}")
            if (name in expected or name in {"app_main", "esp_sync_timekeeping_timers", "vTaskSuspendAll", "esp_wifi_stop", "esp_restart_noos"}
                    or group is boundaries or group is cuts
                    or (recovery and name in spec.RECOVERY_DRIVERS)):
                if linked.get(name) != {pc}:
                    raise ValueError(f"unverified ELF symbol address for {name}")
            if native and 0x40000000 <= pc < 0x40080000:
                continue
            extra = node["dynamic_bytes"] if native else 0
            if frame(pc, name) + extra != node["frame_bytes"]:
                raise ValueError(f"linked ENTRY frame mismatch at {name}")

    if not recovery:
        if __package__:
            from .check_storage_startup_stack import verify_storage_depths
            from .check_platform_stack import wifi_costs, socket_costs
            from .check_storage_drivers import SOCKET_LOG, RECEIVE_LOG, live_prefixes
        else:
            from check_storage_startup_stack import verify_storage_depths
            from check_platform_stack import wifi_costs, socket_costs
            from check_storage_drivers import SOCKET_LOG, RECEIVE_LOG, live_prefixes

        def read_entry(name, matches):
            addresses = [pc for symbol, pcs in linked.items() if matches(symbol) for pc in pcs]
            if len(addresses) != 1:
                raise ValueError(f"unverified SQLite symbol {name}")
            return frame(addresses[0], name)

        verify_storage_depths(rust, read_entry)
        # A failed stdout buffer allocation can leave a write-only stream
        # unbuffered. Reserve both formatter activations even if the linked
        # image never encounters that failure. This does not resolve dispatch
        # in vprintf or prove an upper bound on the other formatter paths.
        def entry(name):
            addresses = linked.get(name, ())
            if len(addresses) != 1:
                raise ValueError(f"unverified logging path symbol {name}")
            return frame(next(iter(addresses)), name)

        lock = "__retarget_lock_acquire_recursive"
        locks = [(pc, node) for pc, node in platform["functions"].items() if node["name"] == lock]
        if len(locks) != 1 or linked.get(lock) != {int(locks[0][0], 16)}:
            raise ValueError("unverified formatter lock")
        prefix = entry("vprintf") + 2 * entry("_vfprintf_r") + entry("__sbprintf")
        # The second activation may flush through /dev/console. Charge
        # the stream write, console forwarding to the secondary USB port,
        # and its separate recursive lock. The VFS call appears twice.
        # This reserves the path even if some branches are exclusive.
        # It does not certify stdout routing or all newlib callbacks.
        generic = "lock_acquire_generic"
        acquisitions = [(pc, node) for pc, node in platform["functions"].items()
                        if node["name"] == generic]
        if (len(acquisitions) != 1 or linked.get(generic) != {int(acquisitions[0][0], 16)}
                or acquisitions[0][0] not in locks[0][1]["callees"]):
            raise ValueError("unverified console lock subtree")
        output = sum(entry(name) for name in (
            "__sprint_r", "__sfvwrite_r", "_fflush_r", "__sflush_r", "__swrite",
            "esp_vfs_write", "console_write", "write", "esp_vfs_write",
            "usb_serial_jtag_write", "_lock_acquire_recursive"))
        console = output + acquisitions[0][1]["peak_bytes"]
        reserve = prefix + max(locks[0][1]["peak_bytes"], console)
        # Compute the largest retained prefix over all linked shutdown
        # paths, independently of the direct logging budget on this task.
        _, shutdown = wifi_costs(platform)
        for caller in ("watch", "start", "trial", "external"):
            limits = rust[f"required_{caller}_subtree_limits_bytes"]
            limit = limits["vprintf"]
            if reserve > limit:
                raise ValueError(f"{caller} formatter and lock require {reserve} B, limit {limit} B")
            if caller == "trial":
                if set(limits) != {"vprintf"}:
                    raise ValueError("unexpected restart from trial hold")
                continue
            limit = limits["esp_restart"]
            if shutdown + reserve > limit:
                raise ValueError(f"{caller} Wi-Fi shutdown and formatter require "
                                 f"{shutdown + reserve} B, limit {limit} B")
        # No socket callback is a proven leaf. Reserve the known cleanup
        # prefix plus the same two formatter activations and USB flush.
        for caller, chain in SOCKET_LOG.items():
            limit = rust["required_receiver_subtree_limits_bytes"][caller]
            live = entry(caller) + sum(entry(name) for name in chain)
            if live + reserve > limit:
                raise ValueError(f"{caller} cleanup and formatter require "
                                 f"{live + reserve} B, limit {limit} B")
            print(f"{caller} cleanup retains {live} B before vprintf, "
                  f"{limit - live - reserve} B beyond the conditional reserve.")
        costs = socket_costs(platform, rust["required_receiver_subtree_limits_bytes"])
        if costs != platform["socket_costs"]:
            raise ValueError("unverified socket costs")
        # Include the socket event callback with both receive frames
        # retained. Charge the pending child's drain on top as well.
        limit = rust["required_receiver_subtree_limits_bytes"]["lwip_recv"]
        held = sum(entry(name) for name in RECEIVE_LOG) + entry("netconn_drain")
        if held + reserve > limit:
            raise ValueError(f"receive event and formatter require {held + reserve} B, limit {limit} B")
        print(f"Receive event retains {held} B, leaving {limit - held - reserve} B after console reserve.")
        for caller, cost in costs.items():
            limit = cost["required_subtree_limits_bytes"]["vprintf"]
            if reserve > limit:
                raise ValueError(f"{caller} nested cleanup and formatter exceed limit by {reserve - limit} B")
            print(f"{caller} including nested drain leaves {limit - reserve} B after console reserve.")
        # A custom pbuf can return a Wi-Fi buffer to the ROM recycler.
        # Charge even the null-block diagnostic with both drains retained.
        # This is a selected target path, not an exhaustive driver table.
        def address(name):
            pc, = linked[name]
            return pc

        def call8(caller, offset, target):
            pc = address(caller) + offset
            word = int.from_bytes(instruction_bytes(pc, caller), "little")
            displacement = (word >> 6) - ((word >> 23) << 18)
            if word & 63 != 0x25 or (pc & ~3) + 4 + displacement * 4 != address(target):
                raise ValueError(f"unverified packet release call in {caller}")

        def literal(caller, offset, opcode, value, following):
            pc = address(caller) + offset
            op = instruction_bytes(pc, caller)
            source = ((pc + 3) & ~3) + (int.from_bytes(op[1:], "little") - 65536) * 4
            if (op[0] != opcode or instruction_bytes(pc+3, caller) != following
                    or int.from_bytes(instruction_bytes(source, caller, 4), "little") != value):
                raise ValueError(f"unverified packet release literal in {caller}")

        call8("wifi_free", 7, "esp_wifi_internal_free_rx_buffer")
        literal("esp_wifi_internal_free_rx_buffer", 6, 0x81, 0x40005628, bytes.fromhex("e00800"))
        # The pinned ROM veneer targets ppRecycleRxPkt at 0x4003f3a4.
        # It retains 32 bytes across the optional call at offset 0x1d
        # through pp_wdev_funcs[0x1b8/4]. Verify the linked slot initializer.
        literal("wdev_funcs_init", 0x2ee, 0x21, address("wDev_AppendRxBlocks"),
                bytes.fromhex("226a6e"))
        call8("wDev_AppendRxBlocks", 0x31, "wifi_log")
        # The ROM then calls slot 0x130 with the same packet. The two
        # callees run sequentially. Include the fallback for an unknown
        # packet kind even if this caller normally supplies a known kind.
        literal("wdev_funcs_init", 0x21c, 0x21, address("esf_buf_recycle"),
                bytes.fromhex("226a4c"))
        call8("esf_buf_recycle", 0xd5, "esf_buf_recycle_default_handler")
        call8("esf_buf_recycle_default_handler", 0x13, "wifi_log")
        log = platform["wifi_stop"]
        # The full walk decodes the guarded packet-kind switch and both
        # OS dispatch paths. Bind the report to the actual adapter slots,
        # since multiple mutex wrappers have identical symbol names.
        recycler = hex(address("esf_buf_recycle"))
        if len(wifi_tables) != 1 or recycler not in log:
            raise ValueError("unverified Wi-Fi recycler table")
        for offset, target in ((84, "mutex_lock_wrapper"), (88, "mutex_unlock_wrapper"),
                               (176, "free")):
            method, = struct.unpack_from("<I", wifi_tables[0], offset)
            if (method not in linked.get(target, ()) or hex(method) not in log[recycler]["callees"]
                    or log.get(hex(method), {}).get("name") != target):
                raise ValueError(f"unverified recycler dispatch at {offset}")
        release = live_prefixes(log, recycler)
        before = 32 + entry("wifi_free") + entry("esp_wifi_internal_free_rx_buffer")
        recycle_peak = before + log[recycler]["peak_bytes"]
        recycle_log = before + release[hex(address("vprintf"))]
        for caller, callee in (("wifi_log", "coffee_wifi_log"),
                               ("coffee_wifi_log", "esp_log_writev"),
                               ("esp_log_writev", "esp_log_va"), ("esp_log_va", "vprintf")):
            if hex(address(callee)) not in log[hex(address(caller))]["callees"]:
                raise ValueError(f"unverified packet logger from {caller}")
        driver = max(entry("wDev_AppendRxBlocks"),
                     entry("esf_buf_recycle") + entry("esf_buf_recycle_default_handler"))
        held = 32 + driver + sum(entry(name) for name in (
            "wifi_free", "esp_wifi_internal_free_rx_buffer",
            "wifi_log", "coffee_wifi_log", "esp_log_writev", "esp_log_va"))
        for caller, cost in costs.items():
            limit = cost["required_callback_limits_bytes"]["esp_netif_free_rx_buffer"]
            required = max(recycle_peak, recycle_log + reserve, held + reserve)
            if required > limit:
                raise ValueError(f"{caller} Wi-Fi packet release and formatter require "
                                 f"{required} B, limit {limit} B")
            print(f"{caller} Wi-Fi recycler peaks at {recycle_peak} B through checked frames, "
                  f"leaving {limit - required} B after console reserve.")
        print(f"Unbuffered output reserve {reserve} B including {prefix} B of formatter frames "
              f"and {console} B for USB console output. "
              f"Wi-Fi shutdown adds {shutdown} B. The formatter remains conditional, including during restart.")
        bindings = platform["shot_binding_frames"] | platform["uart_binding_frames"]
        for name, size in bindings.items():
            pcs = linked.get(name, ())
            if len(pcs) != 1 or frame(next(iter(pcs)), name) != size:
                raise ValueError(f"unverified workspace binding frame {name}")


def verify_receipt(elf, receipt, *, recovery=False):
    report = json.loads(receipt.read_text())
    raw = elf.read_bytes()
    if report["result"] != "PASS" or report["elf_sha256"] != hashlib.sha256(raw).hexdigest():
        raise ValueError("receipt does not record a pass for this firmware ELF")
    verify_rust_bounds(report["rust"], recovery=recovery)
    if recovery:
        if __package__:
            from . import check_recovery_stack
        else:
            import check_recovery_stack
        check_recovery_stack.verify(report["rust"])
    verify_linked_frames(raw, report["rust"], recovery)
    print("PASS: ELF identity, linked ENTRY frames and recorded stack arithmetic. "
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
        raw = elf.read_bytes()
        if hashlib.sha256(raw).hexdigest() != original_hash:
            raise ValueError("original firmware ELF changed during stack checks")
        verify_linked_frames(raw, rust, recovery)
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
                        help="check ELF identity, linked frames and graph arithmetic without Xtensa tools")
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
