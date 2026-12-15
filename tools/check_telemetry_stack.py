#!/usr/bin/env python3
"""Follow linked telemetry and brew tasks, and check selected paths of other workers."""
import argparse
import json
import re
import sys
from pathlib import Path

if __package__:
    from . import check_rust_stack, check_platform_stack
    from .check_storage_startup_stack import (
        _compiled_frame,
        _direct_edges,
        _parse_direct_edges,
        _parse_frames,
        _parse_symbols,
        _run,
    )
    from .data_plane_source import read_data_plane_source
    from .native_source import read_native_source
else:
    import check_rust_stack
    import check_platform_stack
    from check_storage_startup_stack import (
        _compiled_frame,
        _direct_edges,
        _parse_direct_edges,
        _parse_frames,
        _parse_symbols,
        _run,
    )
    from data_plane_source import read_data_plane_source
    from native_source import read_native_source


ROOT = Path(__file__).resolve().parents[1]
BREW_RUNTIME = ROOT / "firmware/native_transport/brew_runtime.c"

# Conservative bounds for the pinned ESP32-S3 port: the 316 B coprocessor
# save area rounds to 320 B at 16 B alignment, with up to 16 B top alignment
# loss. The downward-growing FreeRTOS stack checks its lowest four words
# against 0xa5a5a5a5. Leave them untouched even after IRQ admission.
COPROCESSOR_SAVE_AREA_BYTES = 316
STACK_ALIGNMENT_BYTES = 16
IRQ_STACK_BYTES = 192
IRQ_CONTEXT_SPILL_BYTES = 16
CANARY_BYTES = 4 * 4
FIXED_PORT_RESERVE_BYTES = (
    ((COPROCESSOR_SAVE_AREA_BYTES + STACK_ALIGNMENT_BYTES - 1) //
     STACK_ALIGNMENT_BYTES) * STACK_ALIGNMENT_BYTES + STACK_ALIGNMENT_BYTES + CANARY_BYTES
)
MINIMUM_IRQ_ADMISSION_BYTES = IRQ_STACK_BYTES + IRQ_CONTEXT_SPILL_BYTES


def verify_port_layout(objdump, elf, symbols, *, recovery=False):
    """Match the pinned stack layout to initialization in this ELF."""
    nm = Path(objdump).with_name("xtensa-esp32s3-elf-nm")
    listing = _run([str(nm), "-n", str(elf)])
    tls = re.findall(r"^([0-9a-f]+) A _thread_local_(?:data|bss)_(?:start|end)$", listing, re.M)
    if len(tls) != 4 or len(set(tls)) != 1:
        raise ValueError("unaccounted task-local storage in the ELF")
    init = _select_symbol(symbols, "port initialization", lambda n: n == "pxPortInitialiseStack")
    code = _disassemble(objdump, elf, init)
    constants = {int(m[1], 0) & 0xffffffff for m in
                 re.finditer(r"\bmovi\s+a\d+,\s*(-?(?:0x[0-9a-f]+|[0-9]+))", code)}
    if not {(-COPROCESSOR_SAVE_AREA_BYTES) & 0xffffffff,
            (-IRQ_STACK_BYTES) & 0xffffffff, IRQ_STACK_BYTES} <= constants:
        raise ValueError("unverified coprocessor or exception frame size")
    wrapper = "<vPortTaskWrapper>" in code
    if wrapper != recovery or (not wrapper and not re.search(r"\bs32i(?:\.n)?\s+a3, a\d+, 4\b", code)):
        raise ValueError("changed FreeRTOS task entry wrapper")
    print(f"Verified empty task TLS, {COPROCESSOR_SAVE_AREA_BYTES} B coprocessor "
          f"area, {IRQ_STACK_BYTES} B exception frame, {CANARY_BYTES} B canary reserve")


