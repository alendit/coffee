#!/usr/bin/env python3
"""Check the compiled ESP32-S3 telemetry shot-start and live-flow stack paths.

This is a focused ELF witness for the telemetry task's qualified shot start,
including the indirect start_shot -> make_start_ callback and the path with a
fresh connected scale. It is not a whole-firmware stack analyzer. Run it against
the exact linked firmware ELF and matching Xtensa toolchain after the source and
build stamp are committed.
"""
import argparse
import json
import re
import sys
from pathlib import Path

if __package__:
    from . import check_rust_stack
    from .check_storage_startup_stack import (
        _compiled_frame,
        _direct_edges,
        _indirect_call_targets,
        _local_branch_targets,
        _parse_direct_edges,
        _parse_frames,
        _parse_symbols,
        _reachable_direct_edges,
        _compiled_call_edges,
        _run,
    )
    from .data_plane_source import read_data_plane_source
    from .native_source import read_native_source, read_native_units
else:
    import check_rust_stack
    from check_storage_startup_stack import (
        _compiled_frame,
        _direct_edges,
        _indirect_call_targets,
        _local_branch_targets,
        _parse_direct_edges,
        _parse_frames,
        _parse_symbols,
        _reachable_direct_edges,
        _compiled_call_edges,
        _run,
    )
    from data_plane_source import read_data_plane_source
    from native_source import read_native_source, read_native_units


ROOT = Path(__file__).resolve().parents[1]
SHOT_RECORDER = ROOT / "firmware/native_transport/shot_recorder.cpp"
PUMP_STRENGTH_STATE = ROOT / "firmware/native_transport/pump_strength_state.hpp"
BREW_RUNTIME = ROOT / "firmware/native_transport/brew_runtime.c"

# Conservative bounds for the pinned ESP32-S3 port: the 316 B coprocessor
# save area rounds to 320 B at 16 B alignment, with up to 16 B top alignment
# loss. Keep at least 208 B for ordinary IRQ admission and context spill.
COPROCESSOR_SAVE_AREA_BYTES = 316
STACK_ALIGNMENT_BYTES = 16
IRQ_STACK_BYTES = 192
IRQ_CONTEXT_SPILL_BYTES = 16
FIXED_PORT_RESERVE_BYTES = (
    ((COPROCESSOR_SAVE_AREA_BYTES + STACK_ALIGNMENT_BYTES - 1) //
     STACK_ALIGNMENT_BYTES) * STACK_ALIGNMENT_BYTES + STACK_ALIGNMENT_BYTES
)
MINIMUM_IRQ_ADMISSION_BYTES = IRQ_STACK_BYTES + IRQ_CONTEXT_SPILL_BYTES

# Main-phase snapshots belong to TelemetryState in PSRAM. Flow, pressure,
# preinfusion and learning decisions now run in the brew owner and are bounded
# by check_firmware_stacks.py. Keep the remaining publisher/thermal frames
# separate from their nested queue and recorder paths.
MAIN_PHASE_FRAME_BUDGETS = {
    "live_status": 1536,
    "telemetry_snapshot": 512, "thermal_emit": 128, "thermal_closes": 128,
}
MAIN_PHASE_PATHS = {
    "thermal_sample": ("telemetry_publish", "telemetry_snapshot",
        "thermal_observation", "thermal_emit", "recorder_emit_event",
        "queue_send", "critical_entry", "critical_compare"),
    "thermal_close": ("telemetry_publish", "telemetry_snapshot",
        "thermal_observation", "thermal_closes", "recorder_emit_event",
        "queue_send", "critical_entry", "critical_compare"),
    "machine_snapshot": ("telemetry_publish", "telemetry_snapshot",
        "machine_snapshot", "critical_entry", "critical_compare"),
}


def _main_phase_depths(frames):
    return {name: frames["telemetry_task"] + sum(frames[key] for key in path)
            for name, path in MAIN_PHASE_PATHS.items()}


def _main_phase_frame_failures(frames):
    return ["main-phase %s frame is %d B; budget is %d B" %
            (name, frames[name], budget)
            for name, budget in MAIN_PHASE_FRAME_BUDGETS.items()
            if frames[name] > budget]


