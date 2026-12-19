"""Follow synchronous ESP32-S3 driver calls in the actual linked image."""

from collections import deque
from copy import copy
import hashlib
import os
from pathlib import Path
import re
import subprocess

if __package__:
    from . import check_storage_drivers as io, check_sqlite_stack as sqlite
    from . import check_touch_stack as touch, check_port_yield, check_panel_stack as panel
    from . import check_recovery_nvs as nvs, check_recovery_drivers as drivers, check_recovery_sd as sd
    from . import check_rust_stack as xt, check_nimble_stack as ble
    from .check_storage_startup_stack import _parse_symbols
else:
    import check_storage_drivers as io
    import check_sqlite_stack as sqlite
    import check_touch_stack as touch, check_port_yield, check_panel_stack as panel
    import check_recovery_nvs as nvs, check_recovery_drivers as drivers, check_recovery_sd as sd
    import check_rust_stack as xt, check_nimble_stack as ble
    from check_storage_startup_stack import _parse_symbols


BOOT_IO = ("coffee_uart_claim", "coffee_uart_release", "coffee_uart_spawn")
BOOT = {"coffee_uart_boot", *BOOT_IO}
APPLICATION_TASKS = {
    "coffee_scale_task": (4096, 20),
    "coffee_uart_worker_task": (5120, 20), "coffee_uart_supervisor_task": (4096, 20),
    "coffee_brew_task": (4096, 19), "coffee_telemetry_task": (4096, 5),
    io.WATCH: (4096, 2), io.RECEIVER: (5120, 2), "coffee_storage_task": (8192, 1), "coffee_touch_task": (3072, 2),
    "coffee_display_task": (4096, 2), "coffee_pump_task": (3584, 2),
}
# Every slot is checked against the immutable FreeRTOS argument. Follow
# both ADC operations and all three legal consumers of a release token.
PUMP_TABLE = (
    "coffee_bus_create", "coffee_bus_attach", "coffee_bus_remove", "coffee_bus_destroy",
    "coffee_bus_reset_pins", "coffee_bus_read", "coffee_bus_write", "coffee_bus_probe",
    0x103, "pump_pressure_start_conversion", "pump_pressure_read_conversion",
    "pump_pressure_publish", "pump_clock", "pump_uart", "pump_preference",
    "pump_power_sample", "pump_link_publish", "pump_exchange",
)
PUMP_CALLBACKS = {
    "coffee::pump::port::" + key: {PUMP_TABLE[slot] for slot in slots}
    for key, slots in (
        ("create", [0]), ("attach", [1]), ("release", [2, 3, 4]), ("read", [5]),
        ("write", [6]), ("probe", [7]), ("pressure", [11]), ("clock", [12]),
        ("serial", [13]), ("selection", [14]), ("power", [15]),
        ("publish", [16]), ("exchange", [17]),
    )
}
PUMP_CALLBACKS[xt.PRESSURE] = set(PUMP_TABLE[9:11])
RADIO_CALLBACKS = {
    "coffee::scale::gatt::request": set(ble.GATT[:2]),
    "coffee::scale::gatt::characteristics": {ble.GATT[2]},
    "coffee::scale::gatt::descriptors": {ble.GATT[3]},
    "coffee::scale::gatt::subscribe": {ble.GATT[4]},
}
DISPATCH = {**PUMP_CALLBACKS, **RADIO_CALLBACKS,
            "coffee::display::worker::invoke": {"coffee_panel_service"},
            "coffee::display::touch::invoke": {"coffee_touch_service"}}
# A review read and write share one binding. The two direct callers
# translate their own errors. All other calls retain the common helper.
SHOT_SUBMIT = "coffee_data_plane_shot_submit"
SHOT_HELPER = "submit_shot_request"
SHOT_BINDINGS = {
    "coffee_uart_" + name: SHOT_HELPER for name in (
        "recipe_create", "recipe_revise", "recipe_archive", "recipe_select",
        "recipe_detail", "recipe_page", "shot_page", "shot_statistics_page",
        "shot_detail", "shot_review", "shot_samples", "shot_scale_events",
        "shot_pressure_events", "recording_samples", "recording_scale_events",
        "recording_pressure_events", "shot_flow_debug_page",
        "stop_learning_update", "stop_learning_reset",
    )
}
SHOT_BINDINGS.update({"coffee_uart_recipe_profile_save": SHOT_SUBMIT,
                      "coffee_uart_temperature_learning_reset": SHOT_SUBMIT,
                      SHOT_HELPER: SHOT_SUBMIT})

# Only the native handoff counts here. Interpreter work before or
# after the verified call needs its own bound.
UART_BINDINGS = {
    "coffee_uart_data_start": ("Workspace attachment", "coffee_machine_attach"),
    "coffee_uart_native_soft_reset_cleanup": ("Workspace detachment", "coffee_machine_detach"),
    "coffee_uart_enqueue_command": ("Workspace command submission", "coffee_command_submit"),
    "coffee_uart_stop": ("Workspace UART stop", "coffee_uart_stop_workers"),
    "coffee_uart_stop_input_snapshot": ("Workspace stop input", "coffee_uart_copy_current_stop_input"),
}

def restart_limit(rust):
    return min(rust[f"required_{key}_subtree_limits_bytes"]["esp_restart"]
               for key in ("watch", "start", "external"))


# Native entry-to-return bounds only. The caller must supply this much
# remaining stack when the workspace binding calls an operation.
# Startup reaches these three private Rust operations directly, without
# returning through an opaque platform callback. Bound each independently.
PREPARE_ROWS = "coffee::storage::resources::prepare"
ROLLBACK_ROWS = "coffee::storage::resources::rollback"
REPORT_ERROR = "coffee::storage::health::error"
LAUNCHERS = {f"coffee_start_{operation}": f"coffee_{worker}_task" for operation, worker in (
    ("storage", "storage"), ("reader", "telemetry"), ("touch", "touch"),
    ("display", "display"), ("pump", "pump"),
)}
CLIENTS = {"coffee_uart_storage_queue_snapshot", "coffee_data_plane_status",
           "coffee_uart_copy_current_stop_input",
           "coffee_data_plane_control_owner_wait", "coffee_data_plane_control_owner_wake",
           "coffee_data_plane_control_owner_wake_ui", "coffee_data_plane_control_owner_wake_for_scale",
           "coffee_data_plane_usb_ota_poc_status", "coffee_data_plane_usb_ota_poc_diagnostics",
           "coffee_data_plane_ota_status",
           "coffee_data_plane_flow_debug_capture_status", SHOT_SUBMIT,
           PREPARE_ROWS, ROLLBACK_ROWS, "coffee_data_plane_resource_submit",
           "coffee_data_plane_log_files", "coffee_data_plane_request_log_range",
           "coffee_data_plane_storage_failure_diagnostics", REPORT_ERROR}
# Native entry-to-return ceiling including drivers, before the VM binding.
# A caller must have this much stack free. Never spend the VM task's entire
# allocation on a nested call from the interpreter.
PRODUCER_CAP = 3072
# Like update submission, a capture request can reach persistent I/O.
# Restore also runs from boot. Charge each native invocation independently.
HISTORY = {"coffee_history_restore", "coffee_history_settings", "coffee_history_set"}
FLOW = {"coffee_flow_restore", "coffee_flow_set"}
# Generated command submission includes the state and control locks,
# the pump wake after preemption, and the queue handoff.
WORKSPACE = {"coffee_machine_attach", "coffee_machine_detach", "coffee_uart_stop_workers"}
IO_CLIENTS = (xt.PRODUCERS | xt.DISPLAY_CAPTURE | set(xt.DISPLAY_LAYOUT)
              | HISTORY | FLOW | WORKSPACE | {"coffee_command_submit",
                  "coffee_scale_admit_tare_locked", "coffee_submit_scale_quality"})
# The two ordinary restart branches share the existing platform graph.
# The terminal reset and Wi-Fi hook use separate walks and budgets.
SHUTDOWN = {"esp_sync_timekeeping_timers", "vTaskSuspendAll"}
DRIVERS = {*SHUTDOWN, *IO_CLIENTS, *io.STARTUP, *CLIENTS, *BOOT, *xt.TASK_STACK, panel.MIXER, io.TASK, io.RECEIVER, io.WATCH, *io.ROOTS}


def shot_submission_depth(frames, paths):
    if (frames.keys() != SHOT_BINDINGS.keys() or
            any(type(n) is not int or n < 16 or n % 16 for n in frames.values())):
        raise ValueError("missing or invalid shot binding frames")
    prefix = max(frames[name] + (frames[SHOT_HELPER] if target == SHOT_HELPER else 0)
                 for name, target in SHOT_BINDINGS.items() if name != SHOT_HELPER)
    return prefix + paths["Platform " + SHOT_SUBMIT]["depth_bytes"]


def rom_costs():
    return {hex(pc): size for veneer, (_, body, size) in xt.ROM_LEAVES.items()
            for pc in (veneer, body)}


def verify_peaks(graph, known):
    for addr, node in sorted(graph.items(), key=lambda item: item[1]["peak_bytes"]):
        frame = node["frame_bytes"]
        extra = 32 if node["name"] == "s_i2c_start_end_command" else panel.row_limit(node["name"])
        if (type(frame) is not int or frame < 16 + extra or frame % 16
                or node["dynamic_bytes"] != extra or any(c not in known for c in node["callees"])):
            raise ValueError(f"unresolved platform frame at {addr}")
        peak = frame + max((known[c] for c in node["callees"]), default=0)
        if peak != node["peak_bytes"]:
            raise ValueError(f"incorrect platform peak at {addr}")
        known[addr] = peak


def socket_costs(data, limits):
    """One listener may drain pending TCP children. A pending child has
    no accept mailbox of its own. This is a conditional lwIP invariant,
    never a general bound on recursion or on indirect dispatch.
    """
    trace = data["socket_walk"]
    graph, cuts = trace["functions"], trace["cuts"]
    known = rom_costs()
    if (len(cuts) != len(io.SOCKET_CUTS) or {v["name"] for v in cuts.values()} != io.SOCKET_CUTS
            or cuts.keys() & known.keys() or graph.keys() & (known.keys() | cuts.keys())):
        raise ValueError("incorrect socket callback boundaries")
    for pc, node in cuts.items():
        frame = node["frame_bytes"]
        if type(frame) is not int or frame < 16 or frame % 16:
            raise ValueError("invalid socket callback frame")
        known[pc] = frame
    verify_peaks(graph, known)
    names = {node["name"]: pc for pc, node in (graph | cuts).items()}
    constructors = trace.get("netconn", {})
    if (set(constructors) != {"lwip_socket", "netconn_new_with_proto_and_callback",
                              "accept_function", "netconn_alloc", "event_callback"}
            or constructors["event_callback"] != names["event_callback"]
            or len(set(constructors.values())) != len(constructors)):
        raise ValueError("unverified socket callback constructors")
    expected_sites = {names[name]: hex(int(names[name], 16) + offset)
                      for name, (_, offset, _) in io.SOCKET_SLOTS.items()}
    if trace["dispatch"] != expected_sites:
        raise ValueError("unverified socket dispatch sites")
    paths = [(name, *chain, "vprintf") for name, chain in io.SOCKET_LOG.items()]
    paths.append((*io.RECEIVE_LOG, "vprintf"))
    paths.append(("esp_pbuf_free", "esp_netif_free_rx_buffer"))
    paths.extend((name, target) for name, (_, _, target) in io.SOCKET_SLOTS.items() if target)
    for path in paths:
        for caller, child in zip(path, path[1:]):
            if names[child] not in graph[names[caller]]["callees"]:
                raise ValueError(f"missing cleanup call from {caller} to {child}")
    drain = trace["recursive_edge"]
    if (drain != names[io.DRAIN] or graph[drain]["frame_bytes"] != 64
            or names["pbuf_free"] not in graph[drain]["callees"]
            or names["pbuf_free$part$0"] not in graph[names["pbuf_free"]]["callees"]):
        raise ValueError("unverified recursive socket drain")
    # A second drain can only extend paths passing through the first.
    nested = io.live_prefixes(graph, drain, graph[drain]["frame_bytes"])
    results = {}
    seen = set()
    for pc, root in data["receiver_boundaries"].items():
        name = root["name"]
        if any(graph[pc][key] != root[key] for key in ("name", "frame_bytes")):
            raise ValueError("inconsistent socket root")
        live = io.live_prefixes(graph, pc)
        seen.update(live)
        base = live[drain]
        peak = max(known[pc], base + graph[drain]["frame_bytes"] + known[drain])
        if peak > limits[name]:
            raise ValueError(f"{name} socket walk exceeds its limit")
        for child, prefix in nested.items():
            live[child] = max(live.get(child, 0), base + prefix)
        required = {node["name"]: limits[name] - live[addr]
                    for addr, node in cuts.items() if addr in live}
        callbacks = {graph[addr]["name"]: limits[name] - live[addr] - graph[addr]["frame_bytes"]
                     for addr in expected_sites if addr in live and
                     io.SOCKET_SLOTS[graph[addr]["name"]][2] != "event_callback"}
        expected = {"pbuf_free$part$0", "esp_netif_free_rx_buffer"}
        if required.keys() != io.SOCKET_CUTS or callbacks.keys() != expected or min(callbacks.values()) < 16:
            raise ValueError(f"incomplete socket callback paths from {name}")
        results[name] = {"peak_bytes": peak, "required_subtree_limits_bytes": required,
                         "required_callback_limits_bytes": callbacks}
    if graph.keys() - seen:
        raise ValueError("disconnected socket evidence")
    return results


def reset_cost(data):
    graph = data["hardware_reset"]
    known = rom_costs()
    if graph.keys() & known.keys():
        raise ValueError("overlapping hardware reset entries")
    verify_peaks(graph, known)
    root, = [pc for pc, node in graph.items() if node["name"] == "esp_restart_noos"]
    if not graph.keys() <= io.live_prefixes(graph, root).keys():
        raise ValueError("unreachable reset operations")
    names = {node["name"] for node in graph.values()}
    required = {"wdt_hal_init", "wdt_hal_config_stage", "xt_ints_off", "esp_ptr_external_ram",
                "esp_psram_check_ptr_addr", "Cache_Disable_ICache", "Cache_Disable_DCache",
                "esp_system_reset_modules_on_exit", "software_reset_cpu", "esp_cpu_stall",
                "esp_cpu_unstall", "rtc_clk_cpu_set_to_default_config", "coffee_panic_record_abort_context"}
    if missing := required - names:
        raise ValueError(f"missing reset targets {sorted(missing)}")
    # A different caller could pass port 3 to the ROM flush routine.
    # Require the sole edge through the range check in uart_tx_wait_idle.
    flush = {pc for pc, node in graph.items() if node["name"] == "uart_tx_flush"}
    callers = {pc for pc, node in graph.items() if flush.intersection(node["callees"])}
    if (flush != {"0x40048bf4"} or callers != {"0x4000069c"}
            or graph["0x4000069c"]["name"] != "uart_tx_wait_idle"):
        raise ValueError("unverified reset UART flush caller")
    frame, = [v["frame_bytes"] for v in data["storage_boundaries"].values()
              if v["name"] == "esp_restart"]
    return frame + known[root]