def _created_tasks(assembly, create):
    """Read task arguments assembled in the basic block ending at CALL8.

    Forget all registers at any split, join or discontinuity, including
    alignment gaps. Do not infer a value from a different predecessor.
    """
    lines = [m for line in assembly.splitlines() if (m := check_rust_stack.INSTRUCTION.match(line))]
    boundaries = {int(m[4].partition("<")[0].split(",")[-1].strip(), 16) for m in lines
                  if m[3] in check_rust_stack.BRANCHES or m[3] == "j"}
    found = {}
    pending = {}
    end = 0
    for m in lines:
        pc, op = int(m[1], 16), m[3]
        if pc in boundaries or pc != end:
            pending.clear()
        end = pc + len(m[2]) // 2
        args = [v.strip() for v in m[4].split(",")]
        dst = args[0]
        if op in ("call8", "callx8"):
            target = int(dst.split()[0], 16) if op == "call8" else pending.get(dst)
            if target == create:
                entry = pending.get("a10")
                if not entry or entry in found or not pending.get("a12"):
                    raise ValueError(f"unverified task arguments at {pc:#x}")
                found[entry] = (pending["a12"], pending.get("a13"), pending.get("a14"))
            pending.clear()
        elif op == "l32r":
            # A demangled symbol between the pool address and the loaded
            # word may itself contain commas (e.g. C++ parameter lists).
            literal = re.search(r"\(([0-9a-f]+)(?: |\))", m[4])
            pending[dst] = int(literal[1], 16) if literal else None
        elif op in ("movi", "movi.n"):
            pending[dst] = int(args[1], 0)
        elif op == "slli" and pending.get(args[1]) is not None:
            pending[dst] = (pending[args[1]] << int(args[2], 0)) & 0xffffffff
        elif op == "mov.n" or (op == "or" and args[1] == args[2]):
            pending[dst] = pending.get(args[1])
        elif op in check_rust_stack.WRITES:
            pending.pop(dst, None)
        elif op not in check_rust_stack.STORES | {"nop", "nop.n", "memw"}:
            pending.clear()
    return found



