"""Follow the recovery owner from the linked app_main through both journals.

Walk every reachable SDK call, including failure continuations, through
the platform adapter tables for the supported ESP32-S3 recovery configuration.
There is no allowance for an unresolved SDK call.
"""
from pathlib import Path
import re
import subprocess

if __package__:
    from . import check_recovery_nvs as nvs, check_recovery_sd as sd
    from . import check_platform_stack as native, check_rust_stack as xt
    from . import check_telemetry_stack as tasks, check_recovery_drivers as drivers
else:
    import check_recovery_nvs as nvs, check_recovery_sd as sd
    import check_platform_stack as native
    import check_rust_stack as xt
    import check_telemetry_stack as tasks, check_recovery_drivers as drivers


MAIN_BYTES = 8704  # CONFIG_ESP_MAIN_TASK_STACK_SIZE + pinned IDF extra
RESERVE = 2048  # retain the recovery diagnostic threshold


def check_log_formats(image):
    # IDF 5.5.5 LOG_V1 uses literal, timestamped lines. Its ROM formatter
    # supports the integer and string subset below. An unrecognized length
    # modifier could desynchronize the remaining arguments.
    lines = re.findall(rb"[IWE] \(%lu\) %s: [^\x00]+", image)
    if not lines or any(b"%" in re.sub(rb"%(?:%|[scp]|[0-9]*l?[duxX])", b"", line)
                        for line in lines):
        raise ValueError("unrecognized recovery log format")


class RecoveryFrame(native.Frame):
    # In the SHA-locked ROM, uart_tx_one_char selects either the literal
    # USB Serial/JTAG port (4) or the result of ets_get_printf_channel.
    # These are the only callers allowed to rely on that channel. Reject
    # other entries, even if reached through a different ROM veneer.
    # uart_tx_wait_idle also calls flush, guarded by port < 3 in ROM.
    USB_CALLS = {0x40048804: {0x40048c4b, 0x40048c69},
                 0x40048bf4: {0x40048c56, 0x40048c8b}}

    def indexed(self, base):
        if self.name == "esp_restart" and base == self.tables["handlers", 0]:
            return base  # all five slots share the same target set
        return sd.indexed(self.name, base, self.tables)

    def check_arguments(self, targets, facts, pc):
        if (targets & self.tables[drivers.SEARCH, -1]
                and pc not in self.tables[drivers.SEARCH, -2]):
            raise ValueError(f"unverified GDMA configuration at {pc:#x}")
        for target in targets & self.USB_CALLS.keys():
            if pc not in self.USB_CALLS[target]:
                raise ValueError(f"unverified ROM output channel at {pc:#x}")
        super().check_arguments(targets, facts, pc)

    def initial(self):
        return sd.initial(self.name) or drivers.dma_initial(self.name) or super().initial()

    def return_value(self, targets):
        if targets == self.tables["_getenv_r", 0]:
            return frozenset([0])
        if any(targets == self.tables[name, 0] for name in sd.GET_VFS):
            return frozenset([sd.VFS])
        if self.name == "spi_bus_initialize" and targets == self.tables["calloc", 0]:
            return "heap_or_null"
        return super().return_value(targets)

    def private_spill(self, slot, value):
        # ROM ETS formatter spills its putc callback separately from
        # the 32-byte integer conversion buffer starting at offset 0.
        if self.name == "ets_vprintf" and slot == 52 and value == frozenset([0x40043cc4]):
            return True
        return super().private_spill(slot, value)

    def compute(self, op, args, facts):
        return sd.compute(self.name, op, args, facts) or super().compute(op, args, facts)

    def fixed_branch(self, pc, op, args, facts):
        # OTG (3) is unreachable. Include both USB and UART in flush.
        if pc in (0x40048809, 0x40048bfa):
            return True
        if pc == 0x40048815:
            return False
        return sd.branch(self.name, op, args, facts)