def wifi_costs(data):
    """Reconstruct the shutdown hook independently of guarded radio logging."""
    graph = data["wifi_stop"]
    known = rom_costs()
    bounds = data["storage_boundaries"]
    sink, = [pc for pc, entry in bounds.items() if entry["name"] == "vprintf"]
    frame, = [entry["frame_bytes"] for entry in bounds.values() if entry["name"] == "esp_restart"]
    known[sink] = bounds[sink]["frame_bytes"]
    if graph.keys() & known.keys():
        raise ValueError("overlapping Wi-Fi shutdown entry")
    verify_peaks(graph, known)
    root, = [pc for pc, node in graph.items() if node["name"] == "esp_wifi_stop"]
    entered = io.live_prefixes(graph, root, frame)
    recycler, = [pc for pc, node in graph.items() if node["name"] == "esf_buf_recycle"]
    release = io.live_prefixes(graph, recycler)
    targets = {graph[target]["name"] for target in graph[recycler]["callees"] if target in graph}
    if (targets != {"mutex_lock_wrapper", "mutex_unlock_wrapper", "free",
                    "esf_buf_recycle_default_handler"} or
            "0x400011e8" not in graph[recycler]["callees"] or sink not in release):
        raise ValueError("unverified Wi-Fi recycler targets")
    if not graph.keys() <= entered.keys() | release.keys() or sink not in entered:
        raise ValueError("unreachable Wi-Fi shutdown call or formatter")
    # Require both output choices and both logging callbacks. In particular
    # a receipt from the guarded startup walk cannot stand in for this one.
    names = {node["name"] for node in graph.values()}
    required = {*ble.radio.CONTEXTS, "ieee80211_ioctl", "pp_post", "wifi_log", "esp_log_writev",
                "esp_log_va", "vprintf_null", "reset_cs_thres", "read_hw_noisefloor"}
    if missing := required - names:
        raise ValueError(f"missing Wi-Fi shutdown operations {sorted(missing)}")
    for pc, node in graph.items():
        name = node["name"]
        shared = data["functions"].get(pc)
        if shared and (shared["frame_bytes"] != node["frame_bytes"] or shared["name"] != name or
                       not set(shared["callees"]) <= set(node["callees"])):
            raise ValueError(f"inconsistent Wi-Fi shutdown function at {pc}")
        children = {graph[target]["name"] for target in node["callees"] if target in graph}
        if name in {"coffee_wifi_log", "coffee_wifi_logv"} and "esp_log_writev" not in children:
            raise ValueError("missing unguarded Wi-Fi logger")
        if name == "esp_log_va" and (sink not in node["callees"] or "vprintf_null" not in children):
            raise ValueError("unverified Wi-Fi shutdown sinks")
    return frame + known[root], entered[sink]