def _transport_stack(objdump, elf, symbols, frame_sets, source, rust, reserve, paths, platform):
    """Bound the UART paths through synchronous forwarding and diagnostic capture."""
    uart = read_native_source("coffee_uart.c")

    def constant(text, pattern):
        values = re.findall(pattern, text)
        if len(values) != 1:
            raise RuntimeError(f"unknown task reservation for {pattern}")
        return int(values[0])

    def budget(text, pattern):
        return constant(text, pattern) - reserve

    worker = budget(uart, r"#define COFFEE_WORKER_STACK_BYTES (\d+)")
    supervisor = budget(uart, r"#define COFFEE_SUPERVISOR_STACK_BYTES (\d+)")
    storage = budget(source, r"constexpr uint32_t kStorageTaskStackBytes = (\d+);")
    functions = {}
    code = {}

    def symbol(name):
        if name not in functions:
            functions[name] = _select_symbol(symbols, name, lambda n: (
                n == name or n.startswith(name + "$constprop$") or n.startswith(name + "$isra$")
                or n.startswith("(anonymous namespace)::" + name + "(")
                or (name == "capture_output" and n.startswith("CoffeeShotRecorder::capture_output("))
                or (name == "encode_record" and n.startswith("_ZN12_GLOBAL__N_113encode_recordE"))))
        return functions[name]

    def assembly(name):
        if name not in code:
            code[name] = _disassemble_blocks(objdump, elf, symbol(name))
        return code[name]

    def frame(name):
        return _compiled_frame(frame_sets, symbol(name), name)

    verified = set()

    def path(*names):
        for caller, callee in zip(names, names[1:]):
            if (caller, callee) in verified:
                continue
            listing = assembly(caller)
            _require_direct_or_adjacent_literal_call(
                _parse_direct_edges(listing), listing,
                symbol(caller), symbol(callee))
            verified.add((caller, callee))
        return sum(frame(name) for name in names[:-1]) + rust[names[-1]]

    def check(label, depth, available):
        if depth > available:
            raise RuntimeError(f"{label} needs {depth} B, only {available} B available")
        paths[label] = {"depth_bytes": depth, "available_bytes": available}
        print(f"{label}: {depth} B of {available} B")

    # Verify the actual CALL8 entry, byte count and priority. The FreeRTOS
    # tasks are created by these two functions, before returning to the VM.
    create = symbol("xTaskCreatePinnedToCore")[0]
    application = _created_tasks(assembly("coffee_data_plane_start"), create)
    brew = _created_tasks(assembly("coffee_brew_runtime_start"), create)
    linked_tasks = {}
    for task, (size, priority) in check_platform_stack.APPLICATION_TASKS.items():
        address = symbol(task)[0]
        table = brew if task == "coffee_brew_task" else application
        actual = table.get(address)
        if not actual or (actual[0], actual[2]) != (size, priority):
            raise ValueError(f"unverified {task} creation: {actual}")
        linked_tasks[task] = {"address": hex(address), "bytes": size, "priority": priority}
    if len(application) != len(linked_tasks) - 1 or len(brew) != 1:
        raise ValueError("unexpected worker task creation")
    platform.tasks = linked_tasks

    # Cold boot enters before the VM starts, on the newly created mp_task.
    # This path does not include unrelated LittleFS reads or hashing.
    boot_budget = _boot_stack_bytes(assembly("app_main"), symbol("app_main"),
        frame("app_main"), symbol("mp_task"), symbol("xTaskCreatePinnedToCore")) - reserve
    boot = ("mp_task", "coffee_machine_boot")
    check("Cold boot hardware profile", path(*boot, "coffee_machine_profile_load",
          "coffee_machine_profile_decode"), boot_budget)
    claim = path(*boot, "coffee_reservation_preclaim")
    release = path(*boot, "coffee_reservation_release")
    for callback, prefix in zip(check_platform_stack.BOOT, (claim, release), strict=True):
        addr = symbol(callback)[0]
        if f"({addr:x} <{callback}>)" not in assembly("coffee_machine_boot"):
            raise RuntimeError(f"unverified cold boot callback {callback}")
        platform.charge(callback, addr, prefix, boot_budget, paths)
    check("Cold boot UART ownership", claim + path("idf_claim_reservation",
          "coffee_machine_uart_reserve_native", "coffee_owner_claim_mask"), boot_budget)
    check("Cold boot UART release before driver", release + frame("idf_release_reservation"),
          boot_budget)

    forward = "coffee_forward_serialized_chunk"
    control = "forward_control_frame"
    target = "forward_target_chunk"
    selected = "process_selected_worker_member"
    service = ("service_control_direction", "service_control_direction$part$0")
    event = "forward_control_service_event"
    read = "forward_read_chunk"
    # A queue wakeup may flush a pending partial frame. Charge every
    # intervening service frame, including the compiler-split function.
    prefixes = [("native_worker", *service), ("native_worker", selected, *service),
                ("native_worker", "worker_finish")]
    service_tx = max(path(*prefix, *suffix) for prefix in prefixes
                     for suffix in ((event, control, forward), (read, target, forward)))
    tx = max(path("native_worker", control, forward),
             path("native_worker", read, target, forward),
             path("native_worker", selected, target, forward), service_tx)
    authorize = "coffee_control_authorize_event"
    steam = "coffee_control_steam_water_mode_update"
    complete = ("complete_control_event", "coffee_control_complete_event")
    check("UART control feed and injection", max(
        path("native_worker", *suffix) for suffix in (
            ("coffee_control_feed_byte",), (authorize,), (steam,),
            ("steam_water_prepare_event", steam), complete,
            ("coffee_control_take_injection",), ("coffee_control_finish_injection",))), worker)
    check("UART control service and completion", max(
        path(*prefix, *suffix) for prefix in prefixes for suffix in (
            ("coffee_control_service_direction",), (event, authorize), (event, *complete))), worker)
    check("UART control initialization",
          path("native_supervisor", "coffee_control_core_init"), supervisor)
    check("UART forwarding before callbacks", tx, worker)
    # Even though some callbacks run one frame higher, charge each
    # complete native subtree at the deepest compiled forwarding prefix.
    for callback in check_platform_stack.TX:
        address = symbol(callback)[0]
        if not all(f"({address:x} <{callback}>)" in assembly(fn) for fn in (control, target)):
            raise RuntimeError(f"missing UART callback {callback}")
        platform.charge(callback, address, tx, worker, paths)

    lifecycle = max(path("native_supervisor", "coffee_lifecycle_start_with_snapshot"),
                    path("native_supervisor", "supervisor_cleanup", "coffee_lifecycle_stop"))
    check("UART lifecycle before callbacks", lifecycle, supervisor)
    table = symbol("coffee_idf_ops")
    for caller in ("native_supervisor", "supervisor_cleanup"):
        if f"({table[0]:x} <coffee_idf_ops>)" not in assembly(caller):
            raise RuntimeError(f"unverified UART lifecycle table in {caller}")
    _verify_callbacks(objdump, elf, table,
                      [symbol(n)[0] for n in check_platform_stack.SUPERVISOR_TABLE])
    publish = "publish_lifecycle_view"
    if f"({symbol(publish)[0]:x} <{publish}>)" not in assembly("native_supervisor"):
        raise RuntimeError("unverified UART lifecycle publisher")
    for name in sorted(check_platform_stack.SUPERVISOR):
        platform.charge(name, symbol(name)[0], lifecycle, supervisor, paths)
    storage -= constant(source, r"constexpr uint32_t kStorageTaskStackReserveBytes = (\d+);")
    table = _select_symbol(symbols, "storage driver", lambda n: n.endswith("::storage_driver"))
    _verify_callbacks(objdump, elf, table, [symbol("storage_dispatch")[0], 0])
    if application[symbol("coffee_storage_task")[0]][1] != table[0]:
        raise ValueError("unexpected storage task argument")
    prefix = platform.retained["coffee_storage_task"]
    check("Storage capture JSONL", prefix + path("storage_dispatch", "storage_service",
          "storage_capture", "encode_record", "coffee_capture_record_jsonl"), storage)
    fit = ("storage_dispatch", "storage_service", "storage_shot_service", "temperature_fit_after_close")
    check("Storage thermal calibration", prefix + max(
        path(*fit, "coffee_temperature_model_fit_reset"),
        path(*fit, "temperature_fit_page", "coffee_temperature_model_fit_observe"),
        path(*fit, "coffee_temperature_model_fit_finish")), storage)

    # BLE manager and telemetry call the same timer owner on different stacks.
    manager = budget(read_native_source("coffee_ble.c"), r"#define COFFEE_BLE_MANAGER_STACK_BYTES (\d+)")
    task = "manager_task"
    gatt = max(path(task, "coffee_scale_gatt_" + operation) for operation in (
        "setup_begin_peer_mtu", "setup_begin_wait_peer_mtu", "setup_mtu_result",
        "setup_peer_mtu_result", "service_event", "characteristic_event", "descriptor_event"))
    if check_rust_stack.DIAGNOSTICS.intersection(rust):
        if not check_rust_stack.DIAGNOSTICS.issubset(rust):
            raise RuntimeError("incomplete Bluetooth diagnostic entry set")
        probe = max(path(task, "coffee_scale_gatt_command_probe_" + operation)
                    for operation in ("begin", "descriptor_event", "subscription_result"))
        check("BLE command probe before callbacks", probe, manager)
        # Discovery and the optional command probe use the same GATT table.
        gatt = max(gatt, probe)
        check("BLE probe transitions", max(
            path(task, "diagnostic_probe_event_matches", "coffee_scale_diag_probe_matches"),
            *(path(task, "coffee_scale_diag_probe_" + operation)
              for operation in ("start", "finish", "reject", "disconnect"))), manager)
    check("BLE discovery before callbacks", gatt, manager)
    callbacks = ("gatt_exchange_mtu", "gatt_discover_service", "gatt_discover_characteristics",
                 "gatt_discover_descriptors", "gatt_write_cccd")
    if f"({symbol('gatt_ops')[0]:x} <gatt_ops>)" not in assembly(task):
        raise RuntimeError("BLE manager does not reference the checked GATT table")
    _verify_callbacks(objdump, elf, symbol("gatt_ops"), [0] + [symbol(fn)[0] for fn in callbacks])
    check("BLE discovery through adapter entry", gatt + max(map(frame, callbacks)), manager)
    print(f"Required external bound for each complete GATT callback: <= {manager - gatt} B")
    check("BLE parsing and live sample", max(path(task, "coffee_scale_" + operation)
        for operation in ("parse_advertisement", "processor_process_one", "live_publish",
                          "record_event_from_frame", "tare_verify_candidate")), manager)
    timer = "advance_brew_timer"
    queue = "process_brew_timer_events_locked"
    check("BLE timer transitions", path(task, timer, queue, "coffee_timer_drain"), manager)
    check("BLE timer writes", max(path(task, timer, "coffee_timer_prepare"),
        path(task, timer, "coffee_timer_receipt")), manager)
    check("Storage queue and retry schedule", rust["coffee_storage_task"], storage)
    panel = "coffee_panel_service"
    display = "coffee_display_task"
    budget_display = _configured_task_stack_bytes(source, "coffee_display_timing::" + display) - reserve
    table = _select_symbol(symbols, "panel driver", lambda n: n.endswith("::panel_driver"))
    _verify_callbacks(objdump, elf, table, [symbol(panel)[0]])
    if application[symbol(display)[0]][1] != table[0]:
        raise ValueError("unexpected display task argument")
    port = _select_symbol(symbols, "pump driver", lambda n: n.endswith("::s_port_driver"))
    if application[symbol("coffee_pump_task")[0]][1] != port[0]:
        raise ValueError("unexpected pump task argument")
    prefix = platform.retained[display]
    check("Display power and presentation", rust[display], budget_display)
    check("Display shot-start UTC", prefix +
          path(panel, "display_refresh_model", "coffee_display_utc"), budget_display)
    check("Display layout interpreter", prefix +
          path(panel, "display_render_pass", "coffee_display_next"), budget_display)
    check("Display shot observation and graph", prefix + max(
        path(panel, "display_refresh_model", leaf)
        for leaf in ("coffee_display_shot_observation", "coffee_display_update")), budget_display)
    limits = {name: supervisor - lifecycle for name in check_platform_stack.SUPERVISOR_TABLE
              if name not in check_platform_stack.SUPERVISOR}
    limits["each_gatt_callback"] = manager - gatt
    return limits


