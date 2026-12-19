"""Trace the mounted SD card, FAT partition and newlib streams in recovery."""
import re

FILE, VFS, CARD = -40, -41, -42
LOCK_DEV, LOCK_BUS, SPI, DEVICE = -43, -44, -45, -46
STREAMS = {"__sfvwrite_r", "_fclose_r", "_fseeko_r", "__sflush_r", "__srefill_r"}
GET_VFS = ("get_vfs_for_fd", "get_vfs_for_path")
CARD_METHODS = {
    "sdmmc_io_enable_int", "sdmmc_init_mmc_read_ext_csd", "sdmmc_enter_higher_speed_mode",
    "sdmmc_init_host_bus_width", "sdmmc_init_host_frequency", "sdmmc_init_ocr",
    "sdmmc_do_timing_tuning", "call_host_deinit", "sdmmc_send_cmd", "sdmmc_fix_host_flags",
    "sdmmc_init_sd_timing_tuning", "sdmmc_enable_hs_mode_and_check",
    "sdmmc_send_cmd_send_op_cond", "sdmmc_write_sectors", "sdmmc_read_sectors",
}


def initial(name):
    if name in STREAMS:
        return {"a3": frozenset([FILE])}
    if name == "esp_vfs_fat_sdspi_mount":
        return {"a3": frozenset([CARD])}
    if name == "sdmmc_card_init":
        return {"a2": frozenset([CARD]), "a3": frozenset([CARD])}
    if name in CARD_METHODS:
        return {"a2": frozenset([CARD])}
    if name in ("req_core", "acquire_core", "acquire_end_core"):
        return {"a2": frozenset([LOCK_DEV])}
    if name == "spi_new_trans":
        return {"a2": frozenset([DEVICE])}
    if name == "spi_post_trans":
        return {"a2": frozenset([SPI])}
    return {}


def indexed(name, base, tables):
    if name == "spi_post_trans" and base == frozenset([SPI]):
        return base
    if name.startswith("coffee_idf_ff_disk_") and base == tables["s_impls", 0]:
        return base
    return None


def integer(value):
    if isinstance(value, frozenset) and len(value) == 1:
        v = next(iter(value))
        if 0 <= v < 0x80000000:
            return v
    return None


def compute(name, op, args, facts):
    if name == "sdmmc_card_init" or name in CARD_METHODS:
        if op in ("movi.n", "movi"):
            return frozenset([int(args[1], 0) & 0xffffffff])
        if op == "and":
            a, b = [integer(facts.get(k)) for k in args[1:]]
            if a is not None and b is not None:
                return frozenset([a & b])
    return None


def branch(name, op, args, facts):
    if name != "sdmmc_card_init" and name not in CARD_METHODS:
        return None
    value = integer(facts.get(args[0]))
    if value is None:
        return None
    if op in ("beqz", "beqz.n", "bnez", "bnez.n"):
        return (value != 0) == op.startswith("bnez")
    if op in ("bbsi", "bbci"):
        return bool(value & (1 << int(args[1], 0))) == (op == "bbsi")
    if op in ("bge", "blt") and (b := integer(facts.get(args[1]))) is not None:
        return (value >= b) == (op == "bge")
    return None


def bind_streams(owner, rules):
    def addr(name):
        return owner.by_name[name][0]

    def require(fn, labels, pattern):
        rules._require(rules._instructions(owner, fn, labels), pattern, fn)

    methods = ["__sread", "__swrite", "__sseek", "__sclose"]
    require("_fopen_r", {addr(n): n for n in methods},
            "l32r a8,__sread|sext a7,a7,15|s32i a8,a2,36|"
            "l32r a8,__swrite|s16i a5,a2,14|s32i a8,a2,40|"
            "l32r a8,__sseek|s16i a7,a2,12|s32i a8,a2,44|"
            "l32r a8,__sclose|s32i a2,a2,32|s32i a8,a2,48")
    for slot, method in enumerate(methods, 9):
        owner.tables[FILE, 4 * slot] = {addr(method)}
    owner.inputs[addr("_fwalk_sglue")] = {"a3": frozenset([addr("_fflush_r"), addr("lflush")])}


def bind_fat_tables(owner):
    fat = owner.by_name["s_vfs_fat"][0]
    owner.tables[VFS, 4] = {fat}
    for name in ("s_vfs_fat", "s_vfs_fat_dir"):
        base, length = owner.by_name[name]
        for index, value in enumerate(owner.words(owner.elf, base, length)):
            owner.tables[base, 4 * index] = {value}