def verify(rust):
    """Reconstruct driver peaks from the linked receipt and closed Rust roots."""
    data = rust["platform"]
    roots, graph = data["roots"], data["functions"]
    tasks = data["task_creations"]
    if data["complete_task_caps"] != xt.COMPLETE_TASK_CAPS or not xt.COMPLETE_TASK_CAPS.keys() <= xt.TASK_STACK.keys():
        raise ValueError("unexpected complete task stack limits")
    if {t: (v["bytes"], v["priority"]) for t, v in tasks.items()} != APPLICATION_TASKS:
        raise ValueError("unexpected linked application task allocation")
    known = dict(rust["rom_leaf_bytes"])
    known.update({hex(body): frame for _, body, frame in xt.ROM_LEAVES.values()})
    for addr, node in rust["functions"].items():
        if (node["name"] in rust["entry_peaks_bytes"]
                and node["name"] not in rust["retained_at_callback_bytes"]):
            known[addr] = node["peak_bytes"]
    boundaries = data.get("storage_boundaries", {})
    if len(boundaries) != len(io.OPEN) or {e["name"] for e in boundaries.values()} != io.OPEN:
        raise ValueError("unexpected storage interface set")
    sockets = data.get("receiver_boundaries", {})
    if len(sockets) != len(io.SOCKETS) or {e["name"] for e in sockets.values()} != io.SOCKETS:
        raise ValueError("unexpected receiver interface set")
    if sockets.keys() & boundaries.keys():
        raise ValueError("overlapping conditional entries")
    for pc, entry in (boundaries | sockets).items():
        frame = entry["frame_bytes"]
        if pc in known or pc in rust["functions"] or type(frame) is not int or frame < 16 or frame % 16:
            raise ValueError(f"unverified storage entry at {pc}")
        known[pc] = frame
    if set(roots) != DRIVERS or set(graph).intersection(known):
        raise ValueError("unexpected driver evidence")
    # Every Rust-to-native edge must survive the join. A closed Rust root
    # already has its separately verified bound. For open nodes, compare
    # exact frames and all successors across the two views of the ELF.
    for addr, rust_node in rust["functions"].items():
        imports = rust_node["platform_callees"]
        for target, name in imports.items():
            # The statement adapter calls SQLite directly. Only the exact
            # linked entry in the conditional storage walk can end that edge.
            node = graph.get(target) or boundaries.get(target, {})
            if node.get("name") != name or target in rust["functions"]:
                raise ValueError(f"missing platform call to {name}")
        dispatch = DISPATCH.get(rust_node["name"], set())
        if addr in graph or imports or dispatch:
            node = graph.get(addr, {})
            dynamic = {pc for pc in node.get("callees", []) if graph.get(pc, {}).get("name") in dispatch}
            if {graph[pc]["name"] for pc in dynamic} != dispatch:
                raise ValueError(f"incomplete driver dispatch at {addr}")
            if (node.get("name") != rust_node["name"]
                    or node["frame_bytes"] != rust_node["frame_bytes"]
                    or set(node["callees"]) != set(rust_node["callees"]) | imports.keys() | dynamic):
                raise ValueError(f"inconsistent shared graph at {addr}")
    verify_peaks(graph, known)
    depth, prefix = wifi_costs(data)
    limit = restart_limit(rust)
    terminal = reset_cost(data)
    if (terminal > limit or rust["selected_task_paths"].get("Restart hardware reset") != {
            "depth_bytes": terminal, "available_bytes": limit}):
        raise ValueError("unverified reset stack")
    if (depth > limit or rust["selected_task_paths"].get("Restart Wi-Fi stop") != {
            "depth_bytes": depth, "available_bytes": limit} or
            rust.get("required_shutdown_subtree_limits_bytes") != {"vprintf": limit - prefix}):
        raise ValueError("unverified Wi-Fi shutdown stack")
    for name, root in roots.items():
        addr = root["address"]
        path = rust["selected_task_paths"].get("Platform " + name)
        prefix = root["prefix_bytes"]
        if name in xt.TASK_STACK:
            available = xt.TASK_STACK[name] - rust["port_reserve_bytes"] - rust["irq_reserve_bytes"]
            if (not path or prefix != 0 or path["available_bytes"] != available
                    or path["depth_bytes"] > xt.COMPLETE_TASK_CAPS.get(name, available)
                    or tasks[name]["address"] != addr or tasks[name]["bytes"] != xt.TASK_STACK[name]
                    or rust["functions"].get(addr, {}).get("name") != name):
                raise ValueError(f"incorrect full task budget for {name}")
        elif name in io.STARTUP:
            available = io.MAIN_BYTES - rust["port_reserve_bytes"] - rust["irq_reserve_bytes"]
            frames = data["main_prefix"]
            if (not path or path["available_bytes"] != available
                    or set(frames) != {"main_task", "app_main"}
                    or any(type(n) is not int or n < 16 or n % 16 for n in frames.values())
                    or prefix != sum(frames.values())
                    or rust["functions"].get(addr, {}).get("name") != name):
                raise ValueError(f"incorrect startup budget for {name}")
            limits = io.requirements(data, available - prefix, name)
            if rust.get(f"required_{io.STARTUP[name]}_subtree_limits_bytes") != limits:
                raise ValueError(f"inconsistent {name} boundary limits")
        elif name in (io.RECEIVER, io.WATCH):
            available = tasks[name]["bytes"] - rust["port_reserve_bytes"] - rust["irq_reserve_bytes"]
            if (not path or prefix != 0 or path["available_bytes"] != available
                    or tasks[name]["address"] != addr
                    or rust["functions"].get(addr, {}).get("name") != name):
                raise ValueError(f"incorrect {name} application budget")
            limits = io.requirements(data, available, name)
            key = "receiver" if name == io.RECEIVER else "watch"
            if rust.get(f"required_{key}_subtree_limits_bytes") != limits:
                raise ValueError(f"inconsistent {name} boundary limits")
            if name == io.RECEIVER and socket_costs(data, limits) != data["socket_costs"]:
                raise ValueError("inconsistent socket callback limits")
        elif name == io.TASK:
            available = (tasks[name]["bytes"] - rust["port_reserve_bytes"]
                         - rust["irq_reserve_bytes"] - io.RESERVE)
            if (not path or prefix != 0 or path["available_bytes"] != available
                    or tasks[name]["address"] != addr
                    or rust["functions"].get(addr, {}).get("name") != name):
                raise ValueError("incorrect storage application budget")
            # Freeze the entire known prefix at the previous linked peak.
            # Continue to check the conditional callees separately below.
            if path["depth_bytes"] > 4224:
                raise ValueError("storage task exceeds its known prefix budget")
            limits = io.requirements(data, available)
            if rust.get("required_external_subtree_limits_bytes") != limits:
                raise ValueError("inconsistent storage boundary limits")
        elif name in SHUTDOWN:
            frame, = [v["frame_bytes"] for v in boundaries.values() if v["name"] == "esp_restart"]
            if not path or prefix != frame or path["available_bytes"] != restart_limit(rust):
                raise ValueError(f"unverified restart budget for {name}")
        elif name in CLIENTS | IO_CLIENTS:
            budget = PRODUCER_CAP if name in IO_CLIENTS else rust["internal_budget_bytes"]
            if (not path or prefix != 0 or path["available_bytes"] != budget
                    or rust["functions"].get(addr, {}).get("name") != name):
                raise ValueError(f"incorrect native client budget for {name}")
        elif name in io.ROOTS:
            if not path or prefix != 0 or path["available_bytes"] != io.FILE_CAP:
                raise ValueError(f"incorrect storage driver budget for {name}")
        elif name == panel.MIXER:
            available = panel.MIXER_STACK - rust["port_reserve_bytes"] - rust["irq_reserve_bytes"]
            if not path or prefix != 0 or path["available_bytes"] != available:
                raise ValueError("incorrect speaker task budget")
        elif prefix <= 0:
            raise ValueError(f"missing driver prefix for {name}")
        if (addr not in graph or graph[addr]["name"] != name or not path
                or path["depth_bytes"] != prefix + known[addr]):
            raise ValueError(f"incorrect driver budget at {name}")
    # A missing edge on a non-maximal branch can leave all peaks intact.
    # Reject orphaned nodes and require the complete recorder transaction
    # on the telemetry stack, including its queue and late-sample paths.
    def reachable(starts, stop=()):
        reached = set()
        pending = list(starts)
        while pending:
            pc = pending.pop()
            if pc in graph and pc not in reached and graph[pc]["name"] not in stop:
                reached.add(pc)
                pending.extend(graph[pc]["callees"])
        return reached

    if reachable(r["address"] for r in roots.values()) != graph.keys():
        raise ValueError("unreachable platform function")
    # The OTA deadline, startup and storage can log and restart. None can
    # consume a socket stack bound, and no complete task can use these cuts.
    restart = {pc for pc, entry in boundaries.items() if entry["name"] in io.RESTART}
    for allowed, entries in (({io.TASK}, boundaries.keys() - restart),
                             ({io.TASK, io.WATCH, *io.STARTUP}, restart), ({io.RECEIVER}, sockets)):
        other = reachable(r["address"] for k, r in roots.items() if k not in allowed)
        if any(target in entries for pc in other for target in graph[pc]["callees"]):
            raise ValueError(f"conditional entry escaped {sorted(allowed)}")
    # Both sink choices are real even when the null sink cannot change
    # the maximum. Require both in the offline graph as well.
    logs = [entry for entry in graph.values() if entry["name"] == "esp_log"]
    if len(logs) != 1 or {graph.get(pc, boundaries.get(pc, {})).get("name")
                          for pc in logs[0]["callees"]} != {
            "esp_log_is_tag_loggable", "vprintf_null", "vprintf"}:
        raise ValueError("missing IDF log dispatch")
    # The unbuffered formatter reserve reuses the full stream-lock graph.
    # A conditional callback inside that lock would invalidate the sum.
    locks = [pc for pc, node in graph.items() if node["name"] == "__retarget_lock_acquire_recursive"]
    if len(locks) != 1 or any(target in boundaries or target in sockets
                              for pc in reachable(locks) for target in graph[pc]["callees"]):
        raise ValueError("incomplete formatter lock graph")
    # The producer copies into a preallocated row. Boot owns all PSRAM
    # acquisition and rollback. Neither path may reach the filesystem.
    for name, required in (
            (PREPARE_ROWS, {"coffee_slot_lock", "coffee_slot_alloc", "coffee_slot_free"}),
            (ROLLBACK_ROWS, {"coffee_slot_lock", "coffee_slot_free"}),
            ("coffee_data_plane_resource_submit", {"coffee_slot_lock"}),
            ("coffee_data_plane_flow_debug_capture_status", {"coffee_slot_lock"}),
            ("coffee_data_plane_control_owner_wait", {"coffee_wake_ready", "coffee_wake_take"}),
            ("coffee_data_plane_control_owner_wake", {"coffee_wake_ready", "coffee_wake_give"}),
            ("coffee_data_plane_control_owner_wake_ui", {"coffee_wake_ready", "coffee_wake_give"}),
            ("coffee_data_plane_control_owner_wake_for_scale",
             {"coffee_wake_phase", "coffee_wake_ready", "coffee_wake_give"}),
            ("coffee_data_plane_status", {"coffee_history_lock", "coffee_slot_lock", "coffee_slot_clock",
                                         "coffee_status_shots", "coffee_status_telemetry", "coffee_status_copy_locked"}),
            ("coffee_data_plane_log_files", {"coffee_slot_lock"}),
            ("coffee_data_plane_storage_failure_diagnostics", {"coffee_slot_lock"}),
            (REPORT_ERROR, {"coffee_slot_lock"}),
            ("coffee_data_plane_request_log_range", {
                "coffee_log_available", "coffee_slot_lock", "coffee_slot_free", "coffee_log_send"})):
        callers = reachable([roots[name]["address"]])
        imports = {target for pc in callers if pc in rust["functions"]
                   for target in rust["functions"][pc]["platform_callees"].values()}
        if imports != required or {graph[pc]["name"] for pc in callers} & io.FILES:
            raise ValueError(f"unverified client calls from {name}: {sorted(imports)}")
    for op, driver in (("wait", "xQueueSemaphoreTake"), ("wake", "xQueueGenericSend"),
                       ("wake_ui", "xQueueGenericSend"), ("wake_for_scale", "xQueueGenericSend")):
        entry = "coffee_data_plane_control_owner_" + op
        calls = reachable([roots[entry]["address"]])
        if driver not in {graph[pc]["name"] for pc in calls}:
            raise ValueError(f"unverified {entry} semaphore operation")
    paths = rust["selected_task_paths"]
    frames = data["capture_boot_frames"]
    if (set(frames) != {"mp_task", "coffee_machine_boot"} or
            any(type(n) is not int or n < 16 or n % 16 for n in frames.values())):
        raise ValueError("unverified cold boot callers")
    budget = 16384 - rust["port_reserve_bytes"] - rust["irq_reserve_bytes"]
    boot = roots["coffee_uart_boot"]["address"]
    caller = rust["functions"][boot]
    board = caller["platform_callees"]
    restore = roots["coffee_history_restore"]["address"]
    if (caller["name"] != "coffee_uart_boot" or restore not in caller["callees"]
            or set(board.values()) != xt.UART_BOOT_IO
            or any(board.get(roots[name]["address"]) != name for name in BOOT_IO)):
        raise ValueError("unverified UART startup calls")
    prefix = sum(frames.values())
    retained = prefix + caller["frame_bytes"]
    for name in BOOT:
        if (roots[name]["prefix_bytes"] != (prefix if name == "coffee_uart_boot" else retained)
                or paths["Platform " + name]["available_bytes"] != budget):
            raise ValueError(f"unverified UART boot budget at {name}")
    if paths.get("Cold boot capture restore") != {
            "depth_bytes": retained + known[restore], "available_bytes": budget}:
        raise ValueError("unverified cold boot capture restore")
    # Require the actual claim, release and launch even if a different
    # branch dominates the peak. The mask check is a closed Rust leaf.
    for name, target in zip(BOOT_IO, ("coffee_machine_uart_reserve_native",
                                     "coffee_machine_uart_release_native",
                                     "xTaskCreatePinnedToCoreWithCaps"), strict=True):
        branch = reachable([roots[name]["address"]])
        if target not in {graph[pc]["name"] for pc in branch}:
            raise ValueError(f"missing UART boot call to {target}")
        if name == "coffee_uart_claim" and not any(
                rust["functions"].get(child, {}).get("name") == "coffee_owner_claim_mask"
                for pc in branch for child in graph[pc]["callees"]):
            raise ValueError("unverified UART ownership check")
    bindings = data.get("uart_binding_frames", {})
    if bindings.keys() != UART_BINDINGS.keys():
        raise ValueError("incomplete UART binding coverage")
    for caller, (label, target) in UART_BINDINGS.items():
        size = bindings[caller]
        if (type(size) is not int or size < 16 or size % 16 or
                paths.get(label) != {
                    "depth_bytes": size + paths["Platform " + target]["depth_bytes"],
                    "available_bytes": PRODUCER_CAP}):
            raise ValueError(f"unverified {label} depth")
    peak = shot_submission_depth(data["shot_binding_frames"], paths)
    if paths.get("Workspace shot submission") != {
            "depth_bytes": peak, "available_bytes": PRODUCER_CAP}:
        raise ValueError("unverified workspace shot submission depth")
    submit = reachable([roots[SHOT_SUBMIT]["address"]])
    required = {"coffee_query_available", "coffee_query_send", "xQueueGenericSend",
                "coffee_slot_lock", "coffee_slot_clock", "coffee_slot_free"}
    effects = {graph[pc]["name"] for pc in submit}
    if missing := required - effects:
        raise ValueError(f"unverified shot submission operations: {sorted(missing)}")
    if effects & {"coffee_db_query", "coffee_slot_alloc"}:
        raise ValueError("shot submission bypasses the storage worker")
    for name in HISTORY | FLOW:
        route = reachable([roots[name]["address"]])
        calls = {graph[pc]["name"] for pc in route}
        allocator = "coffee_history" if name in HISTORY else "coffee_capture"
        lock = "coffee_history_lock" if name in HISTORY else "coffee_slot_lock"
        required = {"coffee_capture_read_pref", lock, allocator + "_allocate", allocator + "_free",
                    "heap_caps_calloc", "heap_caps_free", "nvs_get_u8", "nvs_close"}
        writes = {"coffee_capture_write_pref", "nvs_set_u8", "nvs_commit"}
        if name in {"coffee_history_set", "coffee_flow_set"}:
            required |= writes
        elif calls & writes:
            raise ValueError(f"capture read can write settings from {name}")
        if missing := required - calls:
            raise ValueError(f"missing capture setting path from {name} to {sorted(missing)}")
    # Both workspace calls run synchronously on the binding's stack.
    # Require start, failed installation cleanup, revocation and drain.
    for name, actions in (
            ("coffee_machine_attach", {"coffee_workspace_profile", "coffee_brew_tick",
             "coffee_data_plane_stop_input_run_begin", "coffee_data_plane_start", "coffee::brew::runtime::mail::start", "coffee_brew_launch_io",
             PREPARE_ROWS, ROLLBACK_ROWS, REPORT_ERROR, "coffee_layout_open",
             "coffee_data_plane_display_ui_error", *xt.START_IO, "coffee_data_plane_pump_strength_startup_notify",
             "coffee_capture_read_pref", "xTaskCreatePinnedToCore"}),
            ("coffee_machine_detach", {"coffee::brew::runtime::mail::revoke",
             "coffee::brew::runtime::mail::command", "coffee_brew_has_task", "coffee_brew_try_lock",
             "coffee_brew_unlock", "coffee_brew_pause", "coffee_signal_settle", "coffee_signal_take",
             "coffee_signal_give", "coffee_workspace_ledger", "coffee_data_plane_release_pump_control"})):
        callers = reachable([roots[name]["address"]])
        required = actions | {"coffee_uart_lock_state", "coffee_workspace_booted",
                              "coffee_workspace_bind", "coffee_data_plane_stop_input_run_invalidate"}
        if missing := required - {graph[pc]["name"] for pc in callers}:
            raise ValueError(f"missing workspace calls from {name}: {sorted(missing)}")
    for entry, required in (
            ("coffee_uart_copy_current_stop_input",
             {"coffee_uart_lock_state", "coffee_data_plane_stop_input_snapshot"}),
            ("coffee_uart_stop_workers",
             {"coffee_uart_lock_state", "coffee_data_plane_stop_input_run_invalidate",
              "coffee_signal_take", "coffee_signal_give", "coffee::brew::runtime::mail::revoke",
              "coffee_workspace_ledger", "coffee_uart_wake_stop"})):
        callers = reachable([roots[entry]["address"]])
        if missing := required - {graph[pc]["name"] for pc in callers}:
            raise ValueError(f"missing UART lifecycle calls from {entry}: {sorted(missing)}")
    submit = reachable([roots["coffee_command_submit"]["address"]])
    effects = {graph[pc]["name"] for pc in submit}
    effects.update(rust["functions"][target]["name"] for pc in submit
                   for target in graph[pc]["callees"] if target in rust["functions"])
    if missing := {"coffee_uart_command_io", "xQueueGenericSend",
                   "coffee_data_plane_pump_strength_startup_notify",
                   "coffee_control_publish_routes", "coffee_uart_lock_state"} - effects:
        raise ValueError(f"missing UART command submission effects: {sorted(missing)}")
    for name in xt.PRODUCERS:
        producer = reachable([roots[name]["address"]])
        required = {"coffee_queue_available", "coffee_queue_send", "xQueueGenericSend",
                    "coffee_slot_lock", "coffee_slot_free"}
        if "_receive_" in name and not name.endswith("_stream"):
            required.update({"coffee_queue_pause", "coffee_slot_clock", "vTaskDelay"})
        elif "_ota_poc_" not in name or name.endswith("_stream"):
            required.update({"coffee_uart_activity_locked", "coffee_slot_clock"})
        effects = {graph[pc]["name"] for pc in producer}
        effects.update(rust["functions"][target]["name"] for pc in producer
                       for target in graph[pc]["callees"] if target in rust["functions"])
        if effects & {"coffee_slot_main", "coffee_slot_alloc", "coffee_slot_release_id"}:
            raise ValueError(f"{name} bypasses the storage worker")
        if missing := required - effects:
            raise ValueError(f"missing update producer paths from {name} to {sorted(missing)}")
    startup = reachable([roots[io.START]["address"]])
    if not {"coffee_watch_clock", "coffee_watch_running", "coffee_watch_spawn",
            "coffee_watch_refused"} <= {graph[pc]["name"] for pc in startup}:
        raise ValueError("missing pending image startup paths")
    trial = reachable([roots[io.TRIAL]["address"]])
    if not {"coffee_watch_running", "coffee_watch_release", "coffee_watch_announce",
            "coffee_panic_record_set_candidate_trial", "nvs_get_blob", "coffee_watch_wait", "vTaskDelay"
            } <= {graph[pc]["name"] for pc in trial}:
        raise ValueError("missing trial admission or hold path")
    watch = reachable([roots[io.WATCH]["address"]])
    if not {"coffee_watch_clock", "coffee_watch_wait", "coffee_watch_delete", "coffee_watch_expired",
            "coffee_panic_record_boot_timeout", "esp_ota_get_state_partition",
            "vTaskDelete"} <= {graph[pc]["name"] for pc in watch}:
        raise ValueError("missing candidate health paths")
    receiver = reachable([roots[io.RECEIVER]["address"]])
    if not {"coffee_net_receive", "coffee_net_send", "coffee_net_select",
            "coffee_net_read", "coffee_net_park", "xQueueReceive", "vTaskSuspend"
            } <= {graph[pc]["name"] for pc in receiver}:
        raise ValueError("missing receiver handoff")
    sqlite.verify_scalars(rust, reachable)
    callbacks = reachable([roots[io.TASK]["address"]])
    destinations = {target for pc in callbacks for target in graph[pc]["callees"]}
    linked = {graph.get(pc, rust["functions"].get(pc, {})).get("name") for pc in destinations}
    required = {sqlite.STORE + "close", "coffee_db_apply", "coffee_sql_revoke",
                "sqlite3_vfs_register", "coffee_db_start", "coffee_debug_store",
                "coffee_sqlite_vfs_error_scope_begin", "coffee_sqlite_vfs_error_scope_end",
                "sqlite3_config", "sqlite3_extended_errcode", "sqlite3_log",
                "sqlite3_initialize", "sqlite3_shutdown", "sqlite3_db_config",
                "sqlite3Initialize", "pcache1Init", "pcache1Shutdown",
                "sqlite3MemInit", "memsys5Init", "sqlite3MemShutdown", "memsys5Shutdown",
                "sqlite3BeginBenignMalloc", "sqlite3EndBenignMalloc",
                "coffee_db_fit_begin", "coffee_db_fit_next",
                "coffee_db_query", "coffee_net_spawn",
                "coffee_net_delete_task", "coffee_net_alloc", "coffee_net_free",
                "coffee_net_queue", "coffee_net_delete_queue",
                io.CYCLE, "coffee_storage_take", "coffee_storage_deliver",
                "coffee_storage_parts", "coffee_storage_receive", "coffee_storage_depth",
                io.HEALTH + "operation", io.LOG_WRITER + "flush", io.HEALTH + "sample",
                "coffee_storage_wait", "coffee_brew_enter", "coffee_brew_leave",
                "coffee_storage_history", io.HEALTH + "database",
                "coffee::storage::failures::database", "coffee_sqlite_vfs_copy_last_error",
                "coffee_storage_read", "coffee_data_plane_control_owner_wake_ui",
                "coffee_receive_execute", "coffee_update_mount",
                "<coffee::ota::media::Active>::commit",
                "coffee::ota::media::load", "coffee_panic_record_set_candidate",
                "coffee_slot_select_recovery",
                "esp_ota_set_boot_partition", "esp_ota_mark_app_valid_cancel_rollback"}
    if missing := (required | sqlite.SCALARS | sqlite.BINDINGS) - linked:
        raise ValueError(f"missing storage application paths to {sorted(missing)}")
    # Check each publisher separately. The clock, lock and UI all
    # occur elsewhere in the storage loop as well.
    for action, drivers in (
            ("sample", {"coffee_slot_lock", "coffee_storage_stack_free", "coffee_storage_warning"}),
            ("database", {"coffee_slot_lock", "coffee_data_plane_control_owner_wake_ui"}),
            ("error", {"coffee_slot_lock"}), ("operation", {"coffee_slot_lock"})):
        entry, = (pc for pc in callbacks if graph[pc]["name"] == io.HEALTH + action)
        if missing := drivers - {graph[pc]["name"] for pc in reachable([entry])}:
            raise ValueError(f"unverified {action} status operations: {sorted(missing)}")
    # Failure records have their own SD probe. A successful mount or a
    # diagnostic read cannot stand in for the writer's queue snapshot.
    for kind in ("database", "capture"):
        failure, = (pc for pc in callbacks
                    if graph[pc]["name"] == "coffee::storage::failures::" + kind)
        observed = {graph[pc]["name"] for pc in reachable([failure])}
        required = {"coffee_slot_lock", "coffee_slot_clock", "coffee_failure_shots",
                    "coffee::transport::capture::history::snapshot", "coffee_history_lock", "coffee_failure_volume",
                    "esp_vfs_fat_info"}
        if kind == "database":
            required.update({"sqlite3_extended_errcode", "coffee_sqlite_vfs_copy_last_error"})
        if missing := required - observed:
            raise ValueError(f"unverified {kind} failure path to {sorted(missing)}")
    # Verify both cold and retry callers, and require the FAT probe,
    # unwind, catalog, update and database work below the mount itself.
    task = roots[io.TASK]["address"]
    cycle, = (pc for pc in callbacks if graph[pc]["name"] == io.CYCLE)
    mount, = (pc for pc in callbacks if graph[pc]["name"] == io.WORKSPACE + "mount")
    for caller in (task, cycle):
        if mount not in graph[caller]["callees"]:
            raise ValueError("missing storage mount edge")
    drain, = (pc for pc in callbacks if graph[pc]["name"] == io.RESOURCE + "drain")
    if drain not in graph[cycle]["callees"]:
        raise ValueError("unverified resource history cycle")
    history = {graph[pc]["name"] for pc in reachable([drain])}
    required = io.RESOURCE_IO | {"stat", "remove", "fseek", "fopen", io.REFRESH,
                                 "coffee_slot_lock", io.HEALTH + "operation", "coffee_brew_tick"}
    if missing := required - history:
        raise ValueError(f"unverified resource history operations: {sorted(missing)}")
    for operation, imports in (
            ("capture", {io.CAPTURE_JSON, "coffee_file_write", "coffee_slot_lock",
                         "<coffee::identity::Identity>::log",
                         "coffee::storage::failures::capture", "coffee::transport::capture::history::pop",
                         "coffee_history_lock"}),
            ("range", {"coffee_log_receive", "coffee_file_read", "coffee_file_seek",
                       "coffee_slot_alloc", "coffee_slot_free", "fsync"})):
        entry, = (pc for pc in callbacks if graph[pc]["name"] == io.LOG_WRITER + operation)
        if entry not in graph[cycle]["callees"]:
            raise ValueError(f"unverified storage cycle to {operation}")
        # Pure Rust metadata copies can be leaves in the platform walk.
        # Check the Rust destinations of this writer as well.
        descendants = reachable([entry])
        operations = {graph[pc]["name"] for pc in descendants}
        operations.update(rust["functions"][child]["name"] for pc in descendants
                          for child in graph[pc]["callees"] if child in rust["functions"])
        required = imports | {io.REFRESH, "coffee_file_size", "coffee_file_open",
                              "coffee_dir_open", "coffee_dir_entry", "coffee_dir_close"}
        if missing := required - operations:
            raise ValueError(f"unverified log {operation} operations: {sorted(missing)}")
    # The slot sync helper may be folded into the adapter. Require all
    # three linked calls below the actual entry, even when it is inlined.
    sync, = (pc for pc in callbacks if graph[pc]["name"] == "coffee_slot_sync")
    if not {"fflush", "fileno", "fsync"} <= {graph[pc]["name"] for pc in reachable([sync])}:
        raise ValueError("unverified slot sync operations")
    volume = reachable([mount])
    media = {graph[pc]["name"] for pc in volume}
    required = io.SD_ADAPTERS | {io.HEALTH + "error", io.REFRESH, io.LOG_WRITER + "open_current",
        "coffee_file_remove", "coffee_file_exists", "coffee_db_start", "coffee_update_mount",
        "esp_vfs_fat_info", "spi_bus_initialize", "esp_vfs_fat_sdspi_mount"}
    if missing := required - media:
        raise ValueError(f"unverified mount operations: {sorted(missing)}")
    start = reachable(pc for pc in callbacks if graph[pc]["name"] == "coffee_db_start")
    boot = {graph.get(t, rust["functions"].get(t, {})).get("name")
            for pc in start for t in graph[pc]["callees"]}
    required = {sqlite.OPEN, sqlite.STORE + "close", "coffee_slot_lock",
                "coffee_storage_directory", "coffee_startup_diagnostics_checkpoint",
                io.HEALTH + "database", "coffee_storage_detail", "coffee_brew_tick",
                "coffee::pump::state::select_recipe"}
    if missing := required - boot:
        raise ValueError(f"unverified database startup operations: {sorted(missing)}")
    fit = reachable(pc for pc in callbacks if graph[pc]["name"] == "coffee_db_fit_next")
    if not {"coffee_slot_lock", "coffee_storage_detail"} <= {graph[pc]["name"] for pc in fit}:
        raise ValueError("unverified thermal calibration publication")
    query = reachable(pc for pc in callbacks if graph[pc]["name"] == "coffee_db_query")
    effects = {graph.get(t, rust["functions"].get(t, {})).get("name")
               for pc in query for t in graph[pc]["callees"]}
    required = {"coffee_slot_lock", "coffee_slot_alloc", "coffee_slot_free", "coffee_slot_clock",
                "coffee_storage_detail", io.HEALTH + "database", "coffee::pump::state::select_recipe",
                "coffee_data_plane_control_owner_wake_ui"}
    if missing := required - effects:
        raise ValueError(f"unverified query operations: {sorted(missing)}")
    # Check cold startup and every remount independently of activation.
    # A missing SD read must fail even if another task can still read it.
    mounted = reachable(pc for pc in callbacks if graph[pc]["name"] == "coffee_update_mount")
    effects_at_mount = {graph.get(t, rust["functions"].get(t, {})).get("name")
                        for pc in mounted for t in graph[pc]["callees"]}
    required = {"coffee::ota::usb::nvs::load", "coffee::ota::usb::nvs::diagnostics",
                *xt.NVS_READ, "nvs_get_u64",
                "coffee_stage_directory", *xt.JOURNAL_READ, "coffee::ota::media::load",
                "coffee::ota::record::select", "coffee::ota::media::read", "fread"}
    if missing := required - effects_at_mount:
        raise ValueError(f"missing update mount paths to {sorted(missing)}")
    if effects_at_mount & {"coffee_db_start", "sqlite3_open_v2", *xt.JOURNAL_WRITE,
                           *(xt.NVS_WRITE - xt.NVS_READ)}:
        raise ValueError("update mount holds journal or NVS frames over storage writes")
    # Check every storage-worker driver from its production caller, even
    # when the remaining journal code also uses the same IDF operation.
    workers = [pc for pc in callbacks if graph[pc]["name"] == "coffee_receive_execute"]
    if len(workers) != 1:
        raise ValueError("unverified USB storage worker")
    # Require the production consumer in the Rust storage cycle. The
    # network queues also use xQueueReceive, so trace this loan separately.
    (execute,) = workers
    if execute not in graph[cycle]["callees"]:
        raise ValueError("update worker detached from the storage cycle")
    (take,) = (pc for pc in graph[execute]["callees"]
               if graph.get(pc, {}).get("name") == "coffee_queue_take")
    if not any(graph[pc]["name"] == "xQueueReceive" for pc in reachable([take])):
        raise ValueError("update worker detached from the update queue")
    worker = reachable(workers)
    operations = {graph[pc]["name"] for pc in worker}
    operations.update(boundaries[target]["name"] for pc in worker
                      for target in graph[pc]["callees"] if target in boundaries)
    required = {*xt.SLOT_DRIVERS, "esp_partition_read", "esp_ota_set_boot_partition",
                "esp_restart", "esp_ota_mark_app_valid_cancel_rollback",
                "coffee::ota::usb::nvs::persist", "coffee::ota::usb::nvs::measure",
                *xt.NVS_WRITE, "fopen", "fwrite", "fclose",
                "fsync", "rename", "stat", "mkdir", "mbedtls_sha256_update", "mbedtls_sha256_finish",
                "coffee_net_spawn", "coffee_net_delete_task", "coffee_net_free"}
    if missing := required - operations:
        raise ValueError(f"missing USB storage operations {sorted(missing)}")
    # The same bounded read now supplies both candidate checks. Require
    # their production paths from the readback pass, independently of
    # the hash and scanner used on the live network stream.
    readers = [pc for pc in worker if graph[pc]["name"] == "coffee::ota::readback::digest"]
    required = {"coffee_stage_reader", "coffee_stage_read", "fread",
                "mbedtls_sha256_update", "mbedtls_sha256_finish",
                "<coffee::ota::identity::Scanner>::feed", "coffee_slot_close"}
    inspected = {graph.get(t, rust["functions"].get(t, {})).get("name")
                 for pc in reachable(readers) for t in graph[pc]["callees"]}
    if missing := required - inspected:
        raise ValueError(f"missing update readback paths to {sorted(missing)}")
    # Confirming a pending main image must reach a fresh journal and
    # boot mark, with no route through SD image hashing. Activation must
    # independently reach backup copy, re-read and selection.
    def effects(name):
        entries = [pc for pc in worker if graph[pc]["name"] == name]
        # A closed Rust entry ends the platform walk, but its edge and
        # independently checked subtree still belong to this operation.
        return {graph.get(t, rust["functions"].get(t, {})).get("name")
                for pc in reachable(entries) for t in graph[pc]["callees"]}
    healthy = effects("coffee::ota::journal::healthy")
    journal = {*xt.JOURNAL_READ, *xt.JOURNAL_WRITE, "coffee_stage_state",
               "coffee_ota_untracked_boot_decision",
               "coffee::ota::media::load", "<coffee::ota::media::Active>::commit"}
    if (not journal | {"coffee_slot_mark_valid", "coffee_stage_metrics", "<coffee::ota::media::Diagnostic>::describe"} <= healthy
            or healthy & {"coffee_stage_reader", "coffee_slot_hash_begin", "coffee_slot_read"}):
        raise ValueError("unverified confirmation path")
    preparation = effects("coffee::ota::activation::activate")
    if not journal | {"coffee_stage_verify", "coffee_slot_read", "coffee_slot_write",
                      "coffee_stage_rename", "coffee_slot_select_recovery",
                      "coffee_stage_reader", "coffee_uart_activity_locked"} <= preparation:
        raise ValueError("unverified activation path")
    deletion = [pc for pc in worker if graph[pc]["name"] == "coffee_net_delete_task"]
    required = {"vTaskDeleteWithCaps", "prvTaskDeleteWithCaps", "vTaskDelete",
                ble.radio.DELETE, ble.radio.CLEANUP, *ble.radio.DESTRUCTORS,
                "__wrap__Unwind_DeleteException", "_xt_coproc_release", "_reclaim_reent",
                "vQueueDelete", "heap_caps_free", "xTaskGetStaticBuffers"}
    if missing := required - {graph[pc]["name"] for pc in reachable(deletion)}:
        raise ValueError(f"missing receiver cleanup paths to {sorted(missing)}")
    storage = reachable(roots[k]["address"] for k in io.ROOTS)
    required = {"sdspi_host_do_transaction", "vfs_fat_read", "vfs_fat_write", "vfs_fat_fsync",
                "nvs_commit", "esp_sha_dma", "spi_bus_add_device", "spi_device_polling_end"}
    if missing := required - {graph[pc]["name"] for pc in storage}:
        raise ValueError(f"missing storage driver paths to {sorted(missing)}")
    brew = reachable([roots["coffee_brew_task"]["address"]])
    required = {"coffee_signal_take", "coffee_signal_give", "coffee_signal_begin",
                "coffee_signal_settle", "coffee_signal_end", "coffee_record_random",
                "coffee_record_send", "coffee_brew_enter", "coffee_brew_leave"}
    if missing := required - {graph[pc]["name"] for pc in brew}:
        raise ValueError(f"missing brew delivery or UART ownership paths to {sorted(missing)}")
    pump = reachable([roots["coffee_pump_task"]["address"]])
    # The prime predicate is a closed Rust entry. Its call terminates the
    # platform walk, so check the edge and the guard on its caller's path.
    prime = {pc for pc in pump for target in graph[pc]["callees"]
             if rust["functions"].get(target, {}).get("name") == "coffee_brew_startup_prime_safe"}
    guarded = {graph[pc]["name"] for pc in reachable(prime)}
    if not {"coffee_brew_enter", "coffee_brew_leave"} <= guarded:
        raise ValueError("unverified pump priming path")
    required = {*PUMP_CALLBACKS, "i2c_master_transmit", "i2c_master_transmit_receive",
                "i2c_master_receive", "i2c_del_master_bus", "uart_driver_delete", "nvs_commit"}
    if missing := required - {graph[pc]["name"] for pc in pump}:
        raise ValueError(f"missing pump owner calls to {sorted(missing)}")
    inputs = reachable([roots["coffee_touch_task"]["address"]])
    required = {"coffee_touch_service", touch.TOUCH_UPDATE, touch.PANEL_READ, touch.TOUCH_READ,
                "vPortYield", "vTaskSwitchContext", "coffee_startup_diagnostics_worker"}
    if missing := required - {graph[pc]["name"] for pc in inputs}:
        raise ValueError(f"missing touch paths to {sorted(missing)}")
    # The touch worker reads the acknowledgement after releasing its
    # timer wait. Both rotation entries are direct, bounded Rust leaves.
    touch_calls = {child for pc in inputs if graph[pc]["name"] == "coffee_touch_service"
                   for child in graph[pc]["callees"]}
    for name in ("coffee_touch_store_locked", "coffee_rotation_poll_locked"):
        if not any(pc in touch_calls and fn["name"] == name for pc, fn in rust["functions"].items()):
            raise ValueError(f"missing touch call to {name}")
    manager = reachable([roots["coffee_scale_task"]["address"]])
    required = {*RADIO_CALLBACKS, "coffee_scale_pipeline_enter", "coffee_scale_pipeline_leave", "coffee_scale_enqueue_tare_locked", "coffee_scale_lifecycle_enter", "coffee_scale_service", "coffee_scale_startup", "ble_gap_disc", "ble_gap_connect", "ble_gap_terminate",
                "ble_gattc_write_flat", "ble_hs_hci_cmd_tx", "npl_freertos_sem_pend",
                "xQueueReceive", "coffee_data_plane_scale_event"}
    if missing := required - {graph[pc]["name"] for pc in manager}:
        raise ValueError(f"missing scale manager paths to {sorted(missing)}")
    publish = [pc for pc in manager if graph[pc]["name"] == "coffee::scale::publication::publish"]
    if len(publish) != 1 or "coffee_scale_tare_enter" not in {graph[pc]["name"] for pc in manager}:
        raise ValueError("unverified scale sample or tare observation")
    required = {"coffee_scale_lifecycle_enter", "coffee_scale_leave", "coffee_wake_ready", "coffee_wake_phase",
                "coffee_wake_give", "coffee_data_plane_control_owner_wake_for_scale"}
    if missing := required - {graph[pc]["name"] for pc in reachable(publish)}:
        raise ValueError(f"missing scale publication calls to {sorted(missing)}")
    # Each sensor must reach the production queue handoff from its own
    # producer. A different call to the shared queue cannot cover this edge.
    for sensor, owner in (("pressure", pump), ("scale", manager)):
        name = f"coffee_data_plane_{sensor}_event"
        entries = [pc for pc in owner if graph[pc]["name"] == name]
        if len(entries) != 1 or entries[0] not in rust["functions"]:
            raise ValueError(f"unverified {sensor} producer")
        send = f"coffee_sensor_send_{sensor}"
        drivers = {send, "coffee_slot_lock"}
        if sensor == "scale":
            drivers.update({"coffee_wake_phase", "coffee_wake_ready", "coffee_wake_give"})
            if roots["coffee_data_plane_control_owner_wake_for_scale"]["address"] not in reachable(entries):
                raise ValueError("missing scale wake after sensor admission")
        calls = reachable(entries)
        imports = {driver for pc in calls if pc in rust["functions"]
                   for driver in rust["functions"][pc]["platform_callees"].values()}
        if imports != drivers:
            raise ValueError(f"unverified {sensor} handoff drivers: {sorted(imports)}")
        ports = [pc for pc in calls if graph[pc]["name"] == send]
        if len(ports) != 1 or "xQueueGenericSend" not in {graph[pc]["name"] for pc in reachable(ports)}:
            raise ValueError(f"missing {sensor} queue send")
    required = {*ble.GATT, *ble.CONTROLLER, "ble_hs_hci_acl_tx_now", "ble_gattc_exchange_mtu",
                "ble_att_tx", "ble_transport_acl_put", "npl_freertos_mutex_pend", "ets_printf",
                "nimble_port_init", "ble_hs_init", "esp_bt_controller_init", "esp_bt_controller_enable",
                "esp_phy_load_cal_and_init", "btdm_controller_deinit_internal",
                "vPortTCBPreDeleteHook", "_xt_coproc_release", "_reclaim_reent", "esp_cleanup_r",
                "esp_wifi_internal_on_coex_start", "ieee80211_ioctl", "coffee_radio_starting_here",
                "coffee_wifi_logv", "coffee_wifi_log", *PHY_SWITCHES}
    if missing := required - {graph[pc]["name"] for pc in manager}:
        raise ValueError(f"missing Bluetooth paths to {sorted(missing)}")
    for entry, required in xt.DISPLAY_LAYOUT.items():
        calls = reachable([roots[entry]["address"]])
        if {graph[pc]["name"] for pc in calls} & xt.DISPLAY_LAYOUT_IO != required:
            raise ValueError(f"unverified display layout operations for {entry}")
    for entry in xt.DISPLAY_CAPTURE:
        calls = reachable([roots[entry]["address"]])
        required = {"coffee_display_capture_runtime", "coffee_display_capture_lock",
                    "coffee_display_capture_unlock"}
        if entry.endswith("_request"):
            required.add("coffee_display_geometry_snapshot")
        if {graph[pc]["name"] for pc in calls} & xt.DISPLAY_CAPTURE_IO != required:
            raise ValueError(f"unverified display capture operations for {entry}")
    display = reachable([roots["coffee_display_task"]["address"]])
    destinations = {target for pc in display for target in graph[pc]["callees"]}
    linked = {graph.get(pc, rust["functions"].get(pc, {})).get("name") for pc in destinations}
    required = {"coffee_layout_snapshot", "coffee_layout_invalidate_locked",
                "coffee_layout_lock", "coffee_layout_unlock",
                "coffee::display::capture_adapter::activate", "coffee::display::capture_adapter::present",
                "coffee::display::capture_adapter::rotate", "coffee_display_capture_service",
                "coffee_data_plane_control_owner_wake_ui",
                "coffee_display_capture_clock", "coffee_display_capture_alloc",
                "coffee_display_capture_rgb", "coffee_display_geometry_snapshot",
                panel.OPEN, "coffee_panel_abort", "coffee_panel_service", "coffee_display_wifi", "esp_wifi_sta_get_ap_info",
                "coffee_panel_sound_locked", "coffee_slot_lock", "coffee_slot_clock",
                "coffee_display_capture_lock", "coffee_display_capture_unlock",
                "coffee::display::rotation_adapter::open", "coffee_rotation_read_locked",
                "coffee_rotation_begin_locked", "coffee_rotation_complete_locked",
                "coffee_display_querying_here", "coffee_display_utc", "coffee_display_next",
                "coffee_display_model_init", "coffee_display_wall",
                "coffee_display_recipes_locked", "coffee_display_refresh", "coffee_data_plane_snapshot",
                "coffee_data_plane_brew_runtime_snapshot", "coffee_brew_runtime_status",
                "coffee_data_plane_pump_strength_status", "coffee_data_plane_pressure_status",
                "coffee_ble_output_stop_snapshot",
                "coffee_display_unchanged", "coffee_display_remember",
                "coffee_display_compose", "coffee_display_primitive", "coffee_display_paint",
                "coffee_canvas_draw", "spi_bus_lock_acquire_end", "spi_bus_lock_acquire_start",
                "m5::Speaker_Class::begin()", "m5::Speaker_Class::end()", panel.AMP,
                "i2s_new_channel", "gdma_new_channel"}
    if missing := required - linked:
        raise ValueError(f"missing display paths to {sorted(missing)}")
    # The platform walk stops at a closed Rust entry. Match the actual
    # display destination before following its internal Rust edges.
    functions = rust["functions"]
    observers = [functions[pc] for pc in destinations
                 if functions.get(pc, {}).get("name") == "coffee::display::observe::observe"]
    if len(observers) != 1:
        raise ValueError("unverified display observation entry")
    helpers = {functions.get(pc, {}).get("name") for pc in observers[0]["callees"]}
    if not {"coffee::display::model::coffee_display_shot_observation",
            "coffee::display::model::coffee_display_update"} <= helpers:
        raise ValueError("missing internal display observation path")
    for method in (panel.FILL, panel.ALPHA, panel.PLAY, panel.GFX + "Panel_LCD::writeImage(",
                   panel.GFX + "LGFX_Sprite::getPalette_impl(", panel.GFX + "Panel_Sprite::readRect("):
        if not any(n and n.startswith(method) for n in linked):
            raise ValueError(f"unverified display dispatch to {method}")
    speaker = reachable([roots[panel.MIXER]["address"]])
    required = {"i2s_channel_enable", "i2s_channel_disable", "i2s_channel_write",
                "i2s_tx_channel_start", "i2s_tx_channel_stop", "i2s_rx_channel_start",
                "i2s_rx_channel_stop", "gdma_start", "gdma_stop", "vTaskDelete"}
    if missing := required - {graph[pc]["name"] for pc in speaker}:
        raise ValueError(f"missing speaker paths to {sorted(missing)}")
    if not any(n["name"] == panel.BEGIN and "xTaskCreatePinnedToCore" in
               {graph[child]["name"] for child in n["callees"] if child in graph}
               for n in graph.values()):
        raise ValueError("missing speaker task creation")
    # Restrict the controller, inherited stream cleanup and synchronous
    # Wi-Fi call assumptions to their verified entry points. Both the mixer
    # and failed display setup only delete their own task. The image
    # deadline self-deletes. Only storage deletes a socket receiver,
    # after joining it. All paths include both possible TLS states.
    guards = (
        ({"nimble_port_init"}, {"esp_bt_controller_init", "r_lld_env_init", "r_lld_env_deinit"}),
        ({"nimble_port_init", "coffee_panel_abort", panel.MIXER, "coffee_watch_delete", "coffee_net_delete_task"},
         {"vTaskDelete", "vPortTCBPreDeleteHook", "_reclaim_reent", "esp_cleanup_r"}),
        ({"nimble_port_init", "esp_wifi_sta_get_ap_info"},
         {"ieee80211_ioctl", *ble.radio.CONTEXTS}),
    )
    for allowed, sensitive in guards:
        normal = reachable((r["address"] for r in roots.values()), allowed)
        if unexpected := sensitive & {graph[pc]["name"] for pc in normal}:
            raise ValueError(f"unexpected caller context for {sorted(unexpected)}")
    supervisor = reachable([roots["coffee_uart_supervisor_task"]["address"]])
    # The port adapter calls both Rust ledger entries directly. These
    # subtrees have no platform imports, so their peaks are terminal
    # weights on the caller's edges in the joined graph.
    port_edges = {child for pc in supervisor if graph[pc]["name"] == "uart_port_io"
                  for child in graph[pc]["callees"]}
    for entry in ("coffee_command_drain", "coffee_command_cancel"):
        if not any(pc in port_edges and node["name"] == entry
                   for pc, node in rust["functions"].items()):
            raise ValueError(f"unverified UART port call to {entry}")
    required = {RING_CONSTRUCTOR, "coffee_uart_supervisor_io", "uart_port_io",
                "uart_lease_io", "idf_create_worker", "coffee_uart_commit_run",
                "coffee_data_plane_stop_input_run_begin", "coffee_data_plane_stop_input_run_invalidate", "uart_driver_install",
                "uart_driver_delete", "xTaskCreatePinnedToCoreWithCaps"}
    required.update(name for offset, methods in RING_METHODS.items()
                    if offset != 28 for name in methods)
    if missing := required - {graph[pc]["name"] for pc in supervisor}:
        raise ValueError(f"unverified UART supervisor operations: {sorted(missing)}")
    worker = reachable([roots["coffee_uart_worker_task"]["address"]])
    destinations = {target for pc in worker for target in graph[pc]["callees"]}
    required = {"coffee_uart_stop_workers", "coffee::brew::runtime::mail::revoke", "coffee_uart_wake_stop",
                "coffee_data_plane_stop_input_run_invalidate", "coffee_uart_tx_io", "uart_tx_chars", "uart_read_bytes", "coffee_uart_worker_io", "coffee_uart_frame_io",
                "coffee_control_complete_event", "coffee_control_authorize_event",
                "<coffee::transport::worker_adapter::Endpoint>::transmit",
                "<coffee::transport::worker_adapter::Endpoint>::enqueue",
                "<coffee::transport::worker_adapter::Endpoint>::admit",
                "coffee_control_publish_routes", "coffee_uart_lock_state",
                "<coffee::transport::worker::Lease>::command",
                "<coffee::transport::worker::Lease>::service",
                "<coffee::control::layout::Core>::service", "<coffee::control::layout::Core>::feed",
                "<coffee::transport::worker::Lease>::input"}
    linked = {graph.get(pc, rust["functions"].get(pc, {})).get("name") for pc in destinations}
    if missing := required - linked:
        raise ValueError(f"missing UART worker edges to {sorted(missing)}")
    for producer in ("coffee_uart_record", "coffee_uart_record_control"):
        entry = [pc for pc in worker if graph[pc]["name"] == producer]
        if len(entry) != 1 or entry[0] not in rust["functions"]:
            raise ValueError(f"unverified capture producer {producer}")
        calls = reachable(entry)
        ports = {target for pc in calls if pc in rust["functions"]
                 for target in rust["functions"][pc]["platform_callees"].values()}
        if ports != {"coffee_history_lock", "coffee_slot_lock", "coffee_slot_clock",
                     "coffee_capture_send"} or "coffee::inbox::capture" not in {
                         graph[pc]["name"] for pc in calls}:
            raise ValueError(f"unverified capture path from {producer}: {sorted(ports)}")
    captures = [pc for pc in worker if graph[pc]["name"] == "coffee::inbox::capture"]
    if len(captures) != 1 or captures[0] not in rust["functions"]:
        raise ValueError("unverified UART capture producer")
    calls = reachable(captures)
    imports = {driver for pc in calls if pc in rust["functions"]
               for driver in rust["functions"][pc]["platform_callees"].values()}
    if imports != {"coffee_slot_lock", "coffee_slot_clock", "coffee_capture_send"}:
        raise ValueError(f"unverified UART capture drivers: {sorted(imports)}")
    if "xQueueGenericSend" not in {graph[pc]["name"] for pc in calls}:
        raise ValueError("missing UART capture queue send")
    telemetry = reachable([roots["coffee_telemetry_task"]["address"]])
    destinations = {target for pc in telemetry for target in graph[pc]["callees"]}
    linked = {graph.get(pc, rust["functions"].get(pc, {})).get("name") for pc in destinations}
    required = {"coffee_brew_enter", "coffee_brew_leave", "<coffee::identity::Identity>::record",
                "coffee_record_waiting",
                "coffee_cycle_event", "coffee_cycle_egress", "coffee_cycle_lcc",
                "coffee_cycle_gicar", "coffee_telemetry_route", "coffee_telemetry_publish", "coffee_cycle_thermal",
                "coffee_cycle_timeout", "coffee_cycle_loss", "coffee_cycle_drop",
                "coffee_cycle_boundary", "coffee_target_read",
                "coffee_telemetry_next", "coffee_telemetry_observe",
                "coffee_capture_drops_locked", "coffee_scale_loss_locked", "coffee_pressure_loss_locked",
                "coffee_cycle_scale", "coffee_cycle_pressure", "coffee_cycle_readiness", "coffee_cycle_profile",
                "coffee_cycle_live", "coffee_cycle_progress", "coffee_cycle_drain", "coffee_cycle_recover", "coffee_cycle_steam",
                "coffee_cycle_scale_drained", "coffee_cycle_pressure_drained", "coffee_event_space", "coffee_event_send",
                "coffee_event_available", "coffee_event_publish", "coffee_event_drop",
                "coffee_record_random", "coffee_record_clock", "coffee_record_wall",
                "xQueueGenericSend", "xQueueReceive"}
    if missing := required - linked:
        raise ValueError(f"missing telemetry edges to {sorted(missing)}")
    print(f"Verified {len(roots)} platform subtrees across {len(graph)} functions.")


