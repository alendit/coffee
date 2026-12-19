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
    "fgetc", "fputc", "fileno", "remove",
    "fopen", "fclose", "fread", "fwrite", "fseek", "ftell", "fflush", "fsync",
    "stat", "rename", "unlink", "esp_vfs_access", "mkdir", "opendir", "readdir",
    "esp_vfs_closedir", "esp_vfs_fat_sdspi_mount", "spi_bus_initialize",
    "esp_vfs_fat_info", "sdmmc_get_status", "esp_vfs_fat_sdcard_unmount",
    "mbedtls_sha256_finish", "mbedtls_sha256_update", "esp_partition_read",
}
NVS = {"coffee_kv_open", "coffee_kv_blob", "nvs_get_u64", "nvs_set_blob",
       "nvs_set_u64", "nvs_commit", "nvs_close"}
ROOTS = FILES | NVS
CARD_SEND = {
    "sdmmc_send_app_cmd", "sdmmc_get_status", "sdmmc_write_sectors_dma",
    "sdmmc_read_sectors_dma", "sdmmc_erase_sectors", "sdmmc_init_io",
    "sdmmc_enter_higher_speed_mode$part$0",
}


TASK = "coffee_storage_task"
DRIVER = "coffee_start_storage::driver"
RESERVE = 2048
WATCH = "coffee_watch_task"
# Two sibling calls in app_main, before MicroPython creates mp_task.
MAIN_BYTES = 4096
TRIAL = "coffee_usb_ota_poc_test_hold_if_requested"
START = "coffee_ota_watchdog_start"
STARTUP = {START: "start", TRIAL: "trial"}
RESTART = {"vprintf", "esp_restart"}
RECEIVER = "coffee_body_task"
SOCKETS = {"lwip_recv", "lwip_select"}

# A concurrent close can leave the last release to the socket user.
# Draining a listening socket can abort a pending connection via the TCP
# thread. Its per-thread semaphore allocation can log on failure. Charge
# the longest observed chain per entry, even if some conditions exclude
# each other. The separate socket graph charges one nested drain.
_DRAIN = ("done_socket", "netconn_delete", "netconn_free", "netconn_drain",
          "tcpip_api_call", "sys_thread_sem_get", "sys_thread_sem_init", "esp_log")
SOCKET_LOG = {
    "lwip_select": ("lwip_selscan", *_DRAIN),
    "lwip_recv": ("lwip_recvfrom", "tryget_socket", *_DRAIN),
}

# A receive event can release a socket while both receive routines are
# live. Check this additional target without excluding other callbacks
# or removing either routine from the conditional boundaries.
RECEIVE_LOG = ("lwip_recv", "lwip_recvfrom", "lwip_recv_tcp",
               "netconn_recv_tcp_pbuf_flags", "netconn_recv_data_tcp",
               "netconn_recv_data", "event_callback", "tryget_socket", *_DRAIN)

# Only the formatter stops at entry. For indirect calls, follow known
# targets and preserve an explicit obligation for every other target.
# Each slot identifies the linked load operands, CALLX8 offset and a
# possible callee. None of these target lists is assumed exhaustive.
SOCKET_CUTS = {"vprintf"}
SOCKET_SLOTS = {
    "netconn_recv_data": (["a8", "a7", "48"], 0x115, "event_callback"),
    "netconn_recv_data_tcp": (["a8", "a7", "48"], 0xbb, "event_callback"),
    "pbuf_free$part$0": (["a8", "a6", "16"], 0x35, "esp_pbuf_free"),
    "esp_netif_free_rx_buffer": (["a8", "a2", "52"], 9, None),
}
DRAIN = "netconn_drain"


