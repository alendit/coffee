"""Follow the recovery owner from the linked app_main through both journals.

Resolve every application dispatch. Keep SDK calls whose implementations
are outside this proof explicit in the receipt, with their maximum admissible
depth including any nested calls or re-entry. Never count them as proven leaves.
"""
import re

if __package__:
    from . import check_platform_stack as native, check_rust_stack as xt
    from . import check_telemetry_stack as tasks
else:
    import check_platform_stack as native
    import check_rust_stack as xt
    import check_telemetry_stack as tasks


MAIN_BYTES = 8704  # CONFIG_ESP_MAIN_TASK_STACK_SIZE + pinned IDF extra
RESERVE = 2048  # retain the recovery diagnostic threshold
DRIVER_ALLOWANCE = 3072
SDK = set("""
esp_ota_get_running_partition esp_ota_mark_app_valid_cancel_rollback
esp_ota_get_state_partition esp_ota_set_boot_partition esp_partition_read
mbedtls_sha256_update
mbedtls_sha256_finish esp_log esp_log_timestamp nvs_commit
nvs_set_blob nvs_set_i32 nvs_set_u32 esp_ota_write esp_ota_abort esp_ota_end
esp_ota_begin fclose fopen fread usb_serial_jtag_vfs_use_driver
usb_serial_jtag_driver_install i2c_new_master_bus i2c_master_bus_add_device
i2c_master_transmit i2c_master_transmit_receive gpio_set_level
gpio_config esp_vfs_fat_sdspi_mount spi_bus_initialize esp_partition_write
esp_partition_erase_range stat esp_image_verify usb_serial_jtag_wait_tx_done
esp_restart mkdir esp_partition_find_first nvs_flash_init nvs_open ferror
fgetc fsync fflush fileno fwrite nvs_get_blob nvs_close nvs_set_u64
""".split())


class Recovery(native.Platform):
    def bind_tables(self):
        def location(prefix):
            candidates = [(a, size) for a, (size, name) in self.symbols.items()
                          if name == prefix or name.startswith((prefix + ".", prefix + "$"))]
            if len(candidates) != 1:
                raise ValueError(f"unknown recovery symbol {prefix}")
            return candidates[0]

        def table(name, *fields):
            start, size = location(name)
            if not (0x3c000000 <= start < 0x3e000000 and size == len(fields) * 4):
                raise ValueError(f"invalid flash table {name}")
            for i, field in enumerate(fields):
                if not field:
                    continue
                addr = self._word(self.elf, start + i * 4)
                if self.symbols.get(addr, (0, ""))[1] != field:
                    raise ValueError(f"unexpected {name} callback for {field}")
                self.tables[start, i * 4] = {addr}
            return start

        # A callee can assume these inputs only because calls() checks each
        # corresponding argument at every incoming call site in the graph.
        def bind(name, reg, address):
            self.inputs[location(name)[0]] = {reg: frozenset((address,))}

        ota = table("s_ops", "persist_record", "verify_file", "copy_file_to_main",
                    "verify_main", "select_main", "mark_running_valid")
        bind("coffee_ota_recovery_step", "a5", ota)
        bind("ota_run_plan", "a6", ota)
        usb = table("usb_recovery_ops", "usb_poc_persist",
                    "usb_poc_write_main_from_slot", "usb_poc_select_main")
        bind("coffee_usb_ota_poc_recovery_step", "a3", usb)
        power = table("power_io", None, "sd_power_read_register", "sd_power_write_register")
        for entry in ("coffee_recovery_enable_core_s3_sd_power", "read_register", "write_if_changed"):
            bind(entry, "a2", power)
        bind("coffee_ota_find_release_id", "a2", location("read_partition_chunk")[0])
        self.noreturn.update(location(name)[0] for name in (
            "esp_restart", "recovery_error", "transaction_error", "run_usb_poc_recovery"))
        self._phy()
        self._timer()

    def prefix(self):
        # The IDF creates the task with a byte count in a12. Verify the
        # adjacent literals at the actual creation site, not sdkconfig alone.
        body = self._body("esp_startup_start_app")
        sites = [i for i, (op, args) in enumerate(body)
                 if op == "l32r" and "<xTaskCreatePinnedToCore>" in args]
        if len(sites) != 1:
            raise ValueError("ambiguous recovery main task")
        i = sites[0]
        if (i < 3 or body[i + 1] != ("callx8", "a8")
                or not body[i][1].startswith("a8, ")
                or [op for op, _ in body[i-3:i]] != ["l32r"] * 3
                or not body[i-2][1].startswith("a11, ")
                or not re.match(rf"a10, .*\({self.by_name['main_task'][0]:x} ", body[i-1][1])
                or not re.match(rf"a12, .*\({MAIN_BYTES:x} ", body[i-3][1])):
            raise ValueError("changed recovery task allocation")
        if not any(op == "call8" and "<app_main>" in args
                   for op, args in self._body("main_task")):
            raise ValueError("missing main task call to app_main")
        prefix = {}
        for name in ("main_task", "vPortTaskWrapper"):
            op, args = self._body(name)[0]
            frame = int(args.split(",")[1], 0)
            if (op != "entry" or self.frames.get(self.by_name[name][0]) != {frame}
                    or any(o == "movsp" for o, _ in self._body(name))):
                raise ValueError(f"unknown recovery task frame for {name}")
            prefix[name] = frame
        return prefix