def _address_buffers(code):
    """Bound the two IDF I2C address VLAs, including Xtensa alignment.

    Follow every route into MOVSP with constant propagation. A second
    visit to a stack adjustment, a computed buffer size, or an instruction
    outside the small supported prologue language is a proof failure.
    """
    moves = {pc for pc, (_, op, _) in code.items() if op == "movsp"}
    if len(moves) != 2:
        raise ValueError("unexpected address allocations")
    parents = {}
    for pc, (end, op, args) in code.items():
        if op in ("loop", "loopnez"):
            raise ValueError("hardware loop across dynamic frame")
        if op in xt.BRANCHES or op == "j":
            parents.setdefault(int(args[-1].split()[0], 16), set()).add(pc)
        if op not in ("j", "retw", "retw.n"):
            parents.setdefault(end, set()).add(pc)
    # Compute the backwards slice, then require a DAG. No back edge may
    # repeat an allocation or introduce a new definition of its operands.
    needed = set(moves)
    todo = list(moves)
    while todo:
        for prev in parents.get(todo.pop(), ()):
            if prev not in needed:
                todo.append(prev)
                needed.add(prev)
    states = {}
    high = 0
    while needed:
        ready = {p for p in needed if not parents.get(p, set()) & needed}
        if not ready:
            raise ValueError("cyclic dynamic frame")
        for pc in ready:
            _, op, args = code[pc]
            if op == "entry" and pc == next(iter(code)):
                states[pc] = [({}, 0)]
                continue
            states[pc] = []
            for prev in parents[pc]:
                for incoming, depth in states[prev]:
                    known = incoming.copy()
                    dst = args[0]
                    if op in xt.WRITES:
                        known.pop(dst, None)
                        if op in ("movi", "movi.n"):
                            known[dst] = int(args[1], 0)
                        elif (op in ("addi", "addi.n", "slli", "srli")
                              and isinstance(incoming.get(args[1]), int)):
                            x, k = incoming[args[1]], int(args[2], 0)
                            known[dst] = {"slli": lambda: x << k, "srli": lambda: x >> k}.get(
                                op, lambda: x + k)() & 0xFFFFFFFF
                        elif (op == "sub" and args[1] == "a1"
                              and isinstance(incoming.get(args[2]), int)):
                            known[dst] = ("sp", depth + incoming[args[2]])
                    elif op == "movsp":
                        offset = incoming.get(args[1])
                        # The address-free command has zero aligned length.
                        # Preserve both alternatives through the second MOVSP.
                        if args[0] != "a1" or offset not in (("sp", depth), ("sp", depth + 16)):
                            raise ValueError(f"unbounded address allocation at {pc:#x}")
                        depth = offset[1]
                        high = max(high, depth)
                    elif op not in xt.STORES | xt.BRANCHES | {"j", "memw", "nop", "nop.n"}:
                        raise ValueError(f"unexpected {op} before address allocation")
                    states[pc].append((known, depth))
        needed -= ready
    if high != 32:
        raise ValueError("missing I2C address allocation path")
    return high


