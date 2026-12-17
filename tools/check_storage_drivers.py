"""Bind the main storage task's synchronous SD, FAT, hashing and NVS calls."""

import re

if __package__:
    from . import check_recovery_sd as sd
else:
    import check_recovery_sd as sd


# Each operation is charged underneath the storage caller's retained
# frames. The linker resolves access and closedir to their VFS aliases.
FILE_CAP = 3072
FILES = {
    "fopen", "fclose", "fread", "fwrite", "fseek", "ftell", "fflush", "fsync",
    "stat", "rename", "unlink", "esp_vfs_access", "mkdir", "opendir", "readdir",
    "esp_vfs_closedir", "esp_vfs_fat_sdspi_mount", "spi_bus_initialize",
    "esp_vfs_fat_info", "sdmmc_get_status", "esp_vfs_fat_sdcard_unmount",
    "mbedtls_sha256_finish", "mbedtls_sha256_update", "esp_partition_read",
}
NVS = {"coffee_usb_ota_poc_nvs_" + k for k in (
    "diagnostic_write", "diagnostics_read", "load", "persist")}
ROOTS = FILES | NVS
CARD_SEND = {
    "sdmmc_send_app_cmd", "sdmmc_get_status", "sdmmc_write_sectors_dma",
    "sdmmc_read_sectors_dma", "sdmmc_erase_sectors", "sdmmc_init_io",
    "sdmmc_enter_higher_speed_mode$part$0",
}


ADMISSION = "run_admission(coffee_shot_store_t*, coffee_shot_event_t const*, coffee_shot_loss_t const*)"
TASK = "coffee_storage_task"
RESERVE = 2048
WATCH = "coffee_watch_task"
RESTART = {"esp_log", "esp_restart"}
RECEIVER = "coffee_body_task"
SOCKETS = {"lwip_recv", "select"}

# End the application walk only at these named library entries. A new
# interface is an error until its body or boundary is reviewed. The checked
# entry frame is a lower bound. The receipt gives the maximum permitted
# complete subtree at each such edge, including callbacks into the VFS.
SQL = {"sqlite3_" + name for name in (
    "bind_blob", "bind_double", "bind_int", "bind_int64", "bind_null", "bind_text",
    "clear_bindings", "close", "column_blob", "column_bytes", "column_double",
    "column_int", "column_int64", "column_text", "column_type", "config", "db_config",
    "errmsg", "exec", "extended_errcode", "finalize", "initialize",
    "open_v2", "prepare_v2", "reset", "shutdown", "step", "table_column_metadata",
    "vfs_register",
)}
# Deleting the socket receiver can run lwIP's pthread semaphore destructor.
# The zero-TLS argument for the display and radio paths does not apply here.
OPEN = SQL | RESTART | {"vTaskDeleteWithCaps"}

DISPATCH = "(anonymous namespace)::storage_dispatch(void*, StorageTurn*)"


def bind_ota(owner):
    """Follow both OTA tables and verify the actual input at every call."""
    def address(name):
        candidates = [a for n, (a, size) in owner.by_name.items()
                      if n == name or n.startswith("(anonymous namespace)::" + name + "(")]
        if len(candidates) != 1:
            raise ValueError(f"unverified storage symbol {name}")
        return candidates[0]

    def ops(label, names):
        addr, size = owner.by_name["(anonymous namespace)::" + label]
        expected = [address(k) if k else 0 for k in names]
        if (size != 24 or not 0x3c000000 <= addr < 0x3e000000 or
                owner.words(owner.elf, addr, size) != expected):
            raise ValueError(f"unverified table {label}")
        for i, method in enumerate(expected):
            if method:
                owner.tables[addr, i * 4] = {method}
        return addr

    main = ops("kMainOtaOps", ("persist_ota_record", "verify_ota_file", None, None, None, None))
    confirm = ops("kConfirmOtaOps", ("persist_ota_record", None, None, None, None,
                                    "mark_running_image_valid"))
    for entry, register, target in (
            ("coffee_ota_confirm_running_main", "a4", confirm),
            ("coffee_ota_record_set_backup", "a5", main),
            ("coffee_ota_find_release_id", "a2", address("read_ota_image_file")),
            ("coffee_usb_ota_poc_activate_from_main", "a4", address("usb_ota_poc_select_recovery"))):
        owner.inputs[address(entry)] = {register: frozenset([target])}


def boundaries(owner, xt, entries=OPEN):
    """Record the real linked ENTRY at each explicitly open interface."""
    result = {}
    for name in sorted(entries):
        address, size = owner.by_name[name]
        if address in owner.edges or address in owner.leaves:
            raise ValueError(f"{name} already reached outside the storage walk")
        block = owner._blocks(owner.elf, address + size)
        first = xt.INSTRUCTION.match(block(address).splitlines()[0])
        if not first or first[3] != "entry" or int(first[1], 16) != address:
            raise ValueError(f"unverified storage boundary {name}")
        frame = int(first[4].split(",")[1], 0)
        if owner.frames.get(address) != {frame} or frame < 16 or frame % 16:
            raise ValueError(f"unverified frame at {name}")
        owner.leaves[address] = frame
        result[hex(address)] = {"name": name, "frame_bytes": frame}
    return result