def available(prefix):
    return (MAIN_BYTES - sum(prefix.values()) - RESERVE
            - tasks.FIXED_PORT_RESERVE_BYTES - tasks.MINIMUM_IRQ_ADMISSION_BYTES)


def check(objdump, elf, symbols, frames, rust):
    tasks.verify_port_layout(objdump, elf, symbols, recovery=True)
    owner = Recovery(objdump, elf, symbols, frames, rust)
    prefix = owner.prefix()
    sdk = {a: name for a, _, name in symbols if name in SDK}
    owner.leaves.update({a: DRIVER_ALLOWANCE for a in sdk})
    root = owner.by_name["app_main"][0]
    depth = owner.bound(root)
    if not owner.inputs.keys() <= owner.edges.keys():
        raise ValueError("missing indirect recovery path")
    used = set().union(*owner.edges.values())
    linked = {hex(a) for a in used}
    todo = list(linked)
    while todo:
        for target in rust["functions"].get(todo.pop(), {}).get("callees", []):
            if target not in linked:
                linked.add(target)
                todo.append(target)
    missing = xt.RECOVERY_ROOTS - {n for a, _, n in symbols if hex(a) in linked}
    if missing:
        raise ValueError(f"unreachable recovery entries: {sorted(missing)}")
    rust["recovery"] = {
        "entry": hex(root), "prefix": prefix, "depth_bytes": depth,
        "available_bytes": available(prefix),
        "functions": owner.evidence()["functions"],
        "external": {hex(a): name for a, name in sdk.items() if a in used},
        "external_allowance_bytes": DRIVER_ALLOWANCE,
    }
    verify(rust)


def verify(rust):
    data = rust["recovery"]
    prefix = data["prefix"]
    if (set(prefix) != {"main_task", "vPortTaskWrapper"}
            or any(type(f) is not int or f < 16 or f % 16 for f in prefix.values())
            or available(prefix) != data["available_bytes"]
            or data["external_allowance_bytes"] != DRIVER_ALLOWANCE):
        raise ValueError("incorrect recovery task reservation")
    known = dict(rust["rom_leaf_bytes"])
    known.update({hex(body): frame for _, body, frame in xt.ROM_LEAVES.values()})
    known.update({a: node["peak_bytes"] for a, node in rust["functions"].items()
                  if node["name"] in xt.RECOVERY_ROOTS})
    for a, name in data["external"].items():
        if name not in SDK or a in known:
            raise ValueError("unexpected recovery SDK assumption")
        known[a] = DRIVER_ALLOWANCE
    graph = data["functions"]
    for a, node in sorted(graph.items(), key=lambda item: item[1]["peak_bytes"]):
        frame = node["frame_bytes"]
        if (a in known or type(frame) is not int or frame < 16 or frame % 16
                or node["dynamic_bytes"] or any(c not in known for c in node["callees"])):
            raise ValueError(f"unresolved recovery frame {a}")
        known[a] = frame + max((known[x] for x in node["callees"]), default=0)
        if known[a] != node["peak_bytes"]:
            raise ValueError(f"incorrect recovery depth at {a}")
    start = data["entry"]
    reachable = set()
    pending = [start]
    while pending:
        addr = pending.pop()
        if addr in reachable:
            continue
        reachable.add(addr)
        pending.extend(graph.get(addr, rust["functions"].get(addr, {})).get("callees", []))
    roots = {a for a, node in rust["functions"].items() if node["name"] in xt.RECOVERY_ROOTS}
    if not graph.keys() | data["external"].keys() | roots <= reachable:
        raise ValueError("detached recovery graph")
    if (graph[start]["name"] != "app_main" or known[start] != data["depth_bytes"]
            or known[start] > available(prefix)):
        raise ValueError("insufficient recovery stack")
    print(f"Recovery app_main: {len(graph)} functions, {known[start]} of "
          f"{available(prefix)} B with {len(data['external'])} SDK subtree assumptions.")