# IDF ringbuf.c constructs a private, immutable set of methods. Check
# every constructor return, then charge *all* variants, even though UART
# uses a byte buffer for RX. A valid SDK handle is an ABI precondition.
RING_METHODS = {
    12: ("prvCheckItemFitsDefault", "prvCheckItemFitsByteBuffer"),
    16: ("prvCopyItemNoSplit", "prvCopyItemAllowSplit", "prvCopyItemByteBuf"),
    20: ("prvGetItemDefault", "prvGetItemByteBuf"),
    24: ("prvReturnItemDefault", "prvReturnItemByteBuf"),
    28: ("prvGetCurMaxSizeNoSplit", "prvGetCurMaxSizeAllowSplit", "prvGetCurMaxSizeByteBuf"),
}
RING_HANDLE = -1  # An abstract data pointer outside the Xtensa address space.
RING_CONSTRUCTOR = "prvInitializeNewRingbuffer"
RING_USERS = {"prvSendAcquireGeneric", "prvReceiveGeneric", "vRingbufferReturnItem",
              "xRingbufferGetCurFreeSize"}


# Packed PHY switch tables. The ROM constants live in DROM, the linked
# libphy constants are copied to DRAM and remain read-only by contract.
PHY_SWITCHES = {
    "rom_pbus_rd_addr": 6, "rom_pbus_rd_shift": 5, "rom_get_rate_fcc_index": 9,
    "set_pbus_mem": 10, "freq_i2c_write_set": 9, "freq_get_i2c_data": 10,
}