def socket_walk(platform, xt):
    """Trace socket calls separately, with logging enabled on every path."""
    walk = platform.unguarded_walk()
    dispatch = {}

    class SocketFrame(walk.frame_type):
        def compute(self, op, args, facts):
            slot = SOCKET_SLOTS.get(self.name)
            if slot and op in ("l32i.n", "l32i") and args == slot[0]:
                return "socket_dispatch"
            return super().compute(op, args, facts)

        def socket_dispatch(self, pc):
            _, offset, target = SOCKET_SLOTS[self.name]
            start = walk.by_name[self.name][0]
            if pc != start + offset:
                raise ValueError(f"unverified socket dispatch at {pc:#x}")
            dispatch[hex(start)] = hex(pc)
            return {walk.by_name[target][0]} if target else set()

    walk.frame_type = SocketFrame
    # The offline receiver reserve charges this exact ROM callback.
    # Require the veneer, table load, frame and both dispatch instructions.
    body = walk.rom_body(0x40005628)
    if body != 0x4003f3a4 or walk._word(walk.rom, 0x40039604) != 0x3fcef944:
        raise ValueError("unverified RX recycler")
    calls = {int(m[1], 16) - body: (m[3], m[4]) for line in
             walk.read(walk.rom, body, body + 44).splitlines()
             if (m := xt.INSTRUCTION.match(line))}
    expected = {0: ("entry", "a1, 32"), 7: ("l32r", "a3, 40039604"),
                0x12: ("l32i", "a8, a3, 0"), 0x18: ("l32i", "a8, a8, 0x1b8"),
                0x1d: ("callx8", "a8"), 0x24: ("l32i", "a2, a3, 0x130"),
                0x27: ("callx8", "a2")}
    if any(pc not in calls or calls[pc][0] != op or calls[pc][1].split(" <")[0] != args
           for pc, (op, args) in expected.items()):
        raise ValueError("unverified RX recycler dispatch")
    cuts = boundaries(walk, xt, SOCKET_CUTS)
    drain = walk.by_name[DRAIN][0]
    walk.visit(drain)
    # Represent the self edge separately. socket_costs charges a second
    # activation with every descendant, including the entire logging path.
    if drain not in walk.edges[drain]:
        raise ValueError("unverified lwIP accept queue drain")
    walk.edges[drain].remove(drain)
    roots = [walk.by_name[name][0] for name in sorted(SOCKETS)]
    walk.expand(roots + sorted(walk.edges[drain]))
    functions = walk.evidence()["functions"]
    check_socket_logging(walk)
    return {"functions": functions, "cuts": cuts, "dispatch": dispatch,
            "recursive_edge": hex(drain)}


# End the application walk only at these named library entries. A new
# interface is an error until its body or boundary is reviewed. The checked
# entry frame is a lower bound. The receipt gives the maximum permitted
# complete subtree at each such edge, including callbacks into the VFS.
SQL = {"sqlite3_" + name for name in (
    "close", "column_blob", "column_text",
    "finalize",
    "open_v2", "prepare_v2", "reset", "step",
)}
OPEN = SQL | RESTART

CYCLE = "<coffee::storage::task::Storage>::cycle"
RESOURCE = "coffee::storage::resources::"
LOG_WRITER = "<coffee::storage::logs::Writer>::"
REFRESH = "coffee::storage::logs::refresh"
CAPTURE_JSON = "<coffee::transport::capture::Record>::jsonl"
RESOURCE_IO = {"coffee_file_size", "coffee_file_seek", "coffee_file_open", "coffee_file_remove",
               "fwrite", "fflush", "fileno", "fsync", "fclose", "ftell", "fgetc", "fputc", "rename"}
WORKSPACE = "<coffee::storage::worker_adapter::Workspace>::"
LAYOUT = [2048, 36744, 0]
HEALTH = "coffee::storage::health::"
SD_ADAPTERS = {
    "coffee_sd_bus", "coffee_sd_mount", "coffee_sd_info", "coffee_sd_logs",
    "coffee_sd_error_name",
    "sdmmc_get_status", "esp_vfs_fat_sdcard_unmount",
}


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