def bind(owner, rules):
    def addr(name):
        return owner.by_name[name][0]

    def require(fn, labels, pattern):
        rules._require(rules._instructions(owner, fn, labels), pattern, fn)

    bind_streams(owner, rules)
    owner.inputs[addr("print_buffer")] = {"a7": frozenset([addr("log_buffer_hex_line")])}
    for fn in ("esp_ipc_call_blocking", "esp_ipc_call_and_wait"):
        cfg = owner.inputs[addr(fn)]
        cfg["a3"] = cfg["a3"] | {addr("ipc_isr_reg_to_core")}

    # Recovery never installs environment entries. The linked libc
    # initializer allocates an empty vector, so TZ parsing is unreachable.
    if any(n in owner.listing for n in ("setenv", "putenv", "clearenv")):
        raise ValueError("unverified recovery environment")
    require("esp_setup_newlib_syscalls", {addr("environ"): "env", addr("malloc"): "malloc"},
            "movi a10,4|l32r a8,malloc|callx8 a8|l32r a8,env|s32i a10,a8,0|bnez a10")
    owner.tables["_getenv_r", 0] = {addr("_getenv_r")}

    fat = addr("s_vfs_fat")
    require("esp_vfs_fat_register_cfg", {fat: "fat", addr("esp_vfs_register_fs"): "register"},
            "movi a12,10|l32r a11,fat|l32i a10,a2,0|call8 register")
    for fn in GET_VFS:
        owner.tables[fn, 0] = {addr(fn)}
    bind_fat_tables(owner)

    setup = owner._body("mount_sd")
    literal = re.match(r"a11, .*\(([0-9a-f]+) ", setup[2][1])
    if not literal or not 0x3c000000 <= int(literal[1], 16) < 0x3e000000:
        raise ValueError("unverified SDSPI host")
    host = int(literal[1], 16)
    require("mount_sd", {host: "host", 0x400011f4: "copy"},
            "movi a12,104|l32r a11,host|mov a10,a1|l32r a8,copy|callx8 a8")
    require("mount_sd", {addr("esp_vfs_fat_sdspi_mount"): "mount"},
            "or a11,a1,a1|l32r a10,?|call8 mount")
    require("mount_sd", {10000: "freq"}, "l32r a8,freq|s32i a8,a1,8")
    require("sdmmc_card_init", {0x400011f4: "copy"},
            "movi a12,104|mov a11,a2|mov a10,a3|l32r a8,copy|callx8 a8")
    for index, callback in enumerate(owner.words(owner.elf, host, 104)):
        if index != 1:  # mount selects the runtime device slot
            owner.tables[CARD, 4 * index] = {10000 if index == 2 else callback}

    ops, = (a for a, (s, n) in owner.symbols.items() if s == 20 and n.startswith("sdmmc_impl"))
    require("coffee_idf_ff_diskio_register_sdmmc", {ops: "ops",
            addr("coffee_idf_ff_diskio_register"): "register"}, "l32r a11,ops|call8 register")
    owner.tables["s_impls", 0] = {addr("s_impls")}
    owner.tables[addr("s_impls"), 0] = {ops}
    for index, fn in enumerate(owner.words(owner.elf, ops, 20)):
        owner.tables[ops, 4 * index] = {fn}

    # All SDSPI devices, including clock changes, use the same zeroed
    # pre/post callback words. Account for the SPI bus IRQ controls.
    require("configure_spi_dev", {0x400011e8: "zero", addr("spi_bus_add_device"): "add"},
            "movi a12,48|movi a11,0|or a10,a1,a1|l32r a8,zero|callx8 a8|"
            "l16ui a8,a2,16|s16i a8,a1,8|s32i a3,a1,16|movi a8,-1|s32i a8,a1,28|"
            "movi a8,4|s32i a8,a1,36|add a12,a2,a8|mov a11,a1|l32i a10,a2,0|call8 add")
    require("spi_bus_add_device", {0x400011f4: "copy"},
            "movi a12,48|or a11,a3,a3|addi a10,a6,12|l32r a8,copy|callx8 a8")
    owner.tables[SPI, 4] = {DEVICE}
    owner.tables[DEVICE, 52] = {0}
    owner.tables[DEVICE, 56] = {0}
    bind_spi_lock(owner, rules)


def bind_spi_lock(owner, rules, *, main=False):
    def addr(name):
        return owner.by_name[name][0]

    enable = addr("spi_bus_intr_enable")
    disable = addr("spi_bus_intr_disable")
    install = "spi_bus_lock_set_bg_control"
    caller = "spi_bus_add_device" if main else "spi_master_init_driver"
    code = rules._instructions(owner, caller, {
        enable: "enable", disable: "disable", addr(install): "set"})
    suffix = "mov a13,a5|l32r a8,set|callx8 a8" if main else "call8 set"
    rules._require(code, "l32r a12,disable|l32r a11,enable|" + suffix, "SPI interrupt control")
    rules._require(rules._instructions(owner, install, {}),
                   "s32i a3,a2,36|s32i a4,a2,40", "SPI interrupt callbacks")
    owner.tables[LOCK_DEV, 4] = {LOCK_BUS}
    owner.tables[LOCK_BUS, 36] = {enable}
    owner.tables[LOCK_BUS, 40] = {disable}