class Frame:
    def __init__(self, name, noreturn, tables, inputs=None):
        self.inputs = inputs or {}
        self.tables = tables
        self.name = name
        self.noreturn = noreturn
        self.dynamic_bytes = 0
        self.returns = False
        self.guard = None
        self.storage = ("descriptor", 0) in tables
        self.graphics = name not in ble.radio.CONTEXTS and (
            "lgfx" in name or "display_" in name or "m5::" in name
            or name in (panel.BEGIN, "coffee_panel_service", "coffee_panel_abort", "coffee_canvas_draw"))
        self.count = PHY_SWITCHES.get(name)
        if name == "esf_buf_recycle":
            self.count = 10  # packet kinds 1 through 10, biased by one
        if name == sqlite.CONFIG:
            self.count = 27  # option numbers 4 through 30 inclusive
        self.switch = None
        self.read_words = None

    def decode_switch(self, code, pc):
        # Decode *every* table target first. The ordinary CFG checks
        # reject overlaps, truncated instructions and out-of-body edges.
        # The second pass below must separately prove the actual value
        # consumed by JX on every path, including backward branches.
        if not self.count or self.switch or not self.read_words:
            raise ValueError(f"unverified indirect jump at {pc:#x}")
        _, op, args = code.get(pc - 8, (None, None, None))
        literal = op == "l32r" and re.search(r"\(([0-9a-f]+)(?: |\))", args[1])
        if not literal:
            raise ValueError(f"missing table literal at {pc:#x}")
        table = int(literal[1], 16)
        lo, hi = ((0x3FF00000, 0x3FF80000) if self.name.startswith("rom_")
                  else (0x3FC88000, 0x3FD00000))
        # Flash tables need the same index proof as RAM tables.
        if self.name == "esf_buf_recycle" or (self.storage and self.name == sqlite.CONFIG):
            lo, hi = 0x3c000000, 0x3e000000
        if table % 4 or not lo <= table <= hi - 4 * self.count:
            raise ValueError(f"invalid switch table at {table:#x}")
        targets = self.read_words(table, self.count * 4)
        if len(targets) != self.count:
            raise ValueError("truncated jump table")
        if self.name == sqlite.CONFIG:
            targets = [targets[option - 4] for option in sqlite.OPTIONS]
        self.switch = pc, table, frozenset(targets)
        return self.switch[2]

    def fallthrough_fact(self, op, args, facts):
        if self.storage and sqlite.error_present(self.name, op, args, facts):
            return "error_present"

    def guarded_index(self, op, args, facts):
        if self.name == sqlite.CONFIG:
            # Only propagate the restricted options if every path preserved
            # the original argument and subtracted the exact table bias.
            if (self.switch and op == "bgeu" and facts.get(args[0]) == "switch_max"
                    and facts.get(args[1]) == "sqlite_index"):
                return args[1]
            return None
        if self.switch:
            if op == "bgeui" and int(args[1], 0) == self.count:
                return args[0]
            if op in ("bltu", "bgeu") and facts.get(args[0]) == "switch_max":
                return args[1]
        return None

    def switch_targets(self, pc, value):
        if not self.switch or self.switch[0] != pc or value != "switch_target":
            raise ValueError(f"unverified jump table index or target at {pc:#x}")
        return self.switch[2]

    def initial(self):
        if self.name == ble.radio.DELETE and self.guard == ble.radio.CLEANUP:
            return {"a2": frozenset([ble.radio.WITH_PTHREAD])}
        if self.storage and (state := sqlite.scalar_initial(self.name)):
            return state
        if self.storage and (state := io.initial(self.name)):
            return state
        if self.graphics and (state := panel.initial(self.name, touch)):
            return state
        if self.name in ("i2s_channel_enable", "i2s_channel_disable"):
            return {"a2": frozenset([panel.I2S])}
        if self.name in ("spi_bus_lock_acquire_start", "spi_bus_lock_acquire_end"):
            return {"a2": frozenset([sd.LOCK_DEV])}
        if self.name == "Cache_Op_Addr":
            return {48: frozenset([0x4004e514, 0x4004e5a4])}
        if self.name == touch.TOUCH_UPDATE:
            return {"a2": frozenset([touch.POLL])}
        if self.name == touch.PANEL_READ:
            return {"a2": frozenset([touch.PANEL])}
        if self.name in {"os_memblock_get", "os_memblock_put"}:
            return {"a2": frozenset([ble.POOL])}
        if self.name in RING_USERS:
            return {"a2": frozenset([RING_HANDLE])}
        radio = ble.radio.initial(self.name) if ("options", 0) in self.tables else {}
        return drivers.dma_initial(self.name) or drivers.flash_initial(self.name) or nvs.initial(self.name) or radio

    def incoming_argument(self, frame, op, args):
        if panel.incoming(self.name, frame, op, args):
            return True
        spill = ble.LENGTH_SPILLS.get(self.name)
        if spill is None or op not in ("s32i", "s32i.n"):
            return False
        size, register, slot = spill
        return frame == size and args == [register, "a1", str(frame + slot)]

    def on_store(self, op, args, facts):
        if self.name.startswith((panel.COLOR, panel.COPY)):
            panel.store(self, op, args, facts)
        if self.name in ble.radio.CALLERS or self.name == "ieee80211_ioctl":
            ble.radio.store(self, op, args, facts)
        if args[1] == "a1":
            slot = int(args[2], 0) & ~3
            if slot in (0, 4, 8):
                facts[f"stack_arg{slot}"] = op in ("s32i", "s32i.n")

        if self.name != RING_CONSTRUCTOR:
            return
        src, base, immediate = args
        if base != "a4" or op not in ("s32i", "s32i.n"):
            raise ValueError("unexpected store during ring initialization")
        offset = int(immediate, 0)
        if offset in RING_METHODS:
            value = facts.get(src)
            if not isinstance(value, frozenset) or not value <= self.tables[RING_HANDLE, offset]:
                raise ValueError(f"unverified ring method at offset {offset}")
            facts[("method", offset)] = value

    def on_return(self, facts):
        if self.storage and self.name in sqlite.COPY_RESULTS and facts.get("a2") != "scalar_error":
            raise ValueError(f"unverified SQLite conversion result in {self.name}")
        if self.name.startswith((panel.COLOR, panel.COPY)):
            panel.returned(self.name, facts)
        if self.name == self.guard and facts.get("a2") != "true":
            raise ValueError("unverified radio task identity")
        if self.name == RING_CONSTRUCTOR:
            for offset in RING_METHODS:
                if ("method", offset) not in facts:
                    raise ValueError(f"uninitialized ring method at offset {offset}")
        self.returns = True

    def private_spill(self, slot, value):
        if self.storage and io.private_spill(self.name, slot, value):
            return True
        # The parameter is spilled for the final xQueueGenericSend, where
        # its address is the read-only queue payload. Never treat another
        # address-taken slot as a private code pointer.
        if self.name.startswith(panel.GLCD_DRAW) and slot == 48 and value == frozenset([panel.SPRITE]):
            return True
        if self.name == nvs.LOAD and slot == 64 and value == frozenset([nvs.PARTITION]):
            return True
        if drivers.flash_spill(self.name, slot, value) or ble.radio.private_spill(self, slot, value):
            return True
        return (self.name == "prvSendAcquireGeneric" and slot == 16
                and value == frozenset([RING_HANDLE]))

    def check_arguments(self, targets, facts, pc):
        if self.storage:
            sqlite.copy_arguments(self, targets, facts, pc)
        panel.check_mixer_call(self, targets, facts, pc)
        for _, caller, entry in ble.radio.MARKERS.values():
            if targets & self.tables.get(("radio", entry), set()):
                if self.name != caller or not facts.get("radio_active"):
                    raise ValueError(f"unverified {entry} marker at {pc:#x}")
        nvs.outputs(self.tables, targets, facts)
        if 0x4004e5f0 in targets:
            if (facts.get(0), facts.get("a15")) not in (
                    (frozenset([0x4004e514]), frozenset([0x4004e4c0])),
                    (frozenset([0x4004e5a4]), frozenset([0]))):
                raise ValueError(f"unverified cache operation at {pc:#x}")
        # CALL8 rotates a10..a15 into a2..a7. Require every incoming edge
        # (including all alternatives at joins) to supply the pinned argument.
        for target in targets:
            for reg, expected in self.inputs.get(target, {}).items():
                outgoing = reg if reg.startswith("stack_arg") else f"a{int(reg[1:]) + 8}"
                if expected == "nonnull" and facts.get(outgoing) == "stack":
                    continue
                if (isinstance(expected, frozenset) and isinstance(facts.get(outgoing), frozenset)
                        and facts[outgoing] and facts[outgoing] <= expected):
                    continue
                if facts.get(outgoing) != expected:
                    raise ValueError(f"unverified {outgoing} at {pc:#x} -> {target:#x}")

        # A later call needs its own argument store. Discard value
        # facts only across callees allowed to write this slot.
        for slot in (0, 4, 8):
            arg = f"stack_arg{slot}"
            facts.pop(arg, None)
            if any(arg in self.inputs.get(target, {}) for target in targets):
                facts.pop(slot, None)

    def load_byte(self, base, offset):
        if ("options", 0) in self.tables and (
                (base == frozenset([ble.radio.PRIV]) and offset in (9, 12))
                or (base == "controller_options" and offset == 25)):
            return frozenset([0])
        if (self.name == touch.PANEL_READ and base == frozenset([touch.SENSOR])
                and offset == 16 and (touch.SENSOR, 0) in self.tables):
            return frozenset([0])  # CoreS3 Touch::_cfg.bus_shared
        return None

    def fixed_branch(self, pc, op, args, facts):
        if (self.storage and self.name == "sqlite3ValueBytes"
                and pc in self.tables.get(("sqlite_blob_path", 0), ())):
            return False  # A UTF-8 string has already returned. The cell is a blob.
        if self.storage and (decision := sqlite.scalar_branch(self.name, op, args, facts)) is not None:
            return decision
        if self.storage and (decision := io.branch(self.name, op, args, facts)) is not None:
            return decision
        if self.graphics and op in ("beq", "bne"):
            x, y = facts.get(args[0]), facts.get(args[1])
            if x == y and isinstance(x, frozenset) and len(x) == 1 and min(x) > 0:
                return op == "beq"
        return ble.radio.branch(self, op, args, facts)

    def compute(self, op, args, facts):
        # The same abstract argument as at the config entry is valid
        # only for verified default options on a real startup path.
        if (self.name == "sqlite3Initialize" and op in ("movi", "movi.n")
                and args[0] == "a10" and int(args[1], 0) in sqlite.DEFAULTS):
            return "sqlite_option"
        if (self.name == sqlite.CONFIG and op in ("addi", "addi.n")
                and facts.get(args[1]) == "sqlite_option" and int(args[2], 0) == -4):
            return "sqlite_index"
        if self.storage and (value := sqlite.scalar_compute(self.name, op, args, facts)) is not None:
            return value
        if self.storage and (value := io.compute(self.name, op, args, facts)) is not None:
            return value
        if self.graphics and (value := panel.compute(self.name, op, args, facts)) is not None:
            return value
        if ("options", 0) in self.tables:
            if (value := ble.radio.compute(self, op, args, facts)) is not None:
                return value
        if self.switch:
            if op in ("movi", "movi.n") and int(args[1], 0) == self.count - 1:
                return "switch_max"
            if (op == "addx4" and facts.get(args[1]) == "bounded_index"
                    and facts.get(args[2]) == frozenset([self.switch[1]])):
                return "switch_slot"
            if (op in ("l32i", "l32i.n") and facts.get(args[1]) == "switch_slot"
                    and int(args[2], 0) == 0):
                return "switch_target"
        if self.name == "Cache_WriteBack_Addr" and op == "movi.n" and args == ["a15", "0"]:
            return frozenset([0])
        if self.name == "tlsf_walk_pool" and op == "movnez" and args == ["a7", "a3", "a3"]:
            value = facts.get("a3")
            if isinstance(value, frozenset) and value and 0 not in value:
                return value
        return None

    def return_value(self, targets):
        if self.storage and (value := io.result(self, targets)) is not None:
            return value
        if targets == self.tables.get(("new_handler", 0)):
            return frozenset([0])
        if targets == self.tables.get((nvs.STORAGE_LOOKUP, 0)):
            return frozenset([nvs.STORAGE])
        return ble.radio.result(self, targets)

    def indexed(self, base):
        return io.indexed(self, base) if self.storage else None

    def load(self, bases, offset, pc):
        result = set()
        for base in bases:
            if (base, offset) not in self.tables:
                return None
            result.update(self.tables[base, offset])
            if pc in self.tables.get(("sqlite_install", base), ()):
                result.add(0)
        return frozenset(result)

    def terminal(self, op, args, at_end):
        # A non-returning call still contributes its whole subtree. Check
        # that every specified non-returning function actually has no RETW.
        if op == "ill":
            return self.name == "panic_abort"
        if op == "call8":
            return int(args[0].split()[0], 16) in self.noreturn
        return op == "callx8" and at_end

    def check(self, code):
        if self.graphics:
            panel.check(self.name, code, xt)
        if self.name.startswith((panel.ALPHA, panel.FILL)):
            self.dynamic_bytes = panel.scratch(self.name, code, xt)
            return
        if self.name == "spiflash_start_core":
            drivers.flash_frame(code)
        if self.name == RING_CONSTRUCTOR and any(
                op in xt.WRITES and args[0] == "a4" for _, op, args in code.values()):
            raise ValueError("ring output address changed during construction")
        if any(op == "movsp" for _, op, _ in code.values()):
            if self.name != "s_i2c_start_end_command":
                raise ValueError("unexpected dynamic stack adjustment")
            self.dynamic_bytes = _address_buffers(code)