def check_socket_logging(walk):
    """Check linked edges including both application adapters."""
    chains = [*SOCKET_LOG.items(), (RECEIVE_LOG[0], RECEIVE_LOG[1:])]
    for entry, chain in chains:
        # Demand the actual adapter edge. A generic VFS dispatcher
        # would add another retained frame and indirect driver calls.
        adapter = "coffee_net_select" if entry == "lwip_select" else "coffee_net_read"
        path = (adapter, entry, *chain)
        for caller, child in zip(path, (*path[1:], "vprintf")):
            pc = walk.by_name[caller][0]
            if pc not in walk.edges:
                walk.visit(pc)
            if pc in walk.dynamic or walk.by_name[child][0] not in walk.edges[pc]:
                raise ValueError(f"unverified socket logging path from {caller} to {child}")


def live_prefixes(graph, root, prefix=0):
    """Propagate the largest sum of retained frames before each entry."""
    entered = {root: prefix}
    # Each parent has strictly greater peak than its children in the checked
    # positive-frame DAG. All incoming costs settle before we propagate them.
    for pc in sorted(graph, key=lambda a: -graph[a]["peak_bytes"]):
        if pc not in entered:
            continue
        node = graph[pc]
        next_depth = entered[pc] + node["frame_bytes"]
        for target in node["callees"]:
            entered[target] = max(entered.get(target, 0), next_depth)
    return entered


def requirements(data, available, task=TASK):
    """Longest incoming live prefix on every path from the actual task."""
    graph = data["functions"]
    label, expected = {
        RECEIVER: ("receiver_boundaries", SOCKETS),
        WATCH: ("storage_boundaries", RESTART),
        START: ("storage_boundaries", RESTART),
        TRIAL: ("storage_boundaries", {"vprintf"}),
        TASK: ("storage_boundaries", OPEN),
    }[task]
    entered = live_prefixes(graph, data["roots"][task]["address"])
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
    if targets and targets <= t.get(("copy_results", 0), set()):
        return "scalar_error"
    if (frame.name in ("sqlite3_bind_int64", "vdbeUnbind")
            and targets == t.get(("sqlite_misuse", 0))):
        return "scalar_error"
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


def verify_sd_host(owner, rules):
    """Prove that the mount receives the immutable SD driver table in a11."""
    candidates = [pc for pc, (size, name) in owner.symbols.items()
                  if name.endswith("::kStorageSdHost") and size == 104
                  and 0x3c000000 <= pc < 0x3e000000]
    if len(candidates) != 1 or owner._word(owner.elf, candidates[0] + 8) != 10000:
        raise ValueError("unverified SD host initializer")
    host, = candidates
    target = owner.by_name["esp_vfs_fat_sdspi_mount"][0]
    code = rules._instructions(owner, "coffee_sd_mount",
                               {host: "host", target: "mount"}, blocks=True)
    # No incoming branch may bypass the argument load. Reject any
    # instruction capable of changing the argument before the call.
    if any(op.startswith(("b", "j", "loop")) for op in code):
        raise ValueError("unverified SD mount branches")
    if code.count("l32r a11,host") != 1:
        raise ValueError("missing SD host pointer")
    # The intervening shift builds the 16 KiB allocation unit in a8.
    # Require the complete transfer, including the out pointer in a14.
    rules._require(code, "l32r a11,host|slli a8,a8,14|l32r a10,?|s32i a8,a1,36|"
                   "addi a14,a1,44|movi a8,0|addi a13,a1,28|mov a12,a1|s32i a8,a1,44|"
                   "l32r a8,mount|callx8 a8", "SD mount argument")
    return host


def bind(owner, rules):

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

    host = verify_sd_host(owner, rules)
    require("sdmmc_card_init", "movi a12,104|mov a11,a2|mov a10,a3|l32r a8,copy|callx8 a8")
    require("esp_vfs_fat_sdspi_mount",
            "mov a11,a3|movi a12,104|mov a10,a1|l32r a8,copy|callx8 a8|mov a3,a1|s32i a4,a1,4")
    for index, value in enumerate(owner.words(owner.elf, host, 104)):
        if index != 1:
            t[sd.CARD, 4 * index] = {value}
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