class Recovery(native.Platform):
    frame_type = RecoveryFrame

    def rom_body(self, address):
        pc = super().rom_body(address)
        if pc != address and pc in (*RecoveryFrame.USB_CALLS, 0x40043d8c, 0x4004e5f0):
            raise ValueError("unverified entry to ROM formatter")
        return pc

    def bind_rom(self):
        # Recovery uses the USB console. CPU1 installs the ROM UART
        # formatter and selects port 4. The second channel and ROM lock
        # hooks retain reset values. No runtime replacement is supported.
        native.ble._require(native.ble._instructions(
            self, "call_start_cpu1",
            {self.by_name["esp_rom_install_uart_printf"][0]: "install",
             0x400006c0: "select"}),
            "call8 install|movi a10,4|l32r a8,select|callx8 a8", "recovery console")
        self.tables[0x3fcef754, 0] = {0x40043ce8}
        for slot in (0x3fcef750, 0x3fcef74c, 0x3fcef748):
            self.tables[slot, 0] = {0}
        self.inputs[0x40043d8c] = {"a2": frozenset([0x40043cc4])}
        drivers.bind_cache(self)

    def bind_log(self):
        # The logger keeps the original installation for the entire boot.
        # The IDF copy of ets_vprintf is separate from the ROM routine.
        check_log_formats(Path(self.elf).read_bytes())
        if {"esp_log_set_vprintf", "esp_rom_install_channel_putc"} & self.by_name.keys():
            raise ValueError("mutable recovery log target")
        for variable, expected in (("esp_log_vprint_func", self.by_name["esp_rom_vprintf"][0]),
                                   ("_putc1", 0x400006b4),
                                   ("_putc2", self.by_name["esp_rom_output_noop"][0])):
            slot, length = self.by_name[variable]
            if length != 4 or self._word(self.elf, slot) != expected:
                raise ValueError(f"unrecognized log dispatch through {variable}")
            self.tables[slot, 0] = {expected}
        output = self.by_name["esp_rom_output_to_channels"][0]
        self.inputs[self.by_name["ets_vprintf"][0]] = {"a2": frozenset([output])}

    def bind_restart(self):
        # IDF registers a single timekeeping callback before app_main.
        register = self.by_name["esp_register_shutdown_handler"][0]
        sync = self.by_name["esp_sync_timekeeping_timers"][0]
        handlers, length = self.by_name["shutdown_handlers"]
        listing = subprocess.check_output([self.objdump, "-d", self.elf], text=True)
        if (length != 20 or not re.search(rf"^{handlers:x} 00000014 b shutdown_handlers$",
                                         self.listing, re.M)
                or len(re.findall(rf"\b{register:x} <esp_register_shutdown_handler>", listing)) != 2):
            raise ValueError("unverified shutdown registration")
        instructions = native.ble._instructions
        require = native.ble._require
        require(instructions(self, "esp_timer_impl_init_system_time",
                             {register: "register", sync: "sync"}),
                "l32r a10,sync|call8 register", "timekeeping")
        require(instructions(self, "esp_restart", {handlers: "list"}),
                "l32r a8,list|addx4 a8,a7,a8|l32i a8,a8,0|beqz a8|callx8 a8|"
                "addi a7,a7,-1|bgez a7", "recovery shutdown")
        self.tables["handlers", 0] = frozenset([handlers])
        self.tables[handlers, 0] = {sync}
        self.noreturn.add(self.by_name["esp_restart_noos"][0])

        # Even the ROM watchdog's bad-stage fallback must reach the IDF
        # abort handler through the actual boot-time newlib syscall table.
        table, length = self.by_name["s_stub_table"]
        abort = self.by_name["abort"][0]
        if length != 156 or self._word(self.elf, table + 20) != abort:
            raise ValueError("unverified ROM abort syscall")
        require(instructions(self, "esp_setup_newlib_syscalls",
                             {0x3fceffd4: "slot", table: "table"}),
                "l32r a8,slot|l32r a9,table|s32i a9,a8,0", "newlib syscall table")
        self.tables[0x3fceffd4, 0] = {table}
        for offset in (0, 4, 8, 12, 16, 20):
            self.tables[table, offset] = {self._word(self.elf, table + offset)}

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

        power = table("power_io", None, "sd_power_read_register", "sd_power_write_register")
        for entry in ("coffee_recovery_enable_core_s3_sd_power", "read_register", "write_if_changed"):
            bind(entry, "a2", power)
        self.noreturn.update(location(name)[0] for name in (
            "esp_restart", "recovery_error", "transaction_error", "run_usb_poc_recovery"))
        self.required_dispatches = set(self.inputs)
        super().bind_tables()
        self.bind_rom()
        drivers.bind_dma(self, native.ble)
        drivers.bind_flash(self, native.ble)
        nvs.bind(self, native.ble)
        sd.bind(self, native.ble)
        self.noreturn.update(location(name)[0] for name in
                             ("__wrap___cxa_allocate_exception", "__wrap___cxa_throw"))
        self.bind_log()
        self.bind_restart()
        # SPI passes fields of an allocated bus object. Check every
        # alignment call before excluding the NULL logging path.
        self.tables["calloc", 0] = {location("heap_caps_calloc")[0]}
        self.inputs[location("esp_cache_get_alignment")[0]] = {"a3": "nonnull"}
        # Mbed TLS stores the zeroizer target in a volatile pointer in flash.
        slot, size = location("memset_func")
        memset = self._word(self.elf, slot)
        if not (0x3c000000 <= slot < 0x3e000000 and size == 4
                and xt.ROM_LEAVES.get(memset, (None,))[0] == "memset"):
            raise ValueError("unexpected recovery zeroizer")
        self.tables[slot, 0] = {memset}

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
    root = owner.by_name["app_main"][0]
    depth = owner.bound(root)
    if not owner.required_dispatches <= owner.edges.keys():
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
        "external": {}, "external_allowance_bytes": 0,
    }
    verify(rust)