class ResetFrame(Frame):
    """Only for the final reset call from the three internal task stacks."""

    def fixed_branch(self, pc, op, args, facts):
        if self.name == "esp_restart_noos" and pc == self.tables["reset", "internal"]:
            return True
        # The hash-checked ROM wait routine rejects port >= 3 before
        # the only call to uart_tx_flush in this graph. That routine's
        # tests for USB OTG (3) and USB Serial/JTAG (4) both branch away.
        if self.name == "uart_tx_flush" and pc in (0x40048bfa, 0x40048c04):
            return True
        return super().fixed_branch(pc, op, args, facts)


def internal_reset_branch(owner):
    """Check the internal allocation and the exact predicate on the reset SP."""
    names = {owner.by_name[name][0]: name for name in (
        "pvPortMalloc", "heap_caps_malloc", "esp_ptr_external_ram", "s_psram_ctx",
        "esp_psram_check_ptr_addr", "prvInitialiseNewTask$constprop$0")}
    names[0x804] = "internal_8bit"
    names[0x400011e8] = "memset"

    def instructions(name):
        return ble._instructions(owner, name, names, blocks=True)

    def decode(name):
        start, size = owner.by_name[name]
        block = owner._blocks(owner.elf, start + size)
        frame, = owner.frames[start]
        return start, xt.decode(block(start), start, size, frame, disassemble_at=block)

    # The task creation check resolves the actual storage, watchdog and
    # main task allocations to this API. Check the stack byte count in a4,
    # its allocation in a7, and the stack-base store into the TCB at +48.
    if instructions("pvPortMalloc") != [
            "entry a1,32", "l32r a11,internal_8bit", "or a10,a2,a2",
            "call8 heap_caps_malloc", "or a2,a10,a10", "retw"]:
        raise ValueError("unverified internal FreeRTOS allocation")
    create = "xTaskCreatePinnedToCore"
    start, body = decode(create)
    setup = instructions(create)
    if (len(setup) != 39 or body[start + 19][1] != "j"
            or setup[:7] + setup[8:32] != [
            "entry a1,64", "or a10,a4,a4", "s32i a7,a1,16", "call8 pvPortMalloc",
            "or a7,a10,a10", "bnez a10", "movi a2,-1",
            "movi a10,0x170", "call8 pvPortMalloc", "beqz a10", "movi a12,0x170",
            "movi a11,0", "s32i a10,a1,20", "l32r a8,memset", "callx8 a8",
            "l32i a9,a1,20", "movi a10,0", "s32i a7,a9,48",
            "addmi a8,a9,0x100", "s8i a10,a8,109", "l32i a8,a1,64",
            "l32i a15,a1,16", "mov a10,a2", "s32i a8,a1,4", "s32i a9,a1,0",
            "mov a14,a6", "mov a13,a5", "mov a12,a4", "or a11,a3,a3",
            "call8 prvInitialiseNewTask$constprop$0", "l32i a10,a1,20"]):
        raise ValueError("unverified FreeRTOS stack handoff")
    def branches(base, code):
        return {pc - base: int(args[-1].split()[0], 16) - base
                for pc, (_, op, args) in code.items() if op in xt.BRANCHES or op == "j"}

    if (branches(start, body) != {15: 24, 19: 103, 30: 92, 88: 103, 97: 17}
            or body[start + 103][1] not in ("retw", "retw.n")):
        raise ValueError("unexpected task allocation branch")
    # The IDF heap and the two mapped PSRAM ranges must respect their
    # published capabilities. Both predicates are checked in the image.
    if instructions("esp_ptr_external_ram") != [
            "entry a1,32", "mov a10,a2", "call8 esp_psram_check_ptr_addr",
            "mov a2,a10", "retw"]:
        raise ValueError("unverified external pointer check")
    ptr, tests = decode("esp_psram_check_ptr_addr")
    if (instructions("esp_psram_check_ptr_addr") != [
            "entry a1,32", "l32r a9,s_psram_ctx", "mov a8,a2", "l8ui a2,a9,1", "beqz a2",
            "l32i a10,a9,28", "blt a8,a10", "l32i a10,a9,32", "blt a8,a10",
            "l32i a10,a9,40", "movi a2,0", "blt a8,a10", "l32i a2,a9,44", "salt a2,a8,a2", "retw"]
            or branches(ptr, tests) != {11: 36, 15: 24, 21: 36, 28: 36}):
        raise ValueError("unverified PSRAM range predicate")
    reset, code = decode("esp_restart_noos")
    guard = reset + 165
    # The predicate is applied to SP with no intervening branch target.
    # Its zero arm must skip the complete stack switch.
    if (branches(reset, code) != {165: 241, 343: 364, 361: 388, 388: 388}
            or code[guard - 5] != (guard - 3, "mov.n", ["a10", "a1"])
            or code[guard - 3][1] != "call8"
            or int(code[guard - 3][2][0].split()[0], 16) != owner.by_name["esp_ptr_external_ram"][0]
            or code[guard][1] != "beqz" or code[guard][2][0] != "a10"
            or code[reset + 224][1:] != ("mov.n", ["a1", "a9"])):
        raise ValueError("unverified reset stack switch")
    return guard