def _boot_stack_bytes(assembly, app, frame, task, create):
    """Verify mp_task and the byte count in the pinned app_main's CALL8 arguments."""
    code = check_rust_stack.decode(assembly, app[0], app[1], frame)
    # The pinned app_main is straight-line. Between the last startup
    # call and task creation the compiler builds 16 KiB as 1 << 14.
    pending = {}
    sizes = []
    for _, op, args in code.values():
        if op in ("entry", "retw.n", "retw", "s32i", "s32i.n", "nop", "nop.n"):
            continue
        if op in ("call8", "callx8"):
            dest = int(args[0].split()[0], 16) if op == "call8" else pending.get(args[0])
            if dest == create[0] and pending.get("a10") == task[0]:
                sizes.append(pending.get("a12"))
            pending.clear()
        elif op == "l32r":
            literal = re.search(r"\(([0-9a-f]+)(?: |\))", args[1])
            pending[args[0]] = int(literal[1], 16) if literal else None
        elif op in ("movi", "movi.n"):
            pending[args[0]] = int(args[1], 0)
        elif op == "slli" and pending.get(args[1]) is not None:
            pending[args[0]] = (pending[args[1]] << int(args[2], 0)) & 0xffffffff
        else:
            raise ValueError(f"unrecognized task creation instruction {op}")
    if sizes != [16384]:
        raise ValueError(f"unverified mp_task stack reservation {sizes}")
    return sizes[0]