def verify(rust):
    data = rust["recovery"]
    prefix = data["prefix"]
    if (set(prefix) != {"main_task", "vPortTaskWrapper"}
            or any(type(f) is not int or f < 16 or f % 16 for f in prefix.values())
            or available(prefix) != data["available_bytes"]
            or data["external"] != {} or data["external_allowance_bytes"] != 0):
        raise ValueError("incorrect recovery task reservation")
    known = dict(rust["rom_leaf_bytes"])
    known.update({hex(body): frame for _, body, frame in xt.ROM_LEAVES.values()})
    known.update({a: node["peak_bytes"] for a, node in rust["functions"].items()
                  if node["name"] in xt.RECOVERY_ROOTS
                  and node["name"] not in rust["retained_at_callback_bytes"]})
    graph = data["functions"]
    # Check each entry separately. Reaching a shared driver through the
    # other entry cannot establish coverage of a missing transfer.
    def walk(nodes, start):
        work = [start]
        seen = set()
        while work:
            pc = work.pop()
            if pc in nodes and pc not in seen:
                seen.add(pc)
                work.extend(nodes[pc]["callees"])
        return seen

    owners = {}
    expanded = set()
    for entry, drivers in xt.RECOVERY_CALLERS.items():
        root, = [pc for pc, node in graph.items() if node["name"] == entry]
        owners[entry] = root
        callers = walk(rust["functions"], root)
        direct = {name for pc in callers
                  for name in rust["functions"][pc]["platform_callees"].values()}
        if direct != drivers:
            raise ValueError(f"incomplete driver coverage for {entry}")
        reached = walk(graph, root)
        expanded.update(reached)
        effects = {graph[pc]["name"] for pc in reached}
        required = {"mbedtls_sha256_update", "mbedtls_sha256_finish", "vfs_fat_read", "vTaskDelay"}
        if entry == "coffee_recover_slots":
            required.update({"esp_partition_write", "esp_partition_erase_range",
                             "esp_ota_set_boot_partition", "nvs::NVSHandleSimple::commit()"})
        elif entry == "coffee_recover_sd":
            # Require both digest passes and every phase of the
            # transaction, including abort, below the SD entry.
            required.update({"coffee_ota_journal_load_detailed", "coffee_ota_journal_write",
                             "vfs_fat_fsync", "esp_ota_begin", "esp_ota_write", "esp_ota_abort",
                             "esp_ota_end", "esp_ota_set_boot_partition", "esp_image_verify",
                             "esp_partition_read", "coffee::ota::image::verify",
                             "<coffee::ota::identity::Scanner>::feed"})
            if not any(n.startswith("<coffee::ota::Plan>::execute::<") for n in effects):
                raise ValueError("unverified SD journal execution")
        if missing := required - effects:
            raise ValueError(f"missing I/O below {entry}: {sorted(missing)}")

    for pc, node in rust["functions"].items():
        imports = node["platform_callees"]
        if pc in graph or imports:
            actual = graph.get(pc, {})
            if (node["name"] != actual.get("name")
                    or node["frame_bytes"] != actual.get("frame_bytes")
                    or set(actual["callees"]) != set(node["callees"]) | imports.keys()):
                raise ValueError(f"inconsistent recovery bridge at {pc}")
        for target, name in imports.items():
            if (pc not in expanded or target not in expanded or target in rust["functions"]
                    or graph[target]["name"] != name):
                raise ValueError(f"unverified recovery driver {name}")
    for a, node in sorted(graph.items(), key=lambda item: item[1]["peak_bytes"]):
        frame = node["frame_bytes"]
        extra = 32 if node["name"] == "s_i2c_start_end_command" else 0
        if (a in known or type(frame) is not int or frame < 16 + extra or frame % 16
                or node["dynamic_bytes"] != extra or any(c not in known for c in node["callees"])):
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
    if not graph.keys() | roots <= reachable:
        raise ValueError("detached recovery graph")
    required = {
        "gdma_ahb_hal_start_with_desc", "spi_flash_chip_winbond_erase_sector",
        "esp_sync_timekeeping_timers", "esp_restart_noos", "nvs::NVSHandleSimple::commit()",
        "sdspi_host_do_transaction", "esp_rom_vprintf", "ets_write_char_uart",
        "s_i2c_start_end_command", "vfs_fat_fsync", "vfs_fat_read", "vfs_fat_write",
    }
    if missing := required - {node["name"] for node in graph.values()}:
        raise ValueError(f"incomplete recovery driver coverage: {sorted(missing)}")
    if (graph[start]["name"] != "app_main" or known[start] != data["depth_bytes"]
            or known[start] > available(prefix)):
        raise ValueError("insufficient recovery stack")
    print(f"Recovery app_main: {len(graph)} functions, {known[start]} of "
          f"{available(prefix)} B with no SDK subtree allowances.")
    for name, pc in owners.items():
        print(f"{name} uses {known[pc]} B including drivers.")
    print(f"The full recovery entry leaves {available(prefix) - known[start]} B.")