def _transport_stack(objdump, elf, symbols, frame_sets, source, rust, reserve, paths):
    """Bound the UART paths through synchronous forwarding and diagnostic capture."""
    uart = read_native_source("coffee_uart.c")

    def budget(text, pattern):
        values = re.findall(pattern, text)
        if len(values) != 1:
            raise RuntimeError(f"unknown task reservation for {pattern}")
        return int(values[0]) - reserve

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

    # Cold boot enters before the VM starts, on the newly created mp_task.
    # This path does not include unrelated LittleFS reads or hashing.
    boot_budget = _boot_stack_bytes(assembly("app_main"), symbol("app_main"),
        frame("app_main"), symbol("mp_task"), symbol("xTaskCreatePinnedToCore")) - reserve
    boot = ("mp_task", "coffee_machine_boot")
    check("Cold boot hardware profile", path(*boot, "coffee_machine_profile_load",
          "coffee_machine_profile_decode"), boot_budget)
    claim = path(*boot, "coffee_reservation_preclaim")
    release = path(*boot, "coffee_reservation_release")
    for callback in ("idf_claim_reservation", "idf_release_reservation"):
        if f"({symbol(callback)[0]:x} <{callback}>)" not in assembly("coffee_machine_boot"):
            raise RuntimeError(f"unverified cold boot callback {callback}")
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
    # Use the deepest Rust path for every callback, including those which
    # actually run one frame higher. The rest of each C subtree must fit.
    for callback in ("lock_target_port", "unlock_target_port", "write_fifo_some",
                     "abort_tx_on_fault", "pause_one_tick", "finish_target_write"):
        address = symbol(callback)[0]
        if not all(f"({address:x} <{callback}>)" in assembly(fn) for fn in (control, target)):
            raise RuntimeError(f"missing UART callback {callback}")
        check("UART through " + callback, tx + frame(callback), worker)
    check("UART TX reauthorization", tx + max(
        path("lock_target_port", authorize),
        path("lock_target_port", "steam_water_prepare_event", steam)), worker)
    capture = max(path("finish_target_write", record, "publish_capture", "coffee_capture_ring_push")
                  for record in ("record_capture", "record_control_capture"))
    check("UART forwarding through capture push", tx + capture, worker)
    check("UART control frame capture", tx + path(
        "finish_target_write", "record_control_capture", "coffee_capture_from_control"), worker)
    print(f"Required external bound for each complete TX callback: <= {worker - tx} B")

    lifecycle = max(path("native_supervisor", "coffee_lifecycle_start_with_snapshot"),
                    path("native_supervisor", "supervisor_cleanup", "coffee_lifecycle_stop"))
    check("UART lifecycle before callbacks", lifecycle, supervisor)
    print(f"Required external bound for each supervisor callback: <= {supervisor - lifecycle} B")
    check("Storage capture JSONL", path("storage_task", "storage_task_loop",
          "storage_task_capture_batch", "encode_record", "coffee_capture_record_jsonl"), storage)
    fit = ("storage_task", "storage_task_loop", "storage_task_shot_batch", "temperature_fit_after_close")
    check("Storage thermal calibration", max(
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
    check("Storage queue and retry schedule", path("storage_task", "storage_task_loop",
          "coffee_storage_next"), storage)
    check("Display power and presentation", max(
        path("display_task", "coffee_display_plan"),
        path("display_task", "coffee_display_applied")),
        _configured_task_stack_bytes(source, "display_task") - reserve)
    telemetry = rust["coffee_telemetry_task"]
    check("Telemetry heater observation", telemetry +
          path("telemetry_task", "capture_output", "coffee_record_heat"),
          _configured_task_stack_bytes(source) - reserve)
    live = ("telemetry_task", "publish_shot_live_status")
    check("Telemetry timer phase and queue", telemetry + max(
        path(*live, "coffee_bookoo_timer_phase_observe"),
        path(*live, "coffee_ble_brew_timer_event", "coffee_timer_admit")),
        _configured_task_stack_bytes(source) - reserve)
    check("Telemetry input checks", telemetry + max(
        path("telemetry_task", "coffee_brew_" + name) for name in
        ("gesture_observe", "startup_prime_safe", "steam_pump_exit_suppressed")),
        _configured_task_stack_bytes(source) - reserve)
    return {"cold_boot_reservation_callback": boot_budget - max(claim, release),
            "each_transmit_callback": worker - tx, "each_supervisor_callback": supervisor - lifecycle,
            "each_gatt_callback": manager - gatt}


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


def _verify_callbacks(objdump, elf, table, expected):
    # Check the ordered little-endian words of the linked adapter, including
    # every callback assumed by a selected path. None skips unselected slots.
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
    if (size != 4 * len(expected) or len(words) != len(expected) or
            any(a is not None and a != b for a, b in zip(expected, words))):
        raise RuntimeError(f"unexpected {table[2]} dispatch table {words} vs {expected}")


def _pressure_stack(objdump, elf, symbols, frame_sets, source, rust, reserve, paths):
    """Report the exact precondition at each of the two I2C driver boundaries."""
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
    limits = {}
    for operation, driver in (("start", "i2c_master_transmit"), ("read", "i2c_master_receive")):
        callback = symbol(f"pump_pressure_{operation}_conversion")
        if f"({callback[0]:x} <{callback[2]}>)" not in caller:
            raise RuntimeError(f"pressure callback address missing for {operation}")
        callee = symbol(driver)
        require(callback, callee)
        # The state machine calls I/O directly. Its internal helpers do not
        # stay on the stack while the synchronous callback runs.
        remaining = budget - base - frame(sample) - frame(acquire) - frame(callback)
        if remaining < frame(callee):
            raise RuntimeError(f"insufficient stack to enter {driver}")
        print(f"Required external bound for {driver} and all descendants: <= {remaining} B")
        limits[driver] = remaining
    return limits


def _brew_owner_stack(objdump, elf, symbols, frame_sets, rust, fixed_reserve,
                      irq_admission):
    """Bound the moved flow/phase paths on the existing brew task stack."""
    def select(label, predicate):
        return _select_symbol(symbols, label, predicate)

    def select_inline(label, predicate):
        matches = [symbol for symbol in symbols if predicate(symbol[2])]
        if len(matches) > 1:
            raise RuntimeError("expected at most one %s symbol, found %d" %
                               (label, len(matches)))
        return matches[0] if matches else None

    pump_decision = select("compiled brew pump calculation",
        lambda name: name.startswith("coffee_brew_pump_decision_calculate("))
    selected = {
        "task_main": select("brew task", lambda name: name == "coffee_brew_task"),
        "transaction": select("brew transaction", lambda name: name == "coffee_brew_decide"),
        "calculate": select("pump calculation adapter", lambda n: n.startswith("brew_calculate(")),
        "observe": select("observation adapter", lambda n: n.startswith("brew_observe_locked(")),
        "cycle": select("brew cycle", lambda name: name == "cycle"),
        "pump_wrapper": select("brew pump decision wrapper",
            lambda name: name == "coffee_data_plane_brew_pump_decision_step"),
        "pump_decision": pump_decision,
        "flow_observer": select_inline("shared flow observer",
            lambda name: name.startswith("brew_observe_flow(")),
        "flow_handoff": select_inline("flow handoff",
            lambda name: name.startswith("brew_flow_handoff(")),
        "promote": select_inline("flow promotion",
            lambda name: name.startswith("coffee_pump_strength_flow_learning_promote(")),
        "pressure_shadow": select_inline("pressure forecast diagnostics",
            lambda name: name.startswith("brew_pressure_shadow(")),
        "observation_match": select_inline("brew observation check",
            lambda name: name.startswith("BrewObservationOwner::matches_current_locked(")),
        "flow_observe": select_inline("compiled flow observation",
            lambda name: name.startswith(("coffee_pump_strength_flow_observe(",
                                          "_ZL33coffee_pump_strength_flow_observe"))),
        "fmaxf": select("fmaxf", lambda name: name == "fmaxf"),
        "fminf": select("fminf", lambda name: name == "fminf"),
        "floorf": select("floorf", lambda name: name == "floorf"),
        "lroundf": select("lroundf", lambda name: name == "lroundf"),
        "phase_update": select("brew preinfusion update",
            lambda name: name == "coffee_uart_preinfusion_update"),
        "control_phase": select("control preinfusion update",
            lambda name: name == "coffee_control_preinfusion_update"),
        "pump_notify": select("pump worker notification",
            lambda name: name.endswith("pump_strength_notify_worker()")),
        "task_notify": select("FreeRTOS task notification",
            lambda name: name == "xTaskGenericNotify"),
        "queue_send": select("FreeRTOS queue send",
            lambda name: name == "xQueueGenericSend"),
        "queue_take": select("FreeRTOS queue take",
            lambda name: name == "xQueueSemaphoreTake"),
        "critical_entry": select("FreeRTOS critical entry",
            lambda name: name == "xPortEnterCriticalTimeout"),
        "critical_exit": select("FreeRTOS critical exit",
            lambda name: name == "vPortExitCritical"),
        "critical_compare": select("critical compare-and-set",
            lambda name: name == "esp_cpu_compare_and_set"),
    }
    model = {
        "flow_predict": "predict",
        "flow_at": "flow_at", "flow_max": "max_flow", "flow_valid": "valid",
        "estimated_opv": "estimated_opv_mbar",
        "zero_flow_drive": "zero_flow_drive",
    }
    for key, suffix in model.items():
        name = "coffee_pump_flow_model_" + suffix
        selected[key] = select(name, lambda candidate, name=name: candidate == name)
    learner = ("settings_valid", "learning_state_valid", "learning_state_default",
               "learner_reset", "learner_record_prediction", "learner_promote",
               "error_observe", "learner_update")
    controller = ("controller_observe", "controller_begin_shot", "controller_init",
                  "controller_suspend_manual",
                  "controller_learning_flow_observe", "controller_learning_prediction_allowed",
                  "handoff_observe", "reset_qualification", "observe_scale")
    for key in learner + controller:
        name = "coffee_pump_flow_" + key
        selected[key] = select(name, lambda candidate, name=name: candidate == name)
    preinfusion = ("preinfusion_init", "preinfusion_begin", "preinfusion_fail",
                   "preinfusion_observe")
    thermal = ("thermal_update", "thermal_coast", "thermal_project", "thermal_feedforward")
    brew_inputs = ("brew_input_safety", "brew_input_safety_name", "brew_path_active",
                   "brew_rx_fresh", "brew_steam_input_safe", "brew_telemetry_gap_changed",
                   "brew_timer_is_idle")
    profile = ("profile_step", "profile_value", "profile_drive", "profile_forecast",
               "profile_shadow_drive", "profile_bloom_drive")
    for key in thermal + brew_inputs + preinfusion + profile + ("steam_pid_step_filtered", "steam_pid_config_valid"):
        name = "coffee_" + key
        selected[key] = select(name, lambda candidate, name=name: candidate == name)
    selected["preheat"] = select_inline("preheat PID wrapper",
        lambda n: n == "preheat_pid_step" or n.startswith("preheat_pid_step$constprop$"))
    for name in ("powf", "expf", "logf", "hypotf"):
        selected[name] = select(name, lambda candidate, expected=name:
                                candidate == expected)
        implementation = "__ieee754_" + name
        selected[implementation] = select(implementation,
            lambda candidate, expected=implementation: candidate == expected)
    for name in ("control_sync_owned_mask_locked",):
        matches = [symbol for symbol in symbols if symbol[2] == name]
        if len(matches) == 1:
            selected[name] = matches[0]

    stop_functions = {
        "cleaning": "coffee_uart_brew_cleaning_handoff",
        "control_cleaning": "coffee_control_service_cleaning_handoff",
        "pid_step": "coffee_brew_pid_step", "pid_reset": "coffee_brew_pid_reset",
        "service_command": "service_command", "reset_demand": "reset_brew_demand",
        "stop_step": "output_stop_step", "weight_stop": "weight_stop",
        "stop_calculate": "coffee_brew_output_stop_calculate",
        "stop_input": "coffee_data_plane_stop_input_snapshot",
        "stop_scale": "coffee_ble_output_stop_snapshot",
        "stop_admit": "coffee_data_plane_pump_strength_auto_stop_admit",
        "stop_request": "request_shot_stop",
        "stop_path_off": "program_brew_path_off",
        "stop_program": "coffee_uart_brew_output_program",
        "stop_release": "release_output",
        "stop_lifecycle": "coffee_data_plane_brew_lifecycle",
        "stop_path_release": "coffee_uart_brew_output_release",
        "stop_heater_release": "coffee_uart_brew_release",
        "control_program": "coffee_control_service_program",
        "control_release": "coffee_control_service_release",
    }
    for key, name in stop_functions.items():
        predicate = lambda candidate, expected=name: (
            candidate == expected or candidate.startswith(expected + "."))
        selected[key] = (select_inline if key in ("stop_step", "weight_stop", "stop_request", "stop_path_off")
                         else select)(name, predicate)

    # Resolve fixed calls on the same instruction stream as direct calls.
    # A branch over padding can otherwise conceal an adjacent L32R/CALLX8.
    listings = {}

    def require(caller, callee):
        if selected.get(callee) is None:
            return
        if caller not in listings:
            listings[caller] = _disassemble_blocks(objdump, elf, selected[caller])
        listing = listings[caller]
        _require_direct_or_adjacent_literal_call(
            _parse_direct_edges(listing), listing, selected[caller], selected[callee])

    driver = select("brew task driver", lambda n: n == "s_brew_driver")
    _verify_callbacks(objdump, elf, driver, [
        select(name, lambda n: n == name)[0] for name in (
            "brew_take", "brew_begin", "brew_ready", "service_command", "cycle",
            "brew_finish", "brew_wait")])
    ops = select("brew operations", lambda n: n == "coffee_data_plane_brew_pump_decision_step::ops")
    require("pump_wrapper", "transaction")
    if f"({ops[0]:x} <{ops[2]}>)" not in listings["pump_wrapper"]:
        raise RuntimeError("brew transaction does not reference its adapter table")
    _verify_callbacks(objdump, elf, ops, [
        select(name, lambda n: n.startswith(name + "("))[0] for name in (
            "brew_enter", "brew_leave", "brew_prepare_locked", "brew_calculate",
            "brew_observe_locked", "brew_publish_locked")])
    require("service_command", "stop_calculate")
    require("cycle", "cleaning")
    require("cleaning", "control_cleaning")
    require("cycle", "pid_step")
    require("cycle", "pid_reset")
    for key in thermal + brew_inputs:
        require("cycle", key)
    require("cycle", "steam_pid_step_filtered")
    require("cycle", "preheat")
    if selected["preheat"]:
        require("preheat", "steam_pid_step_filtered")
    require("service_command", "steam_pid_config_valid")
    require("cycle", "reset_demand")
    require("reset_demand", "pid_reset")
    require("cycle", "pump_wrapper")
    require("calculate", "pump_decision")
    require("observe", "observation_match")
    stop_caller = "stop_step" if selected["stop_step"] else "cycle"
    require("cycle", "stop_step")
    require(stop_caller, "stop_calculate")
    require(stop_caller, "stop_input")
    require(stop_caller, "stop_scale")
    require(stop_caller, "weight_stop")
    executor = "weight_stop" if selected["weight_stop"] else stop_caller
    require(executor, "stop_admit")
    require("cycle", "stop_request")
    request_caller = "stop_request" if selected["stop_request"] else "cycle"
    for caller in (executor, request_caller, "stop_release"):
        require(caller, "stop_path_off")
        require("stop_path_off" if selected["stop_path_off"] else caller, "stop_program")
    require(executor, "stop_release")
    require(request_caller, "stop_release")
    require("pump_wrapper", "phase_update")
    require("pump_wrapper", "pump_notify")
    require("pump_wrapper", "queue_send")
    require("phase_update", "control_phase")
    require("pump_notify", "task_notify")
    require("phase_update", "queue_send")
    require("phase_update", "queue_take")
    require("pump_notify", "critical_entry")
    require("pump_notify", "critical_exit")
    require("pump_decision", "learner_reset")
    require("pump_decision", "learner_promote")
    for key in preinfusion:
        require("pump_decision", key)
    require("pump_decision", "promote")
    require("promote" if selected["promote"] else "pump_decision", "learning_state_valid")
    for key in ("controller_begin_shot", "controller_init", "controller_suspend_manual",
                "controller_learning_flow_observe", "observe_scale", "reset_qualification"):
        require("pump_decision", key)
    require("pump_decision", "flow_handoff")
    require("flow_handoff" if selected["flow_handoff"] else "pump_decision", "handoff_observe")
    require("pump_decision", "flow_observer")
    require("pump_decision", "pressure_shadow")
    for key in profile:
        caller = ("pressure_shadow" if key == "profile_shadow_drive" and selected["pressure_shadow"]
                  else "pump_decision")
        require(caller, key)
    observer = "flow_observer" if selected["flow_observer"] else "pump_decision"
    for callee in ("controller_learning_prediction_allowed", "learner_record_prediction", "learner_update", "error_observe",
                   "flow_at", "flow_max", "flow_valid", "estimated_opv"):
        require(observer, callee)
    require("pump_decision", "flow_observe")
    require("pump_decision", "flow_predict")
    require("flow_observe" if selected["flow_observe"] else "pump_decision",
            "controller_observe")
    for name in ("powf", "expf", "logf", "hypotf"):
        require(name, "__ieee754_" + name)

    frames = {name: (0 if symbol is None else
                    _compiled_frame(frame_sets, symbol, name))
              for name, symbol in selected.items()}
    # Charge the entire linked Rust prefix, including the dispatch thunk.
    # After the transaction returns only the task prefix remains live.
    frames["task_main"] = rust["coffee_brew_task"]
    frames["transaction"] = rust["coffee_brew_decide"]
    task_bytes = _configured_brew_task_stack_bytes()
    budget = task_bytes - fixed_reserve - irq_admission
    if budget <= 0:
        raise RuntimeError("brew task reserves consume the configured stack")
    owner = sum(frames[name] for name in
                ("task_main", "cycle", "pump_wrapper", "transaction", "calculate", "pump_decision"))
    phase = sum(frames[name] for name in
                ("task_main", "cycle", "pump_wrapper", "phase_update"))
    notify = sum(frames[name] for name in
                 ("task_main", "cycle", "pump_wrapper", "pump_notify"))
    # Use the verified Rust graph through libm and the ROM veneers.
    # This includes out-of-line and inlined forms of the same model lookup.
    peaks = {key: rust["coffee_pump_flow_model_" + suffix] for key, suffix in model.items()}
    prediction = peaks["flow_predict"]
    model_peak = max(peaks.values())
    learning_peaks = {key: rust[selected[key][2]] for key in learner}
    # The guard is allowed to lower drive on every observation, even
    # while normal flow tracking is suspended.
    controller_peaks = {key: rust[selected[key][2]] for key in controller}
    pressure_guard = frames["flow_observe"] + max(
        controller_peaks["controller_observe"], frames["fminf"])
    profile_peaks = {key: rust[selected[key][2]] for key in profile}
    # The inversion and pressure limit are private Rust helpers. Charge the
    # entire controller and profile entries including their compiled callees
    # even when LLVM has inlined the lookup or folded a symbol.
    inversion = max(pressure_guard, profile_peaks["profile_drive"],
                    profile_peaks["profile_shadow_drive"])
    learning_owner = owner + frames["flow_observer"]
    # All history scans, delayed observations and QR operations (including
    # their libm descendants) are in the linked Rust graph.
    learning_reset = max(learning_peaks[key] for key in learner
                         if key not in ("error_observe", "learner_update"))
    phase_descendants = max(
        frames.get("control_sync_owned_mask_locked", 0),
        frames["queue_send"], frames["queue_take"])
    paths = {
        "flow_observation_check": frames["task_main"] + frames["cycle"] +
            frames["pump_wrapper"] + frames["transaction"] + frames["observe"] + frames["observation_match"],
        "flow_handoff_observation": owner + max(
            frames["flow_handoff"] + controller_peaks["handoff_observe"],
            frames["flow_observer"] + controller_peaks["controller_learning_prediction_allowed"],
            *(controller_peaks[key] for key in controller if key != "controller_observe")),
        "flow_learning_promotion": owner + frames["promote"] + learning_peaks["learning_state_valid"],
        "flow_history_reset": learning_owner + learning_reset,
        "preinfusion": owner + max(rust[selected[key][2]] for key in preinfusion),
        "profile_pressure_forecast": owner + profile_peaks["profile_forecast"],
        "profile_pressure_shadow": owner + frames["pressure_shadow"] +
            profile_peaks["profile_shadow_drive"],
        "flow_pressure_inversion": owner + max(
            frames["powf"] + frames["__ieee754_powf"], inversion),
        "flow_pressure_prediction": owner + max(
            frames["expf"] + frames["__ieee754_expf"], prediction, pressure_guard),
        "profile_actuation": owner + max(inversion, prediction,
            profile_peaks["profile_bloom_drive"], frames["lroundf"]),
        "profile_transition": owner + max(profile_peaks["profile_step"],
                                           profile_peaks["profile_value"]),
        "profile_trace": frames["task_main"] + frames["cycle"] +
            frames["pump_wrapper"] + frames["queue_send"] +
            frames["critical_entry"] + frames["critical_compare"],
        "flow_learning_log": learning_owner + max(learning_peaks["error_observe"],
            model_peak, frames["fmaxf"]),
        "flow_learning_qr": learning_owner + max(learning_peaks["learner_update"],
            frames["fmaxf"]),
        "flow_phase_handoff": phase + max(rust["coffee_control_preinfusion_update"],
                                          phase_descendants),
        "flow_handoff_queue": notify + max(
            frames["task_notify"], frames["critical_exit"],
            frames["critical_entry"] + frames["critical_compare"]),
    }
    # Keep the new decision/read/executor joins on the existing brew budget.
    # Conservatively sum the small out-of-line helpers shared by programming,
    # owner release and lifecycle publication; inline bodies are already charged
    # to their callers. This is selected-path evidence, like the flow paths.
    stop_helper_names = (
        "coffee_scale_live_snapshot", "brew_output_program_locked",
        "brew_pending_begin", "brew_pending_clear", "brew_owner_mask_locked",
        "control_claim_pending_begin", "control_claim_pending_end",
        "control_commands_settled", "control_session_matches_locked",
        "control_sync_owned_mask_locked", "service_expire_owners",
        "service_clear_owner", "retry_recorder_terminal")
    stop_helpers = 0
    for name in stop_helper_names:
        matches = [symbol for symbol in symbols if symbol[2] == name or
                   symbol[2].startswith(name + ".")]
        if name in rust:
            stop_helpers += rust[name]
            continue
        stop_helpers += max((_compiled_frame(frame_sets, symbol, name)
                            for symbol in matches), default=0)
    stop_owner = frames["task_main"] + frames["cycle"] + frames["stop_step"]
    stop_executor = stop_owner + frames["weight_stop"]
    requested_stop = frames["task_main"] + frames["cycle"] + frames["stop_request"]
    stop_command = max(stop_executor, requested_stop)
    sync = max(frames["queue_send"], frames["queue_take"],
               frames["critical_entry"] + frames["critical_compare"],
               frames["critical_exit"])
    paths.update({
        "cleaning_handoff": frames["task_main"] + frames["cycle"] + frames["cleaning"] +
            rust["coffee_control_service_cleaning_handoff"],
        "pid_step": frames["task_main"] + frames["cycle"] + rust["coffee_brew_pid_step"],
        "pid_reset": frames["task_main"] + frames["cycle"] + frames["reset_demand"] +
            rust["coffee_brew_pid_reset"],
        "output_stop_prediction": stop_owner + rust["coffee_brew_output_stop_calculate"],
        "output_stop_command": frames["task_main"] + frames["service_command"] +
            rust["coffee_brew_output_stop_calculate"],
        "output_stop_inputs": stop_owner + stop_helpers + sync + max(
            frames["stop_input"], frames["stop_scale"]),
        "output_stop_admission": stop_executor + sync + frames["stop_admit"],
        "output_stop_program": stop_command + stop_helpers + sync + frames["stop_path_off"] +
            frames["stop_program"] + rust["coffee_control_service_program"],
        "output_stop_release": stop_command + frames["stop_release"] +
            stop_helpers + sync + max(frames["stop_lifecycle"],
                frames["stop_path_off"] + frames["stop_program"] + rust["coffee_control_service_program"],
                frames["stop_path_release"] + rust["coffee_control_service_release"],
                frames["stop_heater_release"] + rust["coffee_control_service_release"]),
    })
    cycle = frames["task_main"] + frames["cycle"]
    for key in thermal:
        paths[key] = cycle + rust[selected[key][2]]
    paths["input_safety"] = cycle + max(rust[selected[key][2]] for key in brew_inputs)
    paths["steam_pid"] = cycle + rust["coffee_steam_pid_step_filtered"]
    paths["preheat_pid"] = paths["steam_pid"] + frames["preheat"]
    paths["steam_pid_admission"] = (frames["task_main"] + frames["service_command"]
                                    + rust["coffee_steam_pid_config_valid"])
    return frames, paths, budget


def _configured_brew_task_stack_bytes():
    source = BREW_RUNTIME.read_text(encoding="utf-8")
    matches = re.findall(r"^#define\s+BREW_TASK_STACK_BYTES\s+(\d+)U?\s*$",
                         source, re.MULTILINE)
    if len(matches) != 1:
        raise RuntimeError("expected one literal BREW_TASK_STACK_BYTES")
    return int(matches[0])


def _main_phase_frames(objdump, elf, symbols, frame_sets, task):
    selected = {
        "telemetry_task": task,
        "live_status": _select_symbol(symbols, "live shot status publisher",
            lambda name: "::publish_shot_live_status(" in name),
    }
    for key, name in (
            ("telemetry_publish", "(anonymous namespace)::publish_telemetry("),
            ("telemetry_snapshot", "(anonymous namespace)::publish_telemetry_snapshot("),
            ("machine_snapshot", "publish_machine_snapshot"),
            ("thermal_observation", "CoffeeShotRecorder::thermal_observation("),
            ("thermal_emit", "CoffeeShotRecorder::emit_thermal("),
            ("thermal_closes", "CoffeeShotRecorder::flush_thermal_closes("),
            ("recorder_emit_event", "(anonymous namespace)::recorder_emit_event(")):
        selected[key] = _select_symbol(symbols, name, lambda n: name in n)
    for key, name in (
            ("queue_send", "xQueueGenericSend"),
            ("critical_entry", "xPortEnterCriticalTimeout"),
            ("critical_compare", "esp_cpu_compare_and_set")):
        selected[key] = _select_symbol(symbols, name, lambda n: n == name)
    for name in ("powf", "expf", "logf", "hypotf"):
        for symbol_name in (name, "__ieee754_" + name):
            selected[symbol_name] = _select_symbol(
                symbols, symbol_name, lambda n: n == symbol_name)
    edges = {(caller, callee) for path in MAIN_PHASE_PATHS.values()
             for caller, callee in zip(("telemetry_task",) + path, path)}
    for caller, callee in sorted(edges):
        if callee == "recorder_emit_event":
            _require_thermal_emitter_call(objdump, elf, selected[caller])
            continue
        if caller == "recorder_emit_event":
            _require_indirect_call(_indirect_call_targets(
                objdump, elf, selected[caller]), selected[caller], selected[callee])
            continue
        _require_direct_or_adjacent_literal_call(
            _direct_edges(objdump, elf, selected[caller]),
            _disassemble(objdump, elf, selected[caller]),
            selected[caller], selected[callee])
    return {key: _compiled_frame(frame_sets, symbol, key)
            for key, symbol in selected.items()}


def _require_thermal_emitter_call(objdump, elf, symbol):
    # Both functions call the emitter configured by telemetry_task. Their null
    # checks precede event construction; source-map the actual indirect call,
    # rather than treating a memset/memcpy call as the emitter descent.
    source_units = dict(read_native_units(SHOT_RECORDER))
    name = symbol[2].split("(", 1)[0]
    signature = ("bool " if name.endswith("emit_thermal") else "void ") + name + "("
    marker = "emit_(emit_context_, &event, &ignored_generation)"
    source_name, line = _source_marker_location(source_units, signature, marker)
    body, _offset = _source_body(source_units[source_name], signature)
    if "emit_ == nullptr" not in body:
        raise RuntimeError("thermal emitter source binding is missing: " + name)
    calls = _callx8_instructions(_disassemble(objdump, elf, symbol))
    if calls:
        locations = _addr2line_locations(_run([
            str(objdump.parent / "xtensa-esp32s3-elf-addr2line"),
            "-a", "-f", "-C", "-e", str(elf),
            *["0x%x" % address for address, _register in calls]]))
        if any(_mapped_source_line(location, source_name) == line
               for location in locations.values()):
            return
    raise RuntimeError("compiled thermal emitter call is missing: " + name)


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


def _is_recorder_emit_event_symbol(name):
    return name.endswith(
        "recorder_emit_event(void*, coffee_shot_event_t*, unsigned long*)")


def _select_core_symbols(symbols):
    selected = {
        "telemetry_task": _select_symbol(
            symbols, "telemetry_task",
            lambda name: name.endswith("telemetry_task(void*)")),
        "gicar_egress": _select_symbol(
            symbols, "process_gicar_egress_record",
            lambda name: "process_gicar_egress_record(" in name),
        "qualified_cycle": _select_symbol(
            symbols, "CoffeeShotRecorder::qualified_cycle",
            lambda name: name.startswith("CoffeeShotRecorder::qualified_cycle(")),
        "start_shot": _select_symbol(
            symbols, "CoffeeShotRecorder::start_shot",
            lambda name: name.startswith("CoffeeShotRecorder::start_shot(")),
        "scale_wrapper": _select_symbol(
            symbols, "CoffeeShotRecorder::emit_scale_update wrapper",
            lambda name: name.startswith("CoffeeShotRecorder::emit_scale_update(")),
        "scale_snapshot": _select_symbol(
            symbols, "BrewCupMetrics::scale_metrics_snapshot",
            lambda name: name.startswith("BrewCupMetrics::scale_metrics_snapshot(")),
        "deliver": _select_symbol(
            symbols, "CoffeeShotRecorder::deliver",
            lambda name: name.startswith("CoffeeShotRecorder::deliver(")),
        "recorder_emit_event": _select_symbol(
            symbols, "recorder_emit_event", _is_recorder_emit_event_symbol),
        "queue_send": _select_symbol(
            symbols, "xQueueGenericSend", lambda name: name == "xQueueGenericSend"),
        "critical_entry": _select_symbol(
            symbols, "xPortEnterCriticalTimeout",
            lambda name: name == "xPortEnterCriticalTimeout"),
        "critical_compare": _select_symbol(
            symbols, "esp_cpu_compare_and_set",
            lambda name: name == "esp_cpu_compare_and_set"),
    }
    # GCC may outline the body after the guard. Verify the actual caller of
    # snapshot and delivery in either layout and count each compiled frame once.
    split = "CoffeeShotRecorder17emit_scale_updateEy$part$0"
    if any(split in symbol[2] for symbol in symbols):
        selected["scale_part"] = _select_symbol(
            symbols, "CoffeeShotRecorder::emit_scale_update split part",
            lambda name: split in name)
    return selected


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


def _require_indirect_call(targets, caller, callee):
    matches = [target for target in targets
               if _symbol_target_matches(target, callee)]
    if not matches:
        raise RuntimeError("compiled indirect call edge missing: %s -> %s" %
                           (caller[2], callee[2]))
    return len(matches)


def _source_body(source, signature):
    start = source.index(signature)
    end = source.index("\n}", start)
    return source[start:end], start


def _configured_task_stack_bytes(source, task="coffee_telemetry_task"):
    matches = re.findall(
        r"\bxTaskCreate\(\s*" + re.escape(task) + r"\s*,\s*\"[^\"]+\"\s*,\s*(\d+)",
        source)
    if len(matches) != 1:
        raise RuntimeError("expected one literal %s stack size, found %d" %
                           (task, len(matches)))
    return int(matches[0])


def _display_start_stack(objdump, elf, symbols, frame_sets):
    """First Brew frame formats a numeric UTC date inside the model refresh.

    Follow actual call addresses. This newlib links two different frames
    with the same local __strftime symbol name.
    """
    frames = {}
    caller = None
    for label in ("display_task", "display_refresh_model", "strftime",
                  "__strftime", "sniprintf", "_svfiprintf_r", "__ssprint_r"):
        symbol = _select_symbol(
            symbols, label,
            lambda name: name == label or name.startswith(
                ("(anonymous namespace)::" + label + "(", label + "$")),
            caller_disassembly=caller)
        frames[label] = _compiled_frame(frame_sets, symbol, label)
        caller = _disassemble(objdump, elf, symbol)
    return frames


def _source_failures(data_plane_source, recorder_source,
                     pump_strength_state_source):
    failures = []
    if not re.search(
            r"__attribute__\s*\(\(\s*noinline\s*\)\)\s*"
            r"void\s+publish_telemetry\s*\(", data_plane_source):
        failures.append("publish_telemetry must retain its noinline frame boundary")
    if not re.search(
            r"__attribute__\s*\(\(\s*noinline\s*\)\)\s*"
            r"void\s+publish_shot_live_status\s*\(", data_plane_source):
        failures.append(
            "publish_shot_live_status must retain its noinline frame boundary")
    try:
        publish, _ = _source_body(data_plane_source, "void publish_telemetry(")
        snapshot, _ = _source_body(data_plane_source,
                                 "void publish_telemetry_snapshot(")
        machine_snapshot, _ = _source_body(data_plane_source,
                                         "void publish_machine_snapshot(")
        task, _ = _source_body(data_plane_source, "void telemetry_task(")
        start_shot, _ = _source_body(
            recorder_source, "bool CoffeeShotRecorder::start_shot(")
        deliver, _ = _source_body(
            recorder_source, "bool CoffeeShotRecorder::deliver(")
        make_start, _ = _source_body(
            data_plane_source, "bool recorder_make_start(")
        begin_shot, _ = _source_body(
            pump_strength_state_source,
            "static inline bool coffee_pump_strength_begin_shot(")
        set_error, _ = _source_body(
            pump_strength_state_source,
            "static inline void coffee_pump_strength_set_error(")
    except ValueError as exc:
        failures.append("expected telemetry/recorder source body is missing: %s" % exc)
        return failures

    if "coffee_machine_snapshot_t snapshot = {};" not in machine_snapshot:
        failures.append("publish_machine_snapshot must own the machine snapshot local")
    if "coffee_machine_snapshot_t snapshot" in snapshot:
        failures.append("thermal recording must not own the publication snapshot")
    if "coffee_machine_snapshot_t snapshot" in publish:
        failures.append("stale-shot finalization must not own the publication snapshot")
    if "coffee_machine_snapshot_t snapshot" in task:
        failures.append("telemetry_task must not own the large machine snapshot local")
    if "publish_telemetry(&telemetry, now_us());" not in task:
        failures.append("telemetry_task must publish through publish_telemetry")
    if "telemetry.shot_recorder.configure(recorder_emit_event, nullptr," not in task:
        failures.append("telemetry_task must keep recorder_emit_event as its callback")
    if "recorder_make_start, nullptr)" not in task:
        failures.append("telemetry_task must bind recorder_make_start as shot factory")
    if "make_start_(start_context_, at_us, &start)" not in start_shot:
        failures.append("start_shot must invoke its configured make_start_ callback")
    if not re.search(
            r"error\s*==\s*nullptr\s*\|\|\s*error\[0\]\s*==\s*'\\0'",
            set_error):
        failures.append("set_error must clear null/empty errors before formatting")
    if not re.search(r"state->error\[0\]\s*=\s*'\\0'", set_error):
        failures.append("set_error null/empty path must clear only the first byte")
    printf_call = re.compile(
        r"\b(?:printf|fprintf|sprintf|snprintf|vprintf|vfprintf|vsprintf|"
        r"vsnprintf|asprintf)\s*\(")
    if printf_call.search(make_start):
        failures.append("recorder_make_start must not call printf-family functions")
    if printf_call.search(set_error):
        failures.append("pump strength error copy must not call printf-family functions")
    if printf_call.search(begin_shot):
        failures.append("pump begin-shot path must not call printf-family functions")
    if "coffee_pump_strength_set_error(state, nullptr);" not in begin_shot:
        failures.append("begin_shot must keep its explicit error-clear path")
    if "emit_(emit_context_, event, &generation)" not in deliver:
        failures.append("recorder delivery must retain its configured emitter call")

    start_event = "if (!deliver(&event, &current_sequence_)) return false;"
    scale_event = "emit_scale_update(at_us);"
    if start_event not in start_shot or scale_event not in start_shot:
        failures.append("start_shot must emit START and the eligible scale update")
    elif start_shot.index(start_event) >= start_shot.index(scale_event):
        failures.append("start_shot must deliver START before SCALE_UPDATE")
    return failures


def _callx8_instructions(disassembly):
    instruction_re = re.compile(
        r"^\s*([0-9a-fA-F]+):\s+(?:[0-9a-fA-F]{2,8}\s+)+"
        r"([a-zA-Z][a-zA-Z0-9.]*)\s*(.*)$")
    result = []
    for line in disassembly.splitlines():
        instruction = instruction_re.match(line)
        if instruction is None or instruction.group(2) != "callx8":
            continue
        register = re.match(r"^\s*(a\d+)\b", instruction.group(3))
        if register is not None:
            result.append((int(instruction.group(1), 16), register.group(1)))
    return result


def _has_make_start_callback_call(disassembly, source_lines,
                                  make_start_line):
    """Require the indirect call mapped to the make_start_ source expression.

    The matching call register must first be null-checked and must not be
    overwritten between that check and the call. This distinguishes the
    configured shot factory from unrelated callx8 instructions in start_shot.
    """
    instruction_re = re.compile(
        r"^\s*([0-9a-fA-F]+):\s+(?:[0-9a-fA-F]{2,8}\s+)+"
        r"([a-zA-Z][a-zA-Z0-9.]*)\s*(.*)$")
    instructions = []
    for line in disassembly.splitlines():
        instruction = instruction_re.match(line)
        if instruction is not None:
            instructions.append((int(instruction.group(1), 16),
                                 instruction.group(2), instruction.group(3)))
    for index, (address, mnemonic, operands) in enumerate(instructions):
        if mnemonic != "callx8" or source_lines.get(address) != make_start_line:
            continue
        call_register = re.match(r"^\s*(a\d+)\b", operands)
        if call_register is None:
            continue
        register = call_register.group(1)
        for branch_index in range(index - 1, -1, -1):
            _branch_address, branch_mnemonic, branch_operands = instructions[branch_index]
            if branch_mnemonic.startswith("beqz"):
                branch = re.match(
                    r"^\s*(a\d+)\s*,\s*([0-9a-fA-F]+)\b", branch_operands)
                if branch is not None and branch.group(1) == register:
                    target = int(branch.group(2), 16)
                    if target >= address:
                        break
                    preserved = True
                    for _between_address, between_mnemonic, between_operands in \
                            instructions[branch_index + 1:index]:
                        if between_mnemonic.startswith(
                                ("b", "j", "s32i", "s16i", "s8i", "call", "ret")):
                            continue
                        destination = re.match(r"^\s*(a\d+)\b", between_operands)
                        if destination is not None and destination.group(1) == register:
                            preserved = False
                            break
                    if preserved:
                        return True
                continue
            if branch_mnemonic.startswith(("j", "ret")):
                break
            if branch_mnemonic.startswith("call"):
                continue
            destination = re.match(r"^\s*(a\d+)\b", branch_operands)
            if destination is not None and destination.group(1) == register:
                break
    return _has_spilled_make_start_call(instructions, source_lines, make_start_line)


def _has_spilled_make_start_call(instructions, source_lines, make_start_line):
    """Recognize the pinned compiler's null-checked factory spill over memset.

    Keep stack-slot identities only across a known memset with a disjoint
    destination range. Unknown calls invalidate slots, and windowed calls
    invalidate caller registers. The call must still map to the exact source
    expression and reload the same owner field that was null-checked.
    """
    for call_address, op, _ in instructions:
        if op != "callx8" or source_lines.get(call_address) != make_start_line:
            continue
        prefix = [item for item in instructions if item[0] <= call_address]
        successors = {}
        for index, (address, mnemonic, operands) in enumerate(prefix):
            next_address = prefix[index + 1][0] if index + 1 < len(prefix) else None
            target = re.search(r"\b([0-9a-fA-F]+)\s+<[^>]+>", operands)
            targets = {int(target.group(1), 16)} if target and \
                mnemonic.startswith(("b", "j")) else set()
            if not mnemonic.startswith(("j", "ret")) and next_address is not None:
                targets.add(next_address)
            successors[address] = targets
        reachable = {call_address}
        while True:
            previous = len(reachable)
            reachable.update(address for address, targets in successors.items()
                             if targets & reachable)
            if len(reachable) == previous:
                break
        # This narrow witness handles guard/return blocks, not arbitrary joins
        # with divergent pointer state. Refuse ambiguous paths conservatively.
        if any(len(targets & reachable) > 1
               for address, targets in successors.items() if address in reachable):
            continue
        registers = {"a1": ("stack", 0), "a2": ("owner", 0)}
        slots = {}
        checked = set()
        for address, mnemonic, operands in prefix:
            if address not in reachable:
                continue
            destination = re.match(r"^(a\d+)\b", operands.strip())
            reg = destination.group(1) if destination else None
            parts = [part.strip() for part in operands.split(",")]
            if mnemonic.startswith("beqz"):
                value = registers.get(reg)
                target = re.search(r"\b([0-9a-fA-F]+)\s+<[^>]+>", operands)
                # emit_, emit_context_, make_start_: third pointer field on the
                # pinned 32-bit Xtensa ABI, matching the compiled owner layout.
                if value == ("owner_field", 8) and target and \
                        int(target.group(1), 16) not in reachable:
                    checked.add(value)
                continue
            if mnemonic.startswith(("b", "j", "ret", "entry")):
                continue
            if mnemonic in ("call8", "callx8"):
                target = registers.get(reg) if mnemonic == "callx8" else None
                if address == call_address:
                    if target in checked:
                        return True
                    break
                start, count = registers.get("a10"), registers.get("a12")
                if target == ("function", "memset") and start is not None and \
                        start[0] == "stack" and count is not None and count[0] == "constant":
                    slots = {offset: value for offset, value in slots.items()
                             if not (offset < start[1] + count[1] and
                                     offset + 4 > start[1])}
                else:
                    slots.clear()
                registers = {name: value for name, value in registers.items()
                             if int(name[1:]) < 8}
                continue
            if mnemonic.startswith("s32i") and len(parts) == 3:
                base = registers.get(parts[1])
                if base is not None and base[0] == "stack":
                    slots[base[1] + int(parts[2], 0)] = registers.get(reg)
                else:
                    slots.clear()
                continue
            if mnemonic.startswith(("s16i", "s8i")):
                slots.clear()
                continue
            value = None
            if mnemonic in ("mov", "mov.n") and len(parts) == 2:
                value = registers.get(parts[1])
            elif mnemonic.startswith("movi") and len(parts) == 2:
                value = ("constant", int(parts[1], 0))
            elif mnemonic in ("addi", "addi.n", "addmi") and len(parts) == 3:
                base = registers.get(parts[1])
                if base is not None and base[0] in ("stack", "owner", "constant"):
                    value = (base[0], base[1] + int(parts[2], 0))
            elif mnemonic in ("add", "add.n") and len(parts) == 3:
                left, right = registers.get(parts[1]), registers.get(parts[2])
                if left is not None and right is not None:
                    if left[0] == "constant":
                        left, right = right, left
                    if right[0] == "constant" and left[0] in ("stack", "owner"):
                        value = (left[0], left[1] + right[1])
            elif mnemonic == "l32r":
                target = re.search(r"<([^<>]+)>\)\s*$", operands)
                if target:
                    value = ("function", target.group(1))
            elif mnemonic.startswith("l32i") and len(parts) == 3:
                base = registers.get(parts[1])
                if base is not None and base[0] == "stack":
                    value = slots.get(base[1] + int(parts[2], 0))
                elif base is not None and base[0] == "owner":
                    value = ("owner_field", base[1] + int(parts[2], 0))
            if reg is not None:
                if value is None:
                    registers.pop(reg, None)
                else:
                    registers[reg] = value
    return False


def _addr2line_locations(output):
    lines = output.splitlines()
    locations = {}
    index = 0
    while index + 2 < len(lines):
        address = re.fullmatch(r"0x([0-9a-fA-F]+)", lines[index].strip())
        if address is not None:
            locations[int(address.group(1), 16)] = lines[index + 2].strip()
            index += 3
        else:
            index += 1
    return locations


def _mapped_source_line(location, source_name):
    match = re.search(
        r"(?:^|[/\\])" + re.escape(source_name) + r":(\d+)(?:\D|$)",
        location)
    return None if match is None else int(match.group(1))


def _source_marker_location(source_units, signature, marker):
    """Return the real included unit name and local line for a code marker."""
    for source_name, source in source_units.items():
        if signature not in source:
            continue
        body, body_offset = _source_body(source, signature)
        if marker not in body:
            continue
        line = source.count("\n", 0, body_offset + body.index(marker)) + 1
        return source_name, line
    raise RuntimeError("source marker is missing: %s / %s" % (signature, marker))


def _start_factory_nonprintf_depth(frames):
    """Bound the observation-only recorder factory and its clock/random calls."""
    random_path = frames["esp_fill_random"] + max(
        frames["esp_clk_cpu_freq"], frames["esp_clk_apb_freq"])
    timer_path = frames["esp_timer_get_time"] + \
        frames["systimer_hal_get_counter_value"]
    time_path = frames["gettimeofday"] + frames["_gettimeofday_r"] + max(
        frames["adjust_boot_time"] + frames["esp_time_impl_get_time_since_boot"] +
            frames["systimer_hal_get_counter_value"],
        frames["esp_time_impl_get_time_since_boot"] +
            frames["systimer_hal_get_counter_value"],
        frames["lock_acquire"] + frames["retarget_lock_acquire"],
        frames["lock_release"] + frames["retarget_lock_release"])
    return frames["recorder_make_start"] + max(
        random_path, timer_path, time_path,
        frames["coffee_shot_start_utc_for_capture"])


def _callback_frame_sizes(symbols, frame_sets):
    def frame(label, predicate, required=True):
        found = [symbol for symbol in symbols if predicate(symbol[2])]
        if not found and not required:
            return 0
        symbol = _select_symbol(symbols, label, predicate)
        return _compiled_frame(frame_sets, symbol, label)

    return {
        "recorder_make_start": frame(
            "recorder_make_start",
            lambda name: name.endswith(
                "recorder_make_start(void*, unsigned long long, coffee_shot_start_t*)")),
        "esp_fill_random": frame("esp_fill_random", lambda name: name == "esp_fill_random"),
        "esp_clk_cpu_freq": frame("esp_clk_cpu_freq", lambda name: name == "esp_clk_cpu_freq"),
        "esp_clk_apb_freq": frame("esp_clk_apb_freq", lambda name: name == "esp_clk_apb_freq"),
        "esp_timer_get_time": frame("esp_timer_get_time", lambda name: name == "esp_timer_get_time"),
        "systimer_hal_get_counter_value": frame(
            "systimer_hal_get_counter_value",
            lambda name: name == "systimer_hal_get_counter_value"),
        "gettimeofday": frame("gettimeofday", lambda name: name == "gettimeofday"),
        "_gettimeofday_r": frame("_gettimeofday_r", lambda name: name == "_gettimeofday_r"),
        "adjust_boot_time": frame("adjust_boot_time", lambda name: name == "adjust_boot_time"),
        "esp_time_impl_get_time_since_boot": frame(
            "esp_time_impl_get_time_since_boot",
            lambda name: name == "esp_time_impl_get_time_since_boot"),
        "lock_acquire": frame("_lock_acquire", lambda name: name == "_lock_acquire"),
        "retarget_lock_acquire": frame(
            "__retarget_lock_acquire", lambda name: name == "__retarget_lock_acquire"),
        "lock_release": frame("_lock_release", lambda name: name == "_lock_release"),
        "retarget_lock_release": frame(
            "__retarget_lock_release", lambda name: name == "__retarget_lock_release"),
        "coffee_shot_start_utc_for_capture": frame(
            "coffee_shot_start_utc_for_capture",
            lambda name: name.startswith("coffee_shot_start_utc_for_capture(")),
    }


def _start_factory_callback_depth(frames, factory_targets, error_targets=()):
    """Bound the recorder callback; pump decisions now run on the brew stack."""
    if "snprintf" in factory_targets or "snprintf" in error_targets:
        raise RuntimeError("recorder start factory unexpectedly reaches snprintf")
    return _start_factory_nonprintf_depth(frames)


def _has_emitter_field_call(disassembly, owner_symbol):
    instruction_re = re.compile(
        r"^\s*[0-9a-fA-F]+:\s+(?:[0-9a-fA-F]{2,8}\s+)+"
        r"([a-zA-Z][a-zA-Z0-9.]*)\s*(.*)$")
    instructions = []
    for line in disassembly.splitlines():
        instruction = instruction_re.match(line)
        if instruction is None:
            continue
        instructions.append((int(line.split(":", 1)[0].strip(), 16),
                             instruction.group(1), instruction.group(2)))

    owner_start, owner_size, _owner_name = owner_symbol
    owner_end = owner_start + owner_size
    aliases = {"a2": owner_start}
    # A prologue copy of `this` in a2..a7 survives windowed calls. Branches do
    # not themselves overwrite it. Do not infer new aliases inside branches;
    # any subsequent assignment kills a known alias conservatively.
    in_prologue = True
    branch_targets = [int(match.group(1), 16)
                      for _address, op, operands in instructions
                      if op.startswith(("b", "j"))
                      and (match := re.search(
                          r"\b([0-9a-fA-F]+)\s+<[^>]+>", operands))]
    pending_register = None
    field_load_address = None
    null_skip_targets = []
    for address, mnemonic, operands in instructions:
        if pending_register is not None:
            if mnemonic == "callx8":
                call = re.match(r"^\s*(a\d+)\b", operands)
                if call is not None and call.group(1) == pending_register:
                    no_branch_into_call = not any(
                        field_load_address < target <= address
                        for target in branch_targets)
                    null_path_skips_call = all(
                        owner_start <= target < owner_end and target > address
                        for target in null_skip_targets)
                    if no_branch_into_call and null_skip_targets and null_path_skips_call:
                        return True
                pending_register = None
                null_skip_targets = []
                continue
            if mnemonic.startswith("beqz"):
                branch = re.match(
                    r"^\s*(a\d+)\s*,\s*([0-9a-fA-F]+)\s+<[^>]+>",
                    operands)
                if branch is not None and branch.group(1) == pending_register:
                    null_skip_targets.append(int(branch.group(2), 16))
                    continue
                pending_register = None
                null_skip_targets = []
                continue
            # Any other control-flow change makes the selected call path
            # ambiguous; only preserve explicit, non-clobbering setup.
            if mnemonic.startswith(("b", "j")) or mnemonic == "call8":
                pending_register = None
                null_skip_targets = []
                continue
            if mnemonic.startswith("s") and len(mnemonic) > 1 and \
                    mnemonic[1].isdigit():
                continue
            if mnemonic.startswith(("mov", "movi", "addi", "addmi", "l32i",
                                    "or", "and", "extui")):
                destination = re.match(r"^\s*(a\d+)\b", operands)
                if destination is None or \
                        destination.group(1) != pending_register:
                    continue
            pending_register = None
            null_skip_targets = []
            continue

        if mnemonic in ("mov", "mov.n"):
            move = re.match(r"^\s*(a\d+)\s*,\s*(a\d+)\b", operands)
            if move is None:
                continue
            destination, source = move.groups()
            source_origin = aliases.get(source)
            aliases.pop(destination, None)
            if source_origin is not None and in_prologue:
                aliases[destination] = source_origin
            continue
        if mnemonic.startswith("l32i"):
            load = re.match(
                r"^\s*(a\d+)\s*,\s*(a\d+)\s*,\s*(0x[0-9a-fA-F]+|\d+)\b",
                operands)
            if load is None:
                continue
            destination, base, offset_text = load.groups()
            base_origin = aliases.get(base)
            aliases.pop(destination, None)
            try:
                offset = int(offset_text, 0)
            except ValueError:
                continue
            if base_origin is not None and offset == 0:
                pending_register = destination
                field_load_address = address
                null_skip_targets = []
            continue
        if mnemonic.startswith(("b", "j")) or mnemonic in ("ret", "retw"):
            in_prologue = False
            continue
        if mnemonic in ("call8", "callx8"):
            in_prologue = False
            aliases = {reg: origin for reg, origin in aliases.items()
                       if int(reg[1:]) < 8}
            continue
        if mnemonic.startswith("s") and len(mnemonic) > 1 and \
                mnemonic[1].isdigit():
            continue
        destination = re.match(r"^\s*(a\d+)\b", operands)
        if destination is not None:
            aliases.pop(destination.group(1), None)
    return False


def _path_depths(frames):
    """Return peak nested frames; sibling calls use max, not sum."""
    callback_queue = sum(frames[name] for name in (
        "recorder_emit_event", "queue_send", "critical_entry", "critical_compare"))
    delivery = frames["deliver"] + callback_queue
    scale_update = (frames["scale_wrapper"] + frames.get("scale_part", 0) +
                    max(frames["scale_snapshot"], delivery))
    common = (frames["telemetry_task"] + frames["gicar_egress"] +
              frames["qualified_cycle"] + frames["start_shot"])
    return {
        "no_scale": common + delivery,
        "connected_scale": common + max(delivery, scale_update),
        "make_start_callback": common + frames["start_factory_callback"],
    }


def _disassemble(objdump, elf, symbol):
    address, size, _name = symbol
    return _run([str(objdump), "-dC",
                 "--start-address=0x%x" % address,
                 "--stop-address=0x%x" % (address + size), str(elf)])


def _disassemble_blocks(objdump, elf, symbol):
    """Restart at branch destinations swallowed by Xtensa alignment padding.

    A linear decode can consume the first byte of a live block as part
    of a dead instruction after a return or jump. This happens in the
    shot factory and the BLE timer queue handoff on different builds.
    """
    start, size, name = symbol
    end = start + size
    code = _disassemble(objdump, elf, symbol)
    instruction = re.compile(r"^\s*([0-9a-fA-F]+):\s+([0-9a-fA-F]+)\s+")
    for _ in range(512):
        lines = [(int(m[1], 16), len(m[2]) // 2, line)
                 for line in code.splitlines() if (m := instruction.match(line))]
        missing = _local_branch_targets(code, start, end) - {pc for pc, _, _ in lines}
        if not missing:
            return code
        # A spurious instruction decoded in alignment padding can
        # itself invent a backwards edge. Prioritize a destination
        # immediately following padding after a jump or return.
        after_jump = {pc + length + 1 for pc, length, line in lines
                      if re.search(r"\s(?:j|j\.l|retw|retw\.n)\s", line + " ")}
        target = min(missing & after_jump or missing)
        prefix = [line for pc, length, line in lines if pc + length <= target]
        code = "\n".join(prefix) + "\n" + _disassemble(
            objdump, elf, (target, end - target, name))
    raise RuntimeError(f"could not resolve branch boundaries in {name} at {target:#x}")


def _check_gap_elf(elf, toolchain_dir, fixed_reserve, irq_admission):
    """Check the observed telemetry overflow's stale-shot finalization path.

    The emitter is the callback bound by telemetry_task, as in the start-path
    witness. Include the nested pressure router while finish_shot's terminal
    event frame is allocated. transport_gap clears the partial interval first.
    """
    symbols = _parse_symbols(_run([
        str(toolchain_dir / "xtensa-esp32s3-elf-nm"), "-C", "-S", str(elf)]))
    frame_sets = _parse_frames(_run([
        str(toolchain_dir / "xtensa-esp32s3-elf-readelf"),
        "--debug-dump=frames", str(elf)]))
    objdump = toolchain_dir / "xtensa-esp32s3-elf-objdump"
    selected = {}
    for name in ("telemetry_task", "publish_telemetry", "begin_stale_gap",
                 "stale_machine", "transport_gap", "finish_shot",
                 "flush_pending_pressure", "route_pressure_event",
                 "emit_pressure_event", "deliver",
                 "recorder_emit_event", "xQueueGenericSend",
                 "xPortEnterCriticalTimeout", "esp_cpu_compare_and_set"):
        selected[name] = _select_symbol(symbols, name, lambda value, n=name:
            "::operator()(" not in value and (value == n or
            value.startswith("CoffeeShotRecorder::" + n + "(") or
            value.startswith("(anonymous namespace)::" + n + "(")))
    frames = {name: _compiled_frame(frame_sets, symbol, name)
              for name, symbol in selected.items()}
    # This GCC emits an out-of-line pressure routing lambda on the final flush.
    lambdas = [symbol for symbol in symbols if
               "CoffeeShotRecorder::route_pressure_event(" in symbol[2] and
               "::operator()(" in symbol[2]]
    if len(lambdas) != 1:
        raise RuntimeError("expected one compiled pressure routing lambda")
    selected["pressure_route_callback"] = lambdas[0]
    frames["pressure_route_callback"] = _compiled_frame(
        frame_sets, lambdas[0], "pressure_route_callback")
    prefix = ("telemetry_task", "publish_telemetry", "begin_stale_gap",
              "stale_machine", "transport_gap", "finish_shot")
    pressure = ("flush_pending_pressure", "route_pressure_event",
                "pressure_route_callback", "emit_pressure_event", "deliver")
    queue = ("recorder_emit_event", "xQueueGenericSend",
             "xPortEnterCriticalTimeout", "esp_cpu_compare_and_set")
    for path in (prefix, ("finish_shot",) + pressure, queue):
        for caller, callee in zip(path, path[1:]):
            _require_direct_or_adjacent_literal_call(
                _direct_edges(objdump, elf, selected[caller]),
                _disassemble(objdump, elf, selected[caller]),
                selected[caller], selected[callee])
    task_bytes = _configured_task_stack_bytes(
        read_data_plane_source("telemetry"))
    budget = task_bytes - fixed_reserve - irq_admission
    rust = check_rust_stack.check(objdump, elf, symbols, frame_sets)
    depths = {"stale_pressure_flush": rust["coffee_telemetry_task"] +
              sum(frames[n] for n in prefix + pressure + queue)}
    print("configured telemetry stack: %d B; frame budget: %d B" % (task_bytes, budget))
    print("selected frames: " + ", ".join("%s=%d" % item for item in frames.items()))
    for name, depth in depths.items():
        print("%s: %d B; reserve after fixed/IRQ allowances: %d B" %
              (name, depth, budget - depth))
    failed = any(depth > budget for depth in depths.values())
    print("FAIL: stale-shot finalization exceeds stack budget" if failed else
          "PASS: selected stale-shot finalization paths fit with both reserves")
    return int(failed)


def _check_elf(elf, toolchain_dir, fixed_reserve, irq_admission, evidence_path=None):
    nm = toolchain_dir / "xtensa-esp32s3-elf-nm"
    objdump = toolchain_dir / "xtensa-esp32s3-elf-objdump"
    readelf = toolchain_dir / "xtensa-esp32s3-elf-readelf"
    addr2line = toolchain_dir / "xtensa-esp32s3-elf-addr2line"
    for tool in (nm, objdump, readelf, addr2line):
        if not tool.is_file():
            raise RuntimeError("Xtensa tool not found: %s" % tool)
    if not elf.is_file():
        raise RuntimeError("ELF not found: %s" % elf)

    data_plane_source = read_data_plane_source("storage", "telemetry", "brew")
    recorder_units = dict(read_native_units(SHOT_RECORDER))
    recorder_source = read_native_source(SHOT_RECORDER)
    pump_strength_state_source = PUMP_STRENGTH_STATE.read_text(encoding="utf-8")
    task_bytes = _configured_task_stack_bytes(data_plane_source)
    frame_budget = task_bytes - fixed_reserve - irq_admission
    if frame_budget <= 0:
        raise RuntimeError("configured telemetry stack is consumed by its reserves")

    symbols = _parse_symbols(_run([str(nm), "-C", "-S", str(elf)]))
    selected = _select_core_symbols(symbols)
    frame_sets = _parse_frames(
        _run([str(readelf), "--debug-dump=frames", str(elf)]))
    frames = {
        name: _compiled_frame(frame_sets, symbol, name)
        for name, symbol in selected.items()
    }
    frames.update(_callback_frame_sizes(symbols, frame_sets))

    scale_body = "scale_part" if "scale_part" in selected else "scale_wrapper"
    direct_edges = {
        name: _direct_edges(objdump, elf, selected[name])
        for name in ("telemetry_task", "gicar_egress", "qualified_cycle", "start_shot",
                     "scale_wrapper", "scale_part", "queue_send",
                     "critical_entry") if name in selected
    }
    if scale_body == "scale_part":
        _require_direct_call(direct_edges["scale_wrapper"],
                             selected["scale_wrapper"], selected["scale_part"])
    for caller, callee in (
            ("telemetry_task", "gicar_egress"),
            ("gicar_egress", "qualified_cycle"),
            ("qualified_cycle", "start_shot"),
            ("start_shot", "deliver"),
            ("start_shot", "scale_wrapper"),
            (scale_body, "scale_snapshot"),
            (scale_body, "deliver"),
            ("queue_send", "critical_entry"),
            ("critical_entry", "critical_compare")):
        if (caller, callee) in (("start_shot", "deliver"),
                                (scale_body, "deliver")):
            _require_direct_or_adjacent_literal_call(
                direct_edges[caller],
                _disassemble(objdump, elf, selected[caller]),
                selected[caller], selected[callee])
        else:
            _require_direct_call(direct_edges[caller],
                                 selected[caller], selected[callee])

    callback_targets = _indirect_call_targets(
        objdump, elf, selected["recorder_emit_event"])
    _require_indirect_call(callback_targets, selected["recorder_emit_event"],
                           selected["queue_send"])
    if not _has_emitter_field_call(_disassemble(
            objdump, elf, selected["deliver"]), selected["deliver"]):
        raise RuntimeError("compiled deliver -> configured emitter edge is missing")

    make_start_symbol = _select_symbol(
        symbols, "recorder_make_start",
        lambda name: name.endswith(
            "recorder_make_start(void*, unsigned long long, coffee_shot_start_t*)"))
    make_start_targets = _indirect_call_targets(objdump, elf, make_start_symbol)

    make_start_source, make_start_line = _source_marker_location(
        recorder_units, "bool CoffeeShotRecorder::start_shot(",
        "make_start_(start_context_, at_us, &start)")
    start_shot_disassembly = _disassemble_blocks(
        objdump, elf, selected["start_shot"])
    callx_sites = _callx8_instructions(start_shot_disassembly)
    if not callx_sites:
        raise RuntimeError("compiled start_shot has no indirect make_start_ call")
    addr2line_output = _run([str(addr2line), "-a", "-f", "-C", "-e", str(elf)] +
                            ["0x%x" % address for address, _register in callx_sites])
    resolved_locations = _addr2line_locations(addr2line_output)
    start_shot_source_lines = {}
    for address, location in resolved_locations.items():
        line = _mapped_source_line(location, make_start_source)
        if line is not None:
            start_shot_source_lines[address] = line
    if not _has_make_start_callback_call(
            start_shot_disassembly, start_shot_source_lines, make_start_line):
        raise RuntimeError(
            "compiled start_shot make_start_ field call/target is not verified")

    frames["start_factory_callback"] = _start_factory_callback_depth(
        frames, make_start_targets)

    depths = _path_depths(frames)
    main_frames = _main_phase_frames(
        objdump, elf, symbols, frame_sets, selected["telemetry_task"])
    depths.update(_main_phase_depths(main_frames))
    evidence = {"port_reserve_bytes": fixed_reserve, "irq_reserve_bytes": irq_admission}
    rust = check_rust_stack.check(objdump, elf, symbols, frame_sets, evidence)
    # The Rust task retains its turn while the native adapter runs. Charge
    # the whole entry peak even when only the dispatch prefix overlaps.
    prefix = rust["coffee_telemetry_task"]
    table = _select_symbol(symbols, "telemetry driver", lambda n: n.endswith("::telemetry_driver"))
    _verify_callbacks(objdump, elf, table, [0, selected["telemetry_task"][0], None, None])
    depths = {name: depth + prefix for name, depth in depths.items()}
    paths = evidence["selected_task_paths"] = {}
    limits = _transport_stack(objdump, elf, symbols, frame_sets, data_plane_source, rust,
                              fixed_reserve + irq_admission, paths)
    limits.update(_pressure_stack(objdump, elf, symbols, frame_sets,
                                  read_data_plane_source("pump"), rust, fixed_reserve + irq_admission,
                                  paths))
    evidence["required_external_subtree_limits_bytes"] = limits
    brew_frames, brew_depths, brew_budget = _brew_owner_stack(
        objdump, elf, symbols, frame_sets, rust, fixed_reserve, irq_admission)
    source_failures = _source_failures(
        data_plane_source, recorder_source, pump_strength_state_source)
    publish_matches = [symbol for symbol in symbols
                       if "publish_telemetry(" in symbol[2]]
    if len(publish_matches) != 1:
        source_failures.append(
            "expected one compiled publish_telemetry helper symbol, found %d" %
            len(publish_matches))
    else:
        publish_symbol = publish_matches[0]
        task_edges = _direct_edges(objdump, elf, selected["telemetry_task"])
        try:
            _require_direct_call(task_edges, selected["telemetry_task"],
                                 publish_symbol)
            _compiled_frame(frame_sets, publish_symbol, "publish_telemetry")
        except RuntimeError as exc:
            source_failures.append(str(exc))

    display_frames = _display_start_stack(objdump, elf, symbols, frame_sets)
    display_budget = (_configured_task_stack_bytes(data_plane_source, "display_task")
                      - fixed_reserve - irq_admission)
    display_depth = sum(display_frames.values())
    print("display shot-start UTC frames: " + ", ".join(
        "%s=%d" % item for item in display_frames.items()))
    print("display shot-start UTC path: %d B; frame budget: %d B" %
          (display_depth, display_budget))
    print("configured telemetry stack: %d B" % task_bytes)
    print("reserves: fixed=%d B; IRQ admission=%d B; frame budget=%d B" %
          (fixed_reserve, irq_admission, frame_budget))
    print("configured brew stack: %d B; frame budget after the same reserves: %d B" %
          (_configured_brew_task_stack_bytes(), brew_budget))
    print("selected frames: %s" % ", ".join(
        "%s=%d" % (name, frames[name]) for name in (
            "telemetry_task", "gicar_egress", "qualified_cycle", "start_shot", "scale_wrapper",
            "scale_part", "scale_snapshot", "deliver", "recorder_emit_event",
            "queue_send", "critical_entry", "critical_compare") if name in frames))
    print("recorder factory frame: %d B; callback path: %d B" %
          (frames["recorder_make_start"], depths["make_start_callback"]))
    print("peak no-scale shot-start path: %d B" % depths["no_scale"])
    print("peak connected-scale shot-start path: %d B" % depths["connected_scale"])
    print("peak make-start callback path: %d B" % depths["make_start_callback"])
    print("main-phase live-status publisher frame: %d B" %
          main_frames["live_status"])
    print("thermal frames: preparation=%d B; machine_snapshot=%d B; emit=%d B; close=%d B" %
          tuple(main_frames[key] for key in (
              "telemetry_snapshot", "machine_snapshot", "thermal_emit", "thermal_closes")))
    for name in MAIN_PHASE_PATHS:
        print("peak main-phase %s path: %d B" % (name, depths[name]))
    print("compiled brew owner frames: " + ", ".join(
        "%s=%d" % (name, brew_frames[name]) for name in (
            "task_main", "cycle", "pump_wrapper", "pump_decision")))
    for name, depth in brew_depths.items():
        paths["Brew " + name] = {"depth_bytes": depth, "available_bytes": brew_budget}
        print("brew %s path: %d B; reserve remaining: %d B" %
              (name, depth, brew_budget - depth))

    failures = _main_phase_frame_failures(main_frames)
    if display_depth > display_budget:
        failures.append("display shot-start UTC path is %d B over the %d B frame budget" %
                        (display_depth - display_budget, display_budget))
    for path, depth in depths.items():
        if depth > frame_budget:
            failures.append("%s path is %d B over the %d B frame budget" %
                            (path, depth - frame_budget, frame_budget))
    for path, depth in brew_depths.items():
        if depth > brew_budget:
            failures.append("brew %s path is %d B over the %d B frame budget" %
                            (path, depth - brew_budget, brew_budget))
    failures.extend(source_failures)
    if failures:
        for failure in failures:
            print("FAIL: %s" % failure)
        return 1
    if evidence_path is not None:
        evidence_path.write_text(json.dumps(evidence, sort_keys=True))
    print("PASS: selected telemetry, display and brew owner paths fit with both reserves")
    return 0


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("elf", type=Path, help="linked Xtensa firmware ELF")
    parser.add_argument("--toolchain-dir", type=Path, required=True,
                        help="directory containing xtensa-esp32s3-elf-nm/objdump/readelf")
    parser.add_argument("--stale-shot", action="store_true",
                        help="check the stale-shot pressure flush path")
    parser.add_argument("--rust-evidence", type=Path,
                        help="record linked Rust graph and external budget assumptions")
    parser.add_argument("--fixed-reserve-bytes", type=int,
                        default=FIXED_PORT_RESERVE_BYTES,
                        help="conservative port reserve (default: 336 B for pinned ESP32-S3 port)")
    parser.add_argument("--irq-admission-bytes", type=int,
                        default=MINIMUM_IRQ_ADMISSION_BYTES,
                        help="minimum IRQ/context-spill allowance (default: 208 B)")
    args = parser.parse_args(argv)
    if args.fixed_reserve_bytes < FIXED_PORT_RESERVE_BYTES:
        parser.error("fixed reserve must be at least %d B" % FIXED_PORT_RESERVE_BYTES)
    if args.irq_admission_bytes < MINIMUM_IRQ_ADMISSION_BYTES:
        parser.error("IRQ admission must be at least %d B" % MINIMUM_IRQ_ADMISSION_BYTES)
    try:
        if args.stale_shot:
            if args.rust_evidence:
                parser.error("--rust-evidence requires the full telemetry gate")
            return _check_gap_elf(args.elf, args.toolchain_dir,
                                  args.fixed_reserve_bytes, args.irq_admission_bytes)
        return _check_elf(args.elf, args.toolchain_dir, args.fixed_reserve_bytes,
                          args.irq_admission_bytes, args.rust_evidence)
    except (OSError, RuntimeError, ValueError) as exc:
        print("ERROR: %s" % exc, file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