def _table_words(objdump, elf, table):
    address, size, _ = table
    dump = _run([str(objdump), "-s", "--start-address=%#x" % address,
                 "--stop-address=%#x" % (address + size), str(elf)])
    words = []
    for line in dump.splitlines():
        columns = line.split()
        if not columns or not re.fullmatch(r"[a-f0-9]{8}", columns[0]):
            continue
        if int(columns[0], 16) != address + 4 * len(words):
            raise RuntimeError(f"discontinuous operations table {table[2]}")
        for value in columns[1:5]:
            if not re.fullmatch(r"[a-f0-9]{8}", value):
                break
            words.append(int.from_bytes(bytes.fromhex(value), "little"))
    return words


def _verify_callbacks(objdump, elf, table, expected):
    # Check the ordered little-endian words of the linked adapter, including
    # every callback assumed by a selected path. None skips unselected slots.
    size = table[1]
    words = _table_words(objdump, elf, table)
    if (size != 4 * len(expected) or len(words) != len(expected) or
            any(a is not None and a != b for a, b in zip(expected, words))):
        raise RuntimeError(f"unexpected {table[2]} dispatch table {words} vs {expected}")


def _pressure_stack(objdump, elf, symbols, frame_sets, source, rust, reserve, paths, platform):
    """Charge both acquisition calls through the IDF transfer and ROM paths."""
    sizes = re.findall(r"constexpr int kPumpStrengthTaskStackBytes = (\d+);", source)
    if len(sizes) != 1:
        raise RuntimeError("expected one pump task stack reservation")
    budget = int(sizes[0]) - reserve

    def symbol(name):
        return _select_symbol(symbols, name, lambda n: n == name or
                              n.startswith("(anonymous namespace)::" + name + "(")
                              or (name == "pump_strength_pressure_step" and
                                  n.startswith("_ZN12_GLOBAL__N_127pump_strength_pressure_stepERNS_12PumpDimmerIoE$isra$")))

    task, wrapper, sample, acquire = map(symbol, (
        "pump_strength_task", "pump_strength_pressure_step", "coffee_port_sample",
        check_rust_stack.PRESSURE))

    def require(caller, callee):
        _require_direct_or_adjacent_literal_call(
            _direct_edges(objdump, elf, caller), _disassemble(objdump, elf, caller),
            caller, callee)

    def frame(sym):
        return _compiled_frame(frame_sets, sym, sym[2])

    # The Rust FreeRTOS entry holds the port and acquisition state across
    # the entire worker callback. Charge even its non-overlapping branches.
    table = _select_symbol(symbols, "pump driver", lambda n: n.endswith("::s_port_driver"))
    _verify_callbacks(objdump, elf, table, [task[0]] + [None] * 9)
    prefix = rust["coffee_pump_task"] + frame(task)
    require(task, wrapper)
    require(wrapper, sample)
    require(sample, acquire)
    prime = symbol("coffee_brew_startup_prime_safe")
    for name in ("pump_strength_startup_gate_ready", "pump_strength_interface_change_safe"):
        gate = symbol(name)
        require(task, gate)
        require(gate, prime)
        depth = prefix + frame(gate) + rust[prime[2]]
        if depth > budget:
            raise RuntimeError(f"{name} exceeds the pump task stack")
        paths["Pump " + name] = {"depth_bytes": depth, "available_bytes": budget}
        print(f"Pump through {name}: {depth} B of {budget} B")
    base = prefix + frame(wrapper)
    internal = base + rust[sample[2]]
    if internal > budget:
        raise RuntimeError("pressure calculation exceeds the pump task stack")
    paths["Pump pressure before external I/O"] = {"depth_bytes": internal, "available_bytes": budget}
    print(f"Pump pressure path before external I/O: {internal} B of {budget} B")
    caller = _disassemble(objdump, elf, wrapper)
    for operation, driver in (("start", "i2c_master_transmit"), ("read", "i2c_master_receive")):
        callback = symbol(f"pump_pressure_{operation}_conversion")
        if f"({callback[0]:x} <{callback[2]}>)" not in caller:
            raise RuntimeError(f"pressure callback address missing for {operation}")
        callee = symbol(driver)
        require(callback, callee)
        # The retained depth follows every nested Rust helper to dispatch.
        retained = platform.retained[sample[2]]
        platform.charge(callback[2], callback[0], base + retained, budget, paths)
        if platform.edges[callback[0]] != {callee[0]}:
            raise RuntimeError(f"additional calls in {callback[2]}")