def requirements(data, available, task=TASK):
    """Longest incoming live prefix on every path from the actual task."""
    graph = data["functions"]
    entered = {data["roots"][task]["address"]: 0}
    label, expected = {
        RECEIVER: ("receiver_boundaries", SOCKETS),
        WATCH: ("storage_boundaries", RESTART),
        TASK: ("storage_boundaries", OPEN),
    }[task]
    # Each parent has strictly greater peak than its children in the checked
    # positive-frame DAG. All incoming costs settle before we propagate them.
    for pc in sorted(graph, key=lambda a: -graph[a]["peak_bytes"]):
        if pc not in entered:
            continue
        node = graph[pc]
        next_depth = entered[pc] + node["frame_bytes"]
        for target in node["callees"]:
            entered[target] = max(entered.get(target, 0), next_depth)

    limits = {}
    for pc, entry in data[label].items():
        name = entry["name"]
        if name not in expected:
            if pc in entered:
                raise ValueError(f"unexpected {name} call from {task}")
            continue
        if pc not in entered or available < entered[pc] + entry["frame_bytes"]:
            raise ValueError(f"missing or oversized {task} entry {name}")
        limits[name] = available - entered[pc]
    if set(limits) != expected:
        raise ValueError(f"unverified {task} entry set")
    return limits


def initial(name):
    if name == "unmount_card_core":
        return {"a3": frozenset([sd.CARD])}
    if name == "spi_bus_lock_bg_request":
        return {"a2": frozenset([sd.LOCK_DEV])}
    if name == "spi_device_polling_end":
        return {"a2": frozenset([sd.DEVICE])}
    if name == "_ftello_r":
        return {"a3": frozenset([sd.FILE])}
    if name in CARD_SEND or name.startswith("sdmmc_send_cmd_"):
        return {"a2": frozenset([sd.CARD])}
    return sd.initial(name)


def indexed(frame, base):
    if base == frame.tables["descriptor", 0]:
        return base
    if frame.name == "spi_device_polling_end" and base == frozenset([sd.SPI]):
        return base
    return sd.indexed(frame.name, base, frame.tables)


def result(frame, targets):
    t = frame.tables
    if targets == t["_getenv_r", 0]:
        return frozenset([0])
    if targets == t["get_vfs_for_path", 0]:
        return frozenset([sd.VFS])
    if frame.name == "spi_bus_initialize" and targets == t["calloc", 0]:
        return "heap_or_null"
    return None


def compute(name, op, args, facts):
    # sdspi_mount optionally copies the 104-byte host on the stack to
    # substitute the selected device slot. All function pointers survive.
    if name == "esp_vfs_fat_sdspi_mount" and op == "mov.n" and args == ["a3", "a1"]:
        return frozenset([sd.CARD])
    return sd.compute(name, op, args, facts)


def branch(name, op, args, facts):
    if (name == "sdmmc_enable_hs_mode_and_check" and op == "bltu"
            and facts.get(args[0]) == frozenset([20000])
            and facts.get(args[1]) == frozenset([10000])):
        return False
    return sd.branch(name, op, args, facts)


def private_spill(name, slot, value):
    # Address-taken words are the DMA allocation outputs at 16 and 20.
    # The card pointer is saved separately across the alignment calls.
    return (name == "sdmmc_read_sectors" and slot in (32, 44)
            and value == frozenset([sd.CARD]))