class Platform:
    """Derive closed native graphs. No unknown indirect edges or cut points."""

    frame_type = Frame
    guarded_logging = True

    def __init__(self, objdump, elf, symbols, frames, rust):
        self.objdump = Path(objdump)
        self.elf = elf
        self.frames = frames
        self.rom = Path(os.environ["ESP_ROM_ELF_DIR"]) / "esp32s3_rev0_rom.elf"
        if hashlib.sha256(self.rom.read_bytes()).hexdigest() != xt.ROM_SHA256:
            raise ValueError("unrecognized ESP32-S3 ROM image")
        nm = self.objdump.with_name("xtensa-esp32s3-elf-nm")
        rom = _parse_symbols(subprocess.check_output([nm, "-SC", self.rom], text=True))
        self.rom_symbols = {a: (s, n) for a, s, n in rom}
        self.symbols = {a: (s, n) for a, s, n in symbols}
        self.noreturn = {a for a, _, n in symbols if n in (
            "prvCoffeeQueueNullItemFault", "abort", "esp_system_abort", "panic_abort")}
        self.leaves = {a: item[2] for a, item in xt.ROM_LEAVES.items()}
        for key, node in rust["functions"].items():
            if node["name"] in rust["entry_peaks_bytes"] and (
                    node["name"] not in rust["retained_at_callback_bytes"]):
                self.leaves[int(key, 16)] = node["peak_bytes"]
        self.tables = {}
        self.by_name = {n: (a, s) for a, s, n in symbols}
        self.leaves.update({body: size for _, body, size in xt.ROM_LEAVES.values()})
        self.inputs = {}
        self.port_yield = None
        self.rust = {int(key, 16): node for key, node in rust["functions"].items()}
        self.bind_tables()
        self.names = {}
        self.sizes = {}
        self.dynamic = {}
        self.edges = {}
        self.depths = {}
        self.roots = {}
        self.tasks = {}
        self.retained = rust["retained_at_callback_bytes"]

    def _word(self, elf, address):
        return self.words(elf, address, 4)[0]

    def words(self, elf, address, size):
        if size <= 0 or size % 4:
            raise ValueError(f"invalid table at {address:#x}")
        out = subprocess.check_output([
            self.objdump, "-s", "--start-address=%#x" % address,
            "--stop-address=%#x" % (address + size), elf], text=True)
        words = []
        for line in out.splitlines():
            fields = line.split()
            if not fields or not re.fullmatch(r"[a-f0-9]{8}", fields[0]):
                continue
            if int(fields[0], 16) != address + 4 * len(words):
                raise ValueError(f"non-contiguous table at {address:#x}")
            count = min(4, size // 4 - len(words))
            for value in fields[1:count + 1]:
                if not re.fullmatch(r"[a-f0-9]{8}", value):
                    raise ValueError(f"unresolved table word at {address:#x}")
                words.append(int.from_bytes(bytes.fromhex(value), "little"))
        if len(words) * 4 != size:
            raise ValueError(f"incomplete table at {address:#x}")
        return words

    def _blocks(self, elf, end):
        # Decode an instruction only when reachable. Reuse linear disassembly
        # wherever it agrees with a branch target, retry at padding gaps.
        lines = {}
        def block(start):
            if start not in lines:
                out = self.read(elf, start, end)
                for line in out.splitlines():
                    if m := xt.INSTRUCTION.match(line):
                        lines[int(m[1], 16)] = line
            result = []
            while start in lines:
                line = lines[start]
                result.append(line)
                m = xt.INSTRUCTION.match(line)
                if m[3] in ("retw", "retw.n", "j", "ill"):
                    break
                start += len(m[2]) // 2
            return "\n".join(result)

        return block

    def _body(self, name, *, offset=0, blocks=False):
        start, size = self.by_name[name]
        if blocks:
            block = self._blocks(self.elf, start + size)
            frame, = self.frames[start]
            code = xt.decode(block(start), start, size, frame,
                             disassemble_at=block)
            return [(op, ",".join(args)) for _, op, args in map(code.get, sorted(code))]
        return [(m[3], m[4]) for line in self.read(self.elf, start + offset, start + size).splitlines()
                if (m := xt.INSTRUCTION.match(line))]

    def verify_restart_exit(self):
        """Prove the terminal transfer independently of the open stack cost.

        Assume every ordinary call returns, including all shutdown hooks.
        The final call must reach the reset loop even under that assumption.
        Neither this check nor the noreturn set removes a stack edge.
        """
        reset, size = self.by_name["esp_restart_noos"]
        block = self._blocks(self.elf, reset + size)
        body = xt.decode(block(reset), reset, size, 64, disassemble_at=block)
        # decode follows both branch arms and rejects fallthrough past
        # the symbol. Exclude all return and indirect branch instructions.
        allowed = xt.WRITES | xt.STORES | xt.BRANCHES | {
            "entry", "call8", "callx8", "j", "memw", "rsync", "ssl",
            "rsr.windowbase", "wsr.windowstart", "wsr.ps"}
        if any(op not in allowed for _, op, _ in body.values()):
            raise ValueError("unverified restart exit")
        start, size = self.by_name["esp_restart"]
        block = self._blocks(self.elf, start + size)
        body = xt.decode(block(start), start, size, 32, disassemble_at=block,
                         platform=Frame("esp_restart", set(), {}))
        # Pin the loop targets as well as the instructions. In particular
        # no branch can skip the load of the terminal CALLX8 target.
        literals = {self.by_name[name][0]: name for name in (
            "shutdown_handlers", "vTaskSuspendAll", "esp_restart_noos")}
        code = ble._instructions(self, "esp_restart", literals)
        if (code != ["entry a1,32", "l32r a7,shutdown_handlers", "addi a6,a7,-20",
                     "l32i a8,a7,16",
                     "beqz a8", "callx8 a8", "addi a7,a7,-4", "bne a7,a6",
                     "l32r a8,vTaskSuspendAll", "callx8 a8",
                     "l32r a8,esp_restart_noos", "callx8 a8"]
                or len(body) != len(code)):
            raise ValueError("unverified terminal reset call")
        pcs = sorted(body)
        for branch, target in ((4, 6), (7, 3)):
            if int(body[pcs[branch]][2][-1].split()[0], 16) != pcs[target]:
                raise ValueError("unexpected restart branch")
        ble.radio.verify_shutdown(self, ble, body)
        self.noreturn.add(start)

    def bind_tables(self):
        if RING_CONSTRUCTOR in self.by_name:
            for offset, names in RING_METHODS.items():
                self.tables[RING_HANDLE, offset] = {self.by_name[name][0] for name in names}
        self._phy()
        self._timer()
        # The interrupt allocator can free on the opposite core via IPC.
        # Require the supplied function address at *each* call in our
        # graph, including the direct-execution arm of the IPC wrapper.
        if callback := self.by_name.get("intr_free_for_other_cpu"):
            for name in ("esp_ipc_call_blocking", "esp_ipc_call_and_wait$part$0", "esp_ipc_call_and_wait"):
                if fn := self.by_name.get(name):
                    self.inputs[fn[0]] = {"a3": frozenset([callback[0]])}
        # The only reachable heap caller passes the address of its local
        # word. Verify a11 at every call before excluding the NULL error log.
        if target := self.by_name.get("esp_cache_get_alignment"):
            self.inputs[target[0]] = {"a3": "stack"}
        # The pinned IDF heap_caps.c keeps a private zero-initialized hook.
        # Its sole writer must have been discarded by the linker. Require
        # the actual BSS symbol too. A retained setter reopens the indirect
        # edge and the ordinary unresolved-call check must fail.
        listing = subprocess.check_output(
            [self.objdump.with_name("xtensa-esp32s3-elf-nm"), "-SC", self.elf], text=True)
        self.listing = listing
        ble.bind(self, listing)
        if "coffee_pump_task" in self.by_name:
            drivers.bind_cache(self)
            drivers.bind_flash(self, ble, main=True)
            nvs.bind(self, ble, main=True)
        if "coffee_touch_service" in self.by_name:
            touch.bind(self)
        if "coffee_canvas_draw" in self.by_name:
            drivers.bind_dma(self, ble, main=True)
            sd.bind_spi_lock(self, ble, main=True)
            panel.bind(self, ble, touch)
            panel.verify_capture(self, xt)
            self.verify_restart_exit()
            ble.radio.bind_log(self, ble)
            io.bind(self, ble)
            sqlite.bind(self, ble)
        self.port_yield = check_port_yield.validate(self, listing)
        hook = re.findall(r"^([0-9a-f]+) 00000004 b alloc_failed_callback$", listing, re.M)
        if len(hook) == 1 and "heap_caps_register_failed_alloc_callback" not in listing:
            self.tables[int(hook[0], 16), 0] = {0}
        # portasm.S omits size and CFI. Require the exact extent, ENTRY,
        # and a closed non-allocating leaf before accepting this exception.
        switch = re.findall(r"^([0-9a-f]+) T _frxt_setup_switch$", listing, re.M)
        if len(switch) == 1:
            self.symbols[int(switch[0], 16)] = (21, "_frxt_setup_switch")

    def _phy(self):
        # The ROM dispatch table is patched by the pinned PHY library on
        # initialization. Analyze both the reset and installed targets.
        slot = 0x3FCEF3D4
        table = self._word(self.rom, slot)
        if table != 0x3FCEF3D8:
            raise ValueError("unexpected PHY table")
        self.tables[slot, 0] = {table}
        for i, value in enumerate(self.words(self.rom, table, 0x294)):
            self.tables[table, i * 4] = {value}
        if "phy_get_romfunc_addr" in self.by_name:
            init = self._body("phy_get_romfunc_addr")
            g_phy = self.by_name["g_phyFuns"][0]
            if (init[0] != ("entry", "a1, 32") or init[1][0] != "l32r"
                    or "(40005c58 " not in init[1][1] or init[2] != ("callx8", "a8")
                    or init[3][0] != "l32r" or f"({g_phy:x} " not in init[3][1]
                    or init[4] != ("s32i.n", "a10, a8, 0")):
                raise ValueError("unrecognized PHY setup")
            self.tables[g_phy, 0] = {table}
            i = 5
            while i < len(init) - 1 and init[i + 1][0] in ("s32i", "s32i.n"):
                op, value = init[i]
                match = re.match(r"a8, .*\(([0-9a-f]+) ", value)
                if op != "l32r" or not match or not init[i + 1][1].startswith("a8, a10, "):
                    raise ValueError("unknown PHY patch")
                offset = int(init[i + 1][1].split(", ")[2], 0)
                self.tables[table, offset].add(int(match[1], 16))
                i += 2
            if (i != len(init) - 4 or [op for op, _ in init[i:]] !=
                    ["l32r", "l32r", "callx8", "retw.n"]):
                raise ValueError("unexpected PHY setup tail")

    def _timer(self):
        if "esp_timer_impl_early_init" not in self.by_name:
            return
        hal = self.by_name["systimer_hal"][0]
        ticks = self.by_name["systimer_ticks_to_us"][0]
        init = self._body("esp_timer_impl_early_init")
        setter = self._body("systimer_hal_set_tick_rate_ops")
        sites = [i for i, (op, args) in enumerate(init)
                 if op == "l32r" and "<systimer_hal_init>" in args]
        if len(sites) != 1 or sites[0] < 7 or sites[0] + 5 >= len(init):
            raise ValueError("unknown timer setup")
        i = sites[0] - 7
        table = re.match(r"a8, .*\(([0-9a-f]+) ", init[i][1])
        # Recovery schedules the two stack stores before the HAL literal.
        # Both schedules pass precisely the same two table words and object.
        load = [("l32i.n", "a9, a8, 0"), ("l32i.n", "a8, a8, 4")]
        save = [("s32i.n", "a9, a1, 0"), ("s32i.n", "a8, a1, 4")]
        move = [("mov.n", "a10, a7")]
        setup = init[i + 1:i + 7]
        hal_load = [inst for inst in setup if inst[0] == "l32r"
                    and inst[1].startswith("a7, ") and f"({hal:x} " in inst[1]]
        if (not table or self._word(self.elf, int(table[1], 16)) != ticks
                or init[i][0] != "l32r" or len(hal_load) != 1
                or setup not in (hal_load + load + move + save, load + save + hal_load + move)
                or init[i + 8:i + 11] != [("callx8", "a8"), ("mov.n", "a11, a1"),
                                          ("mov.n", "a10, a7")]
                or not init[i + 7][1].startswith("a8, ")
                or init[i + 11][0] != "l32r" or not init[i + 11][1].startswith("a8, ")
                or "<systimer_hal_set_tick_rate_ops>" not in init[i + 11][1]
                or init[i + 12] != ("callx8", "a8")
                or setter[1:5] not in (
                    [("l32i.n", "a9, a3, 0"), ("l32i.n", "a8, a3, 4"),
                     ("s32i.n", "a9, a2, 4"), ("s32i.n", "a8, a2, 8")],
                    [("l32i.n", "a8, a3, 0"), ("s32i.n", "a8, a2, 4"),
                     ("l32i.n", "a8, a3, 4"), ("s32i.n", "a8, a2, 8")])):
            raise ValueError("unknown timer conversion table")
        self.tables[hal, 4] = {ticks}
        if "systimer_hal_set_alarm_target" in self.by_name:
            inverse = self.by_name["systimer_us_to_ticks"][0]
            if self._word(self.elf, int(table[1], 16) + 4) != inverse:
                raise ValueError("unverified inverse timer conversion")
            self.tables[hal, 8] = {inverse}
            target = self.by_name["systimer_hal_set_alarm_target"][0]
            self.inputs[target] = {"a2": frozenset([hal])}

    def read(self, elf, pc, end):
        return subprocess.check_output([
            self.objdump, "-d", "--start-address=%#x" % pc,
            "--stop-address=%#x" % end, elf], text=True)

    def rom_body(self, address):
        if address in self.rom_symbols:
            return address
        jump = [(int(m[1], 16), m[3], m[4])
                for line in self.read(self.rom, address, address + 6).splitlines()
                if (m := xt.INSTRUCTION.match(line))]
        if (len(jump) == 2 and jump[0][:2] == (address, "l32r")
                and jump[1] == (address + 3, "jx", "a9")):
            match = re.match(r"a9, .*\(([0-9a-f]+) ", jump[0][2])
            if match:
                return int(match[1], 16)
        raise ValueError(f"unknown ROM veneer at {address:#x}")

    def visit(self, address):
        if self.port_yield and address == self.port_yield[0]:
            self.names[address] = "vPortYield"
            self.sizes[address] = 32
            self.edges[address] = {self.port_yield[1]}
            return
        if address in self.rust:
            node = self.rust[address]
            name = node["name"]
            if name in xt.CALLBACKS and name not in DISPATCH:
                raise ValueError(f"unresolved callback in {name}")
            self.names[address] = name
            self.sizes[address] = node["frame_bytes"]
            self.edges[address] = {int(x, 16) for x in
                                   (*node["callees"], *node["platform_callees"])}
            self.edges[address].update(self.by_name[t][0] for t in DISPATCH.get(name, ()))
            return
        rom = 0x40000000 <= address < 0x40070000
        pc = self.rom_body(address) if rom else address
        if pc == 0x4004e5f0 and pc != address:
            raise ValueError("unverified veneer to Cache_Op_Addr")
        elf = self.rom if rom else self.elf
        table = self.rom_symbols if rom else self.symbols
        if pc not in table:
            raise ValueError(f"unknown call target {pc:#x}")
        size, name = table[pc]
        self.names[address] = name
        block = self._blocks(elf, pc + size)
        body = block(pc)
        entry = xt.INSTRUCTION.match(body.splitlines()[0]) if body else None
        if not entry or entry[3] != "entry":
            raise ValueError(f"missing entry for {name}")
        frame = int(entry[4].split(",")[1], 0)
        info = self.frame_type(name, self.noreturn, self.tables, self.inputs)
        info.read_words = lambda base, length: self.words(elf, base, length)
        try:
            targets = set()
            guards = (ble.radio.MARKERS if self.guarded_logging and name in ble.radio.CONTEXTS
                      else (None,))
            if name == ble.radio.DELETE:
                guards = (None, ble.radio.CLEANUP)
            for guard in guards:
                info.guard = guard
                targets.update(xt.calls(body, pc, size, frame, name,
                                        disassemble_at=block, platform=info))
        except ValueError as exc:
            raise ValueError(f"{name}: {exc}") from exc
        if name == xt.PRESSURE or name in xt.CALLBACKS:
            raise ValueError(f"external callback from {name}")
        if address in self.noreturn and info.returns:
            raise ValueError(f"unexpected return from {name}")
        if name == "_frxt_setup_switch" and (frame != 16 or targets or not info.returns
                or not any(m and m[3] == "retw.n" and int(m[1], 16) == pc + 19
                           for m in map(xt.INSTRUCTION.match, body.splitlines()))):
            raise ValueError("unexpected context switch leaf")
        # The Xtensa assembly interrupt mask helpers omit CFI. Require
        # leaf bodies of the linked ABI size and the exact stack allocation.
        if name in ("xt_ints_on", "xt_ints_off"):
            if (frame != 16 or targets or not info.returns or
                    size != (24 if name == "xt_ints_on" else 27)):
                raise ValueError(f"unexpected interrupt mask leaf {name}")
        if name == "cache_writeback_items_freeze":
            if frame != 32 or size != 86 or targets or not info.returns:
                raise ValueError("unexpected cache writeback assembly")
        if (not rom and not info.dynamic_bytes and self.frames.get(pc) != {frame}
                and not (pc not in self.frames and ble.CONTROLLER.get(name) == (size, frame))
                and not (pc not in self.frames and ble.radio.RADIO_FRAMES.get(name) == (size, frame))
                and not (pc not in self.frames and name in {
                    "_frxt_setup_switch", "xt_ints_on", "xt_ints_off", "cache_writeback_items_freeze",
                    "ram_get_i2c_hostid",
                    "ram_chip_i2c_readReg", "ram_chip_i2c_writeReg"})):
            raise ValueError(f"missing or inconsistent unwind frame for {name}")
        self.sizes[address] = frame + info.dynamic_bytes
        if info.dynamic_bytes:
            self.dynamic[address] = info.dynamic_bytes
        self.edges[address] = targets

    def expand(self, addresses):
        pending = deque(addresses)
        while pending:
            pc = pending.popleft()
            if pc not in self.leaves and pc not in self.edges:
                self.visit(pc)
                pending.extend(sorted(self.edges[pc]))
        self.depths = xt.peaks(self.edges, self.sizes, self.leaves)

    def unguarded_walk(self):
        # Reuse the immutable ELF, dispatch tables and ROM metadata, never
        # cached edges, bounds or assumed Rust and external entry limits.
        walk = copy(self)
        walk.guarded_logging = False
        walk.edges, walk.names, walk.sizes, walk.dynamic = {}, {}, {}, {}
        walk.leaves = {int(pc, 16): size for pc, size in rom_costs().items()}
        return walk

    def wifi_stop(self):
        # The shutdown callers run on the boot, storage or watchdog task.
        # Neither the scale nor the panel marker can suppress a diagnostic
        # on their behalf. Do a fresh walk without either guard. In
        # particular, do not reuse cached callees of the guarded wrappers.
        shutdown = self.unguarded_walk()
        io.boundaries(shutdown, xt, {"vprintf"})
        # Both routes use the same unguarded logging implementation.
        # Propagate their incoming stack depths separately.
        shutdown.expand([self.by_name[name][0] for name in ("esp_wifi_stop", "esf_buf_recycle")])
        return shutdown.evidence()["functions"]

    def reset_graph(self):
        reset = self.unguarded_walk()
        reset.frame_type = ResetFrame
        reset.tables = {**self.tables, ("reset", "internal"): internal_reset_branch(self)}
        root = self.by_name["esp_restart_noos"][0]
        reset.noreturn = self.noreturn | {root}
        reset.expand([root])
        return reset.evidence()["functions"]

    def bound(self, address):
        if address not in self.depths:
            self.expand([address])
        return self.depths[address]

    def charge(self, name, address, prefix, available, paths):
        peak = self.bound(address)
        if self.names[address] != name:
            raise ValueError(f"driver entry mismatch at {address:#x}")
        path = f"Platform {name}"
        depth = prefix + peak
        print(f"{path}: {prefix} + {peak} = {depth} B of {available} B")
        if depth > available:
            raise ValueError(f"{path} exceeds task stack by {depth - available} B")
        if depth > xt.COMPLETE_TASK_CAPS.get(name, available):
            raise ValueError(f"{path} exceeds complete task cap of {xt.COMPLETE_TASK_CAPS[name]} B")
        self.roots[name] = {"address": hex(address), "prefix_bytes": prefix}
        paths[path] = {"depth_bytes": depth, "available_bytes": available}

    def evidence(self):
        return {
            "roots": self.roots,
            "complete_task_caps": dict(xt.COMPLETE_TASK_CAPS),
            "task_creations": self.tasks,
            "functions": {hex(a): {
                "name": self.names[a], "frame_bytes": size,
                "dynamic_bytes": self.dynamic.get(a, 0),
                "peak_bytes": self.depths[a],
                "callees": [hex(t) for t in sorted(self.edges[a])],
            } for a, size in self.sizes.items()},
        }