def _configured_brew_task_stack_bytes():
    source = BREW_RUNTIME.read_text(encoding="utf-8")
    matches = re.findall(r"^#define\s+BREW_TASK_STACK_BYTES\s+(\d+)U?\s*$",
                         source, re.MULTILINE)
    if len(matches) != 1:
        raise RuntimeError("expected one literal BREW_TASK_STACK_BYTES")
    return int(matches[0])


def _select_symbol(symbols, label, predicate, caller_disassembly=None):
    found = [symbol for symbol in symbols if predicate(symbol[2])]
    if caller_disassembly is not None:
        # Separate translation units can emit different local copies with the
        # same demangled name. Charge the frame at the caller's target address.
        addresses = {int(address, 16) for address in re.findall(
            r"\bcall8\s+([0-9a-fA-F]+)\s+<", caller_disassembly)}
        found = [symbol for symbol in found if symbol[0] in addresses or
                 _adjacent_literal_call_count(caller_disassembly, symbol)]
    if len(found) != 1:
        names = ", ".join(symbol[2] for symbol in found) or "none"
        raise RuntimeError("expected one %s symbol, found %d (%s)" %
                           (label, len(found), names))
    return found[0]


def _symbol_target_matches(target, symbol):
    name = symbol[2]
    return target == name or target.startswith(name + "+")


def _require_direct_call(edges, caller, callee):
    matches = [kind for kind, target in edges
               if kind.startswith("call") and _symbol_target_matches(target, callee)]
    if not matches:
        raise RuntimeError("compiled direct call edge missing: %s -> %s" %
                           (caller[2], callee[2]))
    return len(matches)


def _adjacent_literal_call_count(disassembly, callee):
    """Resolve only an immediately consumed Xtensa l32r call target."""
    instruction_re = re.compile(
        r"^\s*([0-9a-fA-F]+):\s+(?:[0-9a-fA-F]{2,8}\s+)+"
        r"([a-zA-Z][a-zA-Z0-9.]*)\s*(.*)$")
    literal_re = re.compile(
        r"^\s*(a\d+)\s*,\s*[0-9a-fA-F]+\s+<.*>\s+"
        r"\(\s*([0-9a-fA-F]+)\s+<(.+)>\s*\)\s*$")
    instructions = []
    for line in disassembly.splitlines():
        match = instruction_re.match(line)
        if match is not None:
            instructions.append((int(match.group(1), 16), match.group(2),
                                 match.group(3)))
    matches = 0
    for index, (address, mnemonic, operands) in enumerate(instructions[:-1]):
        if mnemonic != "l32r":
            continue
        literal = literal_re.match(operands)
        if literal is None or int(literal.group(2), 16) != callee[0] or \
                not _symbol_target_matches(literal.group(3), callee):
            continue
        # A restarted decode can leave a gap between consecutive listing
        # lines. The three-byte l32r must end exactly at the call.
        next_address, next_mnemonic, next_operands = instructions[index + 1]
        if next_address != address + 3:
            continue
        call = re.match(r"^\s*(a\d+)\b", next_operands)
        if next_mnemonic == "callx8" and call is not None and \
                call.group(1) == literal.group(1):
            matches += 1
    return matches