def bind(owner, rules):
    bind_ota(owner)

    def addr(key):
        return owner.by_name[key][0]

    names = {a: n for n, (a, _) in owner.by_name.items()}
    names.update({0x400011f4: "copy", 0x400011e8: "zero", 0x3fceffd4: "stub",
                  addr("malloc"): "malloc", addr("spi_bus_add_device"): "add"})

    def require(fn, pattern):
        rules._require(rules._instructions(owner, fn, names, blocks=True), pattern, fn)

    t = owner.tables
    slot, size = owner.by_name["memset_func"]
    if not (0x3c000000 <= slot < 0x3e000000 and size == 4 and owner._word(owner.elf, slot) == 0x400011e8):
        raise ValueError("unverified SHA zeroizer")
    t[slot, 0] = {0x400011e8}
    t["calloc", 0] = {addr("heap_caps_calloc")}
    owner.inputs[addr("esp_cache_get_alignment")] = {"a3": "nonnull"}
    for fn in ("esp_ipc_call_blocking", "esp_ipc_call_and_wait", "esp_ipc_call_and_wait$part$0"):
        if fn in owner.by_name:
            owner.inputs[addr(fn)]["a3"] |= {addr("ipc_isr_reg_to_core")}

    # The ROM strdup veneer calls the newlib table installed on startup.
    table, size = owner.by_name["s_stub_table"]
    require("esp_setup_newlib_syscalls",
            "l32r a8,stub|l32r a9,s_stub_table|l32r a10,__sglue|s32i a9,a8,0")
    t[0x3fceffd4, 0] = {table}
    for i, method in enumerate(("__getreent", "_malloc_r", "_free_r", "_realloc_r", "_calloc_r", "abort")):
        if size != 156 or owner._word(owner.elf, table + i * 4) != addr(method):
            raise ValueError("unverified newlib ROM dispatch")
        t[table, i * 4] = {addr(method)}

    # The board's environment starts empty. M5's RTC temporarily selects
    # GMT0, restores/unsets it before worker startup and is never rerun
    # by the application. No workspace native TZ mutation is supported.
    require("esp_setup_newlib_syscalls",
            "l32r a8,malloc|callx8 a8|l32r a8,environ|s32i a10,a8,0|bnez a10|"
            "l32r a8,abort|callx8 a8|movi a8,0|s32i a8,a10,0")
    rtc = "m5::RTC_Class::setSystemTimeFromRtc(timezone*)"
    require(rtc, "or a10,a6,a6|l32r a8,unsetenv|callx8 a8")
    t["_getenv_r", 0] = {addr("_getenv_r")}
    sd.bind_streams(owner, rules)

    # All file handles are for /sd on the mounted FAT instance. In the
    # main build the compiler inlines get_vfs_for_fd into the syscalls.
    require("esp_vfs_fat_register_cfg",
            "l32r a11,s_vfs_fat|l32i a10,a7,0|mov a13,a6|movi a12,10|"
            "l32r a8,esp_vfs_register_fs|callx8 a8")
    t["get_vfs_for_path", 0] = {addr("get_vfs_for_path")}
    t["descriptor", 0] = frozenset([addr("s_vfs")])
    t[addr("s_vfs"), 0] = {sd.VFS}
    sd.bind_fat_tables(owner)

    mount = "(anonymous namespace)::initialize_storage(ShotStorage&, bool)"
    code = owner._body(mount, blocks=True)
    literal = code[code.index(("movi", "a12,104")) - 1]
    pool = re.match(r"a11,.*\(([0-9a-f]+) ", literal[1])
    if literal[0] != "l32r" or not pool or not 0x3c000000 <= int(pool[1], 16) < 0x3e000000:
        raise ValueError("unverified SD host initializer")
    host = int(pool[1], 16)
    names[host] = "host"
    require(mount, "l32r a11,host|movi a12,104|or a10,a1,a1|l32r a8,copy|callx8 a8|"
            "movi a8,16|addmi a8,a8,0x2700|movi a12,36|movi a11,0|addi a10,a1,124|s32i a8,a1,8")
    require(mount, "mov a11,a1|s32i a8,a1,196|l32r a8,esp_vfs_fat_sdspi_mount|callx8 a8")
    require("sdmmc_card_init", "movi a12,104|mov a11,a2|mov a10,a3|l32r a8,copy|callx8 a8")
    require("esp_vfs_fat_sdspi_mount",
            "mov a11,a3|movi a12,104|mov a10,a1|l32r a8,copy|callx8 a8|mov a3,a1|s32i a4,a1,4")
    for index, value in enumerate(owner.words(owner.elf, host, 104)):
        if index != 1:
            t[sd.CARD, 4 * index] = {10000 if index == 2 else value}
    ops, = (a for a, (s, n) in owner.symbols.items() if s == 20 and n.startswith("sdmmc_impl"))
    names[ops] = "ops"
    require("coffee_idf_ff_diskio_register_sdmmc", "l32r a11,ops|movi a9,0|s8i a9,a8,0|"
            "call8 coffee_idf_ff_diskio_register")
    t["s_impls", 0] = {addr("s_impls")}
    t[addr("s_impls"), 0] = {ops}
    for index, fn in enumerate(owner.words(owner.elf, ops, 20)):
        t[ops, 4 * index] = {fn}

    # Both SDSPI device creators clear all twelve words, including
    # pre/post callback pointers. The IDF device keeps the full copy.
    require("sdspi_host_set_card_clk",
            "mov a9,a1|movi a10,0|movi a8,12|loop a8|s32i a10,a9,0|addi a9,a9,4|"
            "l16ui a8,a2,16|l32i a10,a2,0|s16i a8,a1,8|movi a8,-1|addi a12,a2,4|"
            "s32i a8,a1,28|mov a11,a1|movi a8,4|s32i a3,a1,16|s32i a8,a1,36|l32r a8,add|callx8 a8")
    require("sdspi_host_init_device",
            "mov a9,a1|movi a11,0|movi a8,12|loop a8|s32i a11,a9,0|addi a9,a9,4|"
            "l32r a8,?|addi a12,a7,4|s32i a8,a1,16|movi a8,-1|s32i a8,a1,28|"
            "movi a8,4|mov a11,a1|s16i a13,a1,8|s32i a8,a1,36|l32r a8,add|callx8 a8")
    require("spi_bus_add_device", "mov a11,a3|movi a12,48|addi a10,a6,12|l32r a8,copy|callx8 a8")
    t[sd.DEVICE, 116] = {sd.SPI}
    t[sd.SPI, 4] = {sd.DEVICE}
    t[sd.DEVICE, 52] = {0}
    t[sd.DEVICE, 56] = {0}
