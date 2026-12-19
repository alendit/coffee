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



def check_path(paths, label, depth, available):
    if depth > available:
        raise RuntimeError(f"{label} needs {depth} B, only {available} B available")
    paths[label] = {"depth_bytes": depth, "available_bytes": available}
    print(f"{label}: {depth} B of {available} B")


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
    storage = (budget(source, r"constexpr uint32_t kStorageTaskStackBytes = (\d+);")
               - check_platform_stack.io.RESERVE)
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

    # Verify the actual CALL8 entry, byte count and priority. The FreeRTOS
    # owner tasks are created either at startup or by the UART supervisor.
    create = symbol("xTaskCreatePinnedToCore")[0]
    io = check_platform_stack.io
    main = _created_tasks(assembly("esp_startup_start_app"), create)
    if main != {symbol("main_task")[0]: (io.MAIN_BYTES, 0, 1)}:
        raise ValueError(f"unverified app_main task allocation {main}")
    for entry in io.STARTUP:
        path("main_task", "app_main", entry)
    platform.main_prefix = {name: frame(name) for name in ("main_task", "app_main")}
    # Each launch operation must create its own worker. Swapping the
    # entries of two tasks could preserve the previous aggregate inventory.
    application = {}
    for driver, expected_task in check_platform_stack.LAUNCHERS.items():
        created = _created_tasks(assembly(driver), create)
        if set(created) != {symbol(expected_task)[0]}:
            raise ValueError(f"unverified {driver} task, expected {expected_task}: {created}")
        application.update(created)
    brew = _created_tasks(assembly("coffee_brew_launch_io"), create)
    create_caps = symbol("xTaskCreatePinnedToCoreWithCaps")[0]
    workers = _created_tasks(assembly("idf_create_worker"), create_caps)
    owner = _created_tasks(assembly("coffee_uart_spawn"), create_caps)
    manager_table = _created_tasks(assembly("coffee_ble_start"), create_caps)
    receiver = _created_tasks(assembly("coffee_net_spawn"), create_caps)
    watch = _created_tasks(assembly("coffee_watch_spawn"), create)
    special = {check_platform_stack.io.WATCH: watch, check_platform_stack.io.RECEIVER: receiver, "coffee_scale_task": manager_table, "coffee_brew_task": brew, "coffee_uart_worker_task": workers,
               "coffee_uart_supervisor_task": owner}
    linked_tasks = {}
    for task, (size, priority) in check_platform_stack.APPLICATION_TASKS.items():
        address = symbol(task)[0]
        table = special.get(task, application)
        actual = table.get(address)
        if not actual or (actual[0], actual[2]) != (size, priority):
            raise ValueError(f"unverified {task} creation: {actual}")
        linked_tasks[task] = {"address": hex(address), "bytes": size, "priority": priority}
    if len(application) + sum(map(len, special.values())) != len(linked_tasks):
        raise ValueError("unexpected worker task creation")
    platform.tasks = linked_tasks

    for entry in sorted(check_platform_stack.IO_CLIENTS):
        platform.charge(entry, symbol(entry)[0], 0, check_platform_stack.PRODUCER_CAP, paths)
    for entry in sorted(check_platform_stack.CLIENTS):
        platform.charge(entry, symbol(entry)[0], 0, check_rust_stack.MAX_INTERNAL_BYTES, paths)

    # Establish the live, fixed frames at submission, including the
    # non-inlined helper. Calls into the VM before and after submission
    # are separate paths. No Python stack headroom is inferred here.
    frames = {}
    raises = {address for address, _, name in symbols if name in (
        "mp_raise_ValueError", "mp_raise_TypeError", "mp_raise_msg")}
    uart_bindings = check_platform_stack.UART_BINDINGS
    targets = check_platform_stack.SHOT_BINDINGS | {
        name: target for name, (_, target) in uart_bindings.items()}
    for name, target in targets.items():
        pc, size, _ = symbol(name)
        frames[name] = frame(name)
        block = platform._blocks(elf, pc + size)
        info = check_platform_stack.Frame(name, raises, {})
        children = check_rust_stack.calls(block(pc), pc, size, frames[name], name,
                                          disassemble_at=block, platform=info)
        if info.dynamic_bytes or symbol(target)[0] not in children:
            raise ValueError(f"{name} has no fixed-frame call to {target}")
    platform.uart_binding_frames = {name: frames.pop(name) for name in uart_bindings}
    for name, (label, target) in uart_bindings.items():
        depth = platform.uart_binding_frames[name] + paths["Platform " + target]["depth_bytes"]
        check_path(paths, label, depth, check_platform_stack.PRODUCER_CAP)
    platform.shot_binding_frames = frames
    check_path(paths, "Workspace shot submission", check_platform_stack.shot_submission_depth(frames, paths),
          check_platform_stack.PRODUCER_CAP)

    # Cold boot enters before the VM starts, on the newly created mp_task.
    # This path does not include unrelated LittleFS reads or hashing.
    boot_budget = _boot_stack_bytes(assembly("app_main"), symbol("app_main"),
        frame("app_main"), symbol("mp_task"), symbol("xTaskCreatePinnedToCore")) - reserve
    boot = ("mp_task", "coffee_machine_boot")
    check_path(paths, "Cold boot hardware profile", path(*boot, "coffee_machine_profile_load",
          "coffee_machine_profile_decode"), boot_budget)
    # From the profile result onward the boot sequence has one Rust
    # caller. Walk all its branches, including PSRAM, locks and the
    # creation failure path. The spawned task has its own stack.
    entry = "coffee_uart_boot"
    path(*boot, entry)
    platform.capture_boot_frames = {caller: frame(caller) for caller in boot}
    prefix = sum(platform.capture_boot_frames.values())
    platform.charge(entry, symbol(entry)[0], prefix, boot_budget, paths)
    prefix += frame(entry)
    for operation in check_platform_stack.BOOT_IO:
        platform.charge(operation, symbol(operation)[0], prefix, boot_budget, paths)
    check_path(paths, "Cold boot capture restore", prefix
          + platform.bound(symbol("coffee_history_restore")[0]), boot_budget)

    task = "coffee_uart_worker_task"
    platform.charge(task, symbol(task)[0], 0, worker, paths)
    task = "coffee_uart_supervisor_task"
    platform.charge(task, symbol(task)[0], 0, supervisor, paths)

    table = symbol(io.DRIVER)
    _verify_callbacks(objdump, elf, table, io.LAYOUT)
    if application[symbol(io.TASK)[0]][1] != table[0]:
        raise ValueError("unexpected storage task argument")

    def storage_prefix(*names):
        # The task no longer yields to a driver callback. Check each direct
        # edge in the decoded Rust graph, including scheduled CALLX8 loads.
        total = 0
        for caller, callee in zip(names, names[1:]):
            node = platform.rust[symbol(caller)[0]]
            destination = hex(symbol(callee)[0])
            if destination not in (*node["callees"], *node["platform_callees"]):
                raise ValueError(f"unverified storage call {caller} -> {callee}")
            total += node["frame_bytes"]
        return total

    check_path(paths, "Storage capture JSONL", storage_prefix(io.TASK, io.CYCLE, io.LOG_WRITER + "capture",
          io.CAPTURE_JSON) + platform.rust[symbol(io.CAPTURE_JSON)[0]]["peak_bytes"], storage)
    check_path(paths, "Storage thermal calibration", storage_prefix(io.TASK, io.CYCLE,
          io.WORKSPACE + "drain", "coffee_db_fit_next") + rust["coffee_db_fit_next"], storage)

    # Match the complete driver to the argument of the Rust task.
    # The joint walk below follows startup, recurring and all GATT calls.
    driver = symbol("scale_driver")
    callbacks = check_platform_stack.ble.GATT
    _verify_callbacks(objdump, elf, driver, [
        0,
        *(symbol(fn)[0] for fn in callbacks),
        0x103,  # ESP_ERR_INVALID_STATE returned on a rejected subscription
    ])
    if manager_table[symbol("coffee_scale_task")[0]][1] != driver[0]:
        raise ValueError("unexpected scale task argument")
    diagnostics = check_rust_stack.DIAGNOSTICS.intersection(rust)
    if diagnostics and diagnostics != check_rust_stack.DIAGNOSTICS:
        raise RuntimeError("incomplete Bluetooth diagnostic entry set")
    check_path(paths, "Storage queue and retry schedule", rust["coffee_storage_task"], storage)
    touch = "coffee_touch_task"
    touch_service = "coffee_touch_service"
    table = _select_symbol(symbols, "touch driver", lambda n: n.endswith("::touch_driver"))
    _verify_callbacks(objdump, elf, table, [symbol(touch_service)[0]])
    if application[symbol(touch)[0]][1] != table[0]:
        raise ValueError("unexpected touch task argument")
    panel = "coffee_panel_service"
    display = "coffee_display_task"
    table = _select_symbol(symbols, "panel driver", lambda n: n.endswith("::panel_driver"))
    _verify_callbacks(objdump, elf, table, [symbol(panel)[0]])
    if application[symbol(display)[0]][1] != table[0]:
        raise ValueError("unexpected display task argument")
    port = _select_symbol(symbols, "pump driver", lambda n: n.endswith("::s_port_driver"))
    if application[symbol("coffee_pump_task")[0]][1] != port[0]:
        raise ValueError("unexpected pump task argument")
    _verify_callbacks(objdump, elf, port, [
        symbol(fn)[0] if isinstance(fn, str) else fn
        for fn in check_platform_stack.PUMP_TABLE
    ])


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
    _transport_stack(objdump, elf, symbols, frame_sets, data_plane_source, rust,
                              fixed_reserve + irq_admission, paths, platform)
    for task, allocation in (("coffee_brew_task", _configured_brew_task_stack_bytes()),
                             ("coffee_scale_task", platform.tasks["coffee_scale_task"]["bytes"]),
                             ("coffee_display_task", platform.tasks["coffee_display_task"]["bytes"]),
                             ("coffee_touch_task", platform.tasks["coffee_touch_task"]["bytes"]),
                             ("coffee_pump_task", platform.tasks["coffee_pump_task"]["bytes"]),
                             ("coffee_telemetry_task", task_bytes)):
        if allocation != check_rust_stack.TASK_STACK[task]:
            raise RuntimeError(f"{task} allocation differs from its stack contract")
        start = _select_symbol(symbols, task, lambda n: n == task)[0]
        platform.charge(task, start, 0, allocation - fixed_reserve - irq_admission, paths)
    mixer = check_platform_stack.panel.MIXER
    platform.charge(mixer, platform.by_name[mixer][0], 0,
                    check_platform_stack.panel.MIXER_STACK - fixed_reserve - irq_admission, paths)
    platform.expand(platform.by_name[op][0] for op in sorted(check_platform_stack.io.ROOTS))
    for operation in sorted(check_platform_stack.io.ROOTS):
        platform.charge(operation, platform.by_name[operation][0], 0,
                        check_platform_stack.io.FILE_CAP, paths)
    # Add conditional entries only after the closed walks have succeeded.
    io = check_platform_stack.io
    boundaries = io.boundaries(platform, check_rust_stack)
    available = platform.tasks[io.TASK]["bytes"] - fixed_reserve - irq_admission - io.RESERVE
    platform.charge(io.TASK, platform.by_name[io.TASK][0], 0, available, paths)
    # The producer runs on a separate PSRAM stack. Never charge its socket
    # callbacks to the storage caller or treat them as resolved leaf frames.
    sockets = io.boundaries(platform, check_rust_stack, io.SOCKETS)
    receiver_bytes = platform.tasks[io.RECEIVER]["bytes"] - fixed_reserve - irq_admission
    platform.charge(io.RECEIVER, platform.by_name[io.RECEIVER][0], 0, receiver_bytes, paths)
    watch_bytes = platform.tasks[io.WATCH]["bytes"] - fixed_reserve - irq_admission
    platform.charge(io.WATCH, platform.by_name[io.WATCH][0], 0, watch_bytes, paths)
    main_bytes = io.MAIN_BYTES - fixed_reserve - irq_admission
    prefix = sum(platform.main_prefix.values())
    for entry in io.STARTUP:
        platform.charge(entry, platform.by_name[entry][0], prefix, main_bytes, paths)
    data = evidence["platform"] = platform.evidence()
    data["main_prefix"] = platform.main_prefix
    data["capture_boot_frames"] = platform.capture_boot_frames
    data["shot_binding_frames"] = platform.shot_binding_frames
    data["uart_binding_frames"] = platform.uart_binding_frames
    data["receiver_boundaries"] = sockets
    receiver_limits = io.requirements(data, receiver_bytes, io.RECEIVER)
    evidence["required_receiver_subtree_limits_bytes"] = receiver_limits
    data["socket_walk"] = io.socket_walk(platform, check_rust_stack)
    data["socket_walk"]["netconn"] = check_platform_stack.ble.radio.verify_netconn_callbacks(platform)
    data["socket_costs"] = check_platform_stack.socket_costs(data, receiver_limits)
    for name, result in sorted(data["socket_costs"].items()):
        print(f"Conditional {name} with one nested drain: {result}")
    for name, limit in sorted(receiver_limits.items()):
        print(f"Receiver requires {name} and all descendants to fit in {limit} B")
    data["storage_boundaries"] = boundaries
    for entry, label in io.STARTUP.items():
        startup = io.requirements(data, main_bytes - prefix, entry)
        evidence[f"required_{label}_subtree_limits_bytes"] = startup
        for name, limit in sorted(startup.items()):
            print(f"{entry} requires {name} and all descendants to fit in {limit} B")
    watch_limits = io.requirements(data, watch_bytes, io.WATCH)
    evidence["required_watch_subtree_limits_bytes"] = watch_limits
    for name, limit in sorted(watch_limits.items()):
        print(f"Watchdog requires {name} and all descendants to fit in {limit} B")
    limits = io.requirements(data, available)
    evidence["required_external_subtree_limits_bytes"] = limits
    for name, limit in sorted(limits.items()):
        print(f"Storage requires {name} and all descendants to fit in {limit} B")
    # Require the known restart branches to fit even for the caller
    # with the least headroom. The Wi-Fi hook still reaches vprintf.
    restart_frame, = [v["frame_bytes"] for v in boundaries.values() if v["name"] == "esp_restart"]
    for entry in sorted(check_platform_stack.SHUTDOWN):
        platform.charge(entry, platform.by_name[entry][0], restart_frame,
                        check_platform_stack.restart_limit(evidence), paths)
    data.update(platform.evidence())
    data["wifi_stop"] = platform.wifi_stop()
    depth, live = check_platform_stack.wifi_costs(data)
    limit = check_platform_stack.restart_limit(evidence)
    check_path(paths, "Restart Wi-Fi stop", depth, limit)
    data["hardware_reset"] = platform.reset_graph()
    check_path(paths, "Restart hardware reset", check_platform_stack.reset_cost(data), limit)
    evidence["required_shutdown_subtree_limits_bytes"] = {"vprintf": limit - live}
    print(f"Wi-Fi shutdown requires vprintf and all descendants to fit in {limit - live} B")
    if evidence_path is not None:
        evidence_path.write_text(json.dumps(evidence, sort_keys=True))
    print("PASS: checked paths fit. Startup, storage, receiver and watchdog library limits remain conditional.")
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