def _require_direct_or_adjacent_literal_call(edges, disassembly, caller, callee):
    direct = [kind for kind, target in edges
              if kind.startswith("call") and _symbol_target_matches(target, callee)]
    if direct:
        return len(direct)
    literal = _adjacent_literal_call_count(disassembly, callee)
    if literal:
        return literal
    raise RuntimeError(
        "compiled direct or verified literal call edge missing: %s -> %s" %
        (caller[2], callee[2]))


def _configured_task_stack_bytes(source, task="coffee_telemetry_task"):
    matches = re.findall(
        r"\bxTaskCreate\(\s*" + re.escape(task) + r"\s*,\s*\"[^\"]+\"\s*,\s*(\d+)",
        source)
    if len(matches) != 1:
        raise RuntimeError("expected one literal %s stack size, found %d" %
                           (task, len(matches)))
    return int(matches[0])


def _disassemble(objdump, elf, symbol):
    address, size, _name = symbol
    return _run([str(objdump), "-dC",
                 "--start-address=0x%x" % address,
                 "--stop-address=0x%x" % (address + size), str(elf)])


def _switch_entries(objdump, elf, symbol, code):
    """Locate case boundaries for selected call-edge witnesses only.

    Xtensa can pad after a jump with zero bytes. In particular the MTU
    case in the BLE manager follows a jump and two pad bytes. A linear
    decode there invents a branch into the middle of its own call site.
    Seed the listing with local code addresses in the indexed table.
    Whole-subtree analysis still rejects an unresolved JX.
    """
    start, size, name = symbol
    lines = [m for line in code.splitlines() if (m := check_rust_stack.INSTRUCTION.match(line))]
    targets = set()
    for i, op in enumerate(lines):
        if i < 3 or op[3] != "jx":
            continue
        load, scale, fetch = lines[i - 3:i]
        if (load[3] != "l32r" or scale[3] != "addx4" or fetch[3] not in ("l32i", "l32i.n")
                or fetch[4].split(",")[0] != op[4]):
            continue
        literal = re.search(r"\(([0-9a-f]+)(?: |\))", load[4])
        if literal is None:
            continue
        table = (int(literal[1], 16), 256, name)
        for pc in _table_words(objdump, elf, table):
            if not start < pc < start + size:
                break
            targets.add(pc)
    return targets


def _case_blocks(objdump, elf, symbol, code, cases):
    # Decode reachable blocks independently. Restarting one linear suffix
    # would discard the case boundaries already recovered farther down.
    start, size, name = symbol
    end = start + size
    pending = [start, *sorted(cases)]
    lines, visited = {}, {}

    def add(listing):
        for line in listing.splitlines():
            if match := check_rust_stack.INSTRUCTION.match(line):
                lines[int(match[1], 16)] = match

    add(code)
    while pending:
        pc = pending.pop()
        while pc not in visited:
            if not start <= pc < end:
                raise RuntimeError(f"branch outside {name} at {pc:#x}")
            if pc not in lines:
                add(_disassemble(objdump, elf, (pc, end - pc, name)))
            if pc not in lines:
                raise RuntimeError(f"missing instruction in {name} at {pc:#x}")
            match = lines[pc]
            visited[pc] = match
            op = match[3]
            if op in check_rust_stack.BRANCHES or op == "j":
                pending.append(int(match[4].partition("<")[0].split(",")[-1].split()[0], 16))
            if op in ("j", "jx", "retw", "retw.n", "ill"):
                break
            pc += len(match[2]) // 2
    previous = start
    for pc in sorted(visited):
        if pc < previous:
            raise RuntimeError(f"overlapping instructions in {name} at {pc:#x}")
        previous = pc + len(visited[pc][2]) // 2
    return "\n".join(visited[pc][0] for pc in sorted(visited))


def _disassemble_blocks(objdump, elf, symbol):
    """Restart at branch destinations swallowed by Xtensa alignment padding.

    A linear decode can consume the first byte of a live block as part
    of a dead instruction after a return or jump. This happens in the
    shot factory and the BLE timer queue handoff on different builds.
    """
    code = _disassemble(objdump, elf, symbol)
    return _case_blocks(objdump, elf, symbol, code,
                        _switch_entries(objdump, elf, symbol, code))


def _check_elf(elf, toolchain_dir, fixed_reserve, irq_admission, evidence_path=None):
    nm = toolchain_dir / "xtensa-esp32s3-elf-nm"
    objdump = toolchain_dir / "xtensa-esp32s3-elf-objdump"
    readelf = toolchain_dir / "xtensa-esp32s3-elf-readelf"
    for tool in (nm, objdump, readelf):
        if not tool.is_file():
            raise RuntimeError("Xtensa tool not found: %s" % tool)
    if not elf.is_file():
        raise RuntimeError("ELF not found: %s" % elf)

    data_plane_source = read_data_plane_source("storage", "telemetry", "brew")
    task_bytes = _configured_task_stack_bytes(data_plane_source)
    frame_budget = task_bytes - fixed_reserve - irq_admission
    if frame_budget <= 0:
        raise RuntimeError("configured telemetry stack is consumed by its reserves")

    symbols = _parse_symbols(_run([str(nm), "-C", "-S", str(elf)]))
    frame_sets = _parse_frames(
        _run([str(readelf), "--debug-dump=frames", str(elf)]))
    verify_port_layout(objdump, elf, symbols)
    evidence = {"port_reserve_bytes": fixed_reserve, "irq_reserve_bytes": irq_admission}
    rust = check_rust_stack.check(objdump, elf, symbols, frame_sets, evidence)
    paths = evidence["selected_task_paths"] = {}
    platform = check_platform_stack.Platform(objdump, elf, symbols, frame_sets, evidence)
    limits = _transport_stack(objdump, elf, symbols, frame_sets, data_plane_source, rust,
                              fixed_reserve + irq_admission, paths, platform)
    _pressure_stack(objdump, elf, symbols, frame_sets, read_data_plane_source("pump"),
                    rust, fixed_reserve + irq_admission, paths, platform)
    for task, allocation in (("coffee_brew_task", _configured_brew_task_stack_bytes()),
                             ("coffee_telemetry_task", task_bytes)):
        if allocation != check_rust_stack.TASK_STACK[task]:
            raise RuntimeError(f"{task} allocation differs from its stack contract")
        start = _select_symbol(symbols, task, lambda n: n == task)[0]
        platform.charge(task, start, 0, allocation - fixed_reserve - irq_admission, paths)
    evidence["platform"] = platform.evidence()
    evidence["required_external_subtree_limits_bytes"] = limits
    if evidence_path is not None:
        evidence_path.write_text(json.dumps(evidence, sort_keys=True))
    print("PASS: telemetry and brew tasks and selected display paths fit with both reserves")
    return 0


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("elf", type=Path, help="linked Xtensa firmware ELF")
    parser.add_argument("--toolchain-dir", type=Path, required=True,
                        help="directory containing xtensa-esp32s3-elf-nm/objdump/readelf")
    parser.add_argument("--stale-shot", action="store_true",
                        help="include the stale-shot pressure flush (always checked)")
    parser.add_argument("--rust-evidence", type=Path,
                        help="record linked Rust graph and external budget assumptions")
    parser.add_argument("--fixed-reserve-bytes", type=int,
                        default=FIXED_PORT_RESERVE_BYTES,
                        help="conservative port reserve (default: 352 B for pinned ESP32-S3 port)")
    parser.add_argument("--irq-admission-bytes", type=int,
                        default=MINIMUM_IRQ_ADMISSION_BYTES,
                        help="minimum IRQ/context-spill allowance (default: 208 B)")
    args = parser.parse_args(argv)
    if args.fixed_reserve_bytes < FIXED_PORT_RESERVE_BYTES:
        parser.error("fixed reserve must be at least %d B" % FIXED_PORT_RESERVE_BYTES)
    if args.irq_admission_bytes < MINIMUM_IRQ_ADMISSION_BYTES:
        parser.error("IRQ admission must be at least %d B" % MINIMUM_IRQ_ADMISSION_BYTES)
    try:
        return _check_elf(args.elf, args.toolchain_dir, args.fixed_reserve_bytes,
                          args.irq_admission_bytes, args.rust_evidence)
    except (OSError, RuntimeError, ValueError) as exc:
        print("ERROR: %s" % exc, file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
