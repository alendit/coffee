"""Verify SPI flash, cache and SHA DMA operations on the ESP32-S3."""
import re

# Abstract identities of initialized SDK objects. These cannot collide
# with addresses or a null pointer in an Xtensa register.
SEARCH, CHANNEL, HAL = -20, -21, -22


def dma_initial(name):
    if name == "do_allocate_gdma_channel":
        return {"a2": frozenset([SEARCH])}
    if name == "gdma_del_channel":
        return {"a2": frozenset([CHANNEL])}
    if name.startswith("gdma_hal_"):
        return {"a2": frozenset([HAL])}
    return {}


def bind_dma(owner, rules, *, main=False):
    if "gdma_new_axi_channel" in owner.by_name:
        raise ValueError("unhandled AXI channel")
    def address(name):
        return owner.by_name[name][0]

    if main:
        # The optimized main image inlines group acquisition and specializes
        # the AHB initializer. Check both direct release method assignments.
        init = "gdma_ahb_hal_init"
        for index, direction, reg, base, flag in (
                (0, "tx", "a9", "a12", "a10"), (1, "rx", "a8", "a5", "a9")):
            method = address(f"gdma_del_{direction}_channel")
            code = rules._instructions(owner, "gdma_new_ahb_channel",
                                       {address(init): "init", method: "release"})
            rules._require(code, "addi a10,a7,8|s32i a2,a1,0|call8 init", "DMA AHB")
            rules._require(code, f"l32r {reg},release|movi {flag},{index}|"
                           f"s32i {flag},{base},16|s32i {reg},{base},32",
                           f"DMA {direction} release")
            owner.tables.setdefault((CHANNEL, 32), set()).add(method)
    else:
        new = "gdma_new_ahb_channel"
        allocate = "do_allocate_gdma_channel"
        acquire = "gdma_acquire_group_handle"
        init = "gdma_ahb_hal_init"
        config = owner._body(new)
        entry = re.match(r"a11, .*\(([0-9a-f]+) ", config[2][1])
        if not entry or not 0x3c000000 <= int(entry[1], 16) < 0x3e000000:
            raise ValueError("unverified GDMA search configuration")
        source = int(entry[1], 16)
        if owner._word(owner.elf, source + 20) != address(init):
            raise ValueError("unexpected AHB initializer")
        labels = {source: "config", 0x400011f4: "memcpy", address(allocate): allocate}
        rules._require(rules._instructions(owner, new, labels),
                       "movi a12,24|l32r a11,config|or a10,a1,a1|l32r a8,memcpy|callx8 a8|"
                       "or a12,a3,a3|mov a11,a2|mov a10,a1|call8 " + allocate, "DMA setup")
        owner.tables[SEARCH, -1] = {address(allocate)}
        owner.tables[SEARCH, -2] = {address(new) + 25}
        owner.tables[SEARCH, 20] = {address(init)}
        owner.inputs[address(acquire)] = {"a3": frozenset([address(init)])}

        for direction, base in (("tx", "a11"), ("rx", "a4")):
            method = address(f"gdma_del_{direction}_channel")
            rules._require(rules._instructions(owner, allocate, {method: "delete"}),
                           f"l32r a8,delete|s32i a8,{base},32|l32i a8,a1,28|s32i {base},a8,0",
                           f"DMA {direction} release")
            owner.tables.setdefault((CHANNEL, 32), set()).add(method)

    # In gdma_ahb_hal_init each method is unconditionally installed
    # after choosing the device register bank. Check offsets, not order.
    entries = {address(n): n for n in owner.by_name if n.startswith("gdma_ahb_hal_")}
    code = rules._instructions(owner, init, entries)
    first = 6 if main else 7
    if code[first-1] != "s32i a8,a2,0" or code[-1] != "retw" or len(code) != first + 35:
        raise ValueError("unrecognized DMA HAL initializer")
    for load, store in zip(code[first:-3:2], code[first + 1:-3:2]):
        literal = re.fullmatch(r"l32r a8,(gdma_ahb_hal_\w+)", load)
        write = re.fullmatch(r"s32i a8,a2,([0-9]+)", store)
        if not literal or not write or (HAL, int(write[1])) in owner.tables:
            raise ValueError("incorrect DMA HAL method")
        owner.tables[HAL, int(write[1])] = {address(literal[1])}



# Recovery accesses only the default internal partition chip. The chip
# driver varies with the hardware. Include every registered probe outcome.
CHIP, HOST, CHIP_OPS, HOST_OPS, OS_OPS = -23, -24, -25, -26, -27
FLASH_SLOTS = {
    "esp_flash_read": 16, "esp_flash_read_encrypted": 16,
    "esp_flash_write": 32, "esp_flash_write_encrypted": 64,
    "esp_flash_erase_region": 16, "spiflash_start_core": 16,
}


def flash_initial(name):
    if (name in FLASH_SLOTS or name.startswith(("spi_flash_chip_", "spi_flash_command_"))
            or name in ("spiflash_start_default", "spiflash_end_default", "flash_end_flush_cache")):
        return {"a2": frozenset([CHIP])}
    if name.startswith(("memspi_host_", "spi_flash_hal_")):
        return {"a2": frozenset([HOST])}
    return {}


def flash_spill(name, slot, value):
    # The in/out chip argument can be replaced only by the default
    # chip. The generic HAL's host spill is separate from command data.
    return ((FLASH_SLOTS.get(name) == slot and value == frozenset([CHIP])) or
            (name == "spi_flash_hal_program_page" and slot == 16
             and value == frozenset([HOST])) or
            (name == "spi_flash_hal_common_command" and slot == 20
             and value == frozenset([HOST])))


def flash_frame(code):
    # IDF builds spiflash_start_core without optimization. Verify that
    # a7 aliases SP throughout before treating the stores as SP-relative.
    entry, copy = sorted(code)[:2]
    if (code[entry] != (copy, "entry", ["a1", "64"]) or
            code[copy][1:] != ("mov.n", ["a7", "a1"])):
        raise ValueError("unverified flash frame pointer")
    for pc, (_, op, args) in code.items():
        if pc == copy or "a7" not in args:
            continue
        if (op not in ("l32i", "l32i.n", "s32i", "s32i.n") or args[1] != "a7"
                or args[0] == "a7" or int(args[2], 0) not in (0, 16, 20)):
            raise ValueError("invalid flash frame access")
        args[1] = "a1"


def bind_cache(owner):
    # Both images retain the pinned cache and delay tables and leave
    # rom_cache_op_cb unset. Check both of the indirect operation arguments
    # at every entry to Cache_Op_Addr.
    owner.tables[0x3fceffc8, 0] = owner.tables[0x3fceffc8, 4] = {0}
    owner.inputs[0x4004e5f0] = {"a7": frozenset([0, 0x4004e4c0]), "stack_arg0": True}
    for slot, expected, length in ((0x3fcefffc, 0x3ff1a810, 4), (0x3fceffc4, 0x3ff1e2b4, 88)):
        if owner._word(owner.rom, slot) != expected:
            raise ValueError("unrecognized ROM operations table")
        owner.tables[slot, 0] = {expected}
        for offset, target in enumerate(owner.words(owner.rom, expected, length)):
            owner.tables[expected, offset * 4] = {target}


def bind_flash(owner, rules, *, main=False):
    def locate(name, size=None):
        items = [a for a, (s, n) in owner.symbols.items()
                 if n == name and (size is None or s == size)]
        if len(items) != 1:
            raise ValueError(f"unverified {name} data")
        return items[0]

    def words(addr, size):
        return owner.words(owner.elf, addr, size)

    def bind(base, addr, size):
        for i, method in enumerate(words(addr, size)):
            owner.tables.setdefault((base, i * 4), set()).add(method)

    def pointer(name, expected):
        slot = locate(name, 4)
        if words(slot, 4) != [expected]:
            raise ValueError(f"unexpected flash table at {name}")
        owner.tables[slot, 0] = {expected}

    def setup(fn, pattern, refs):
        rules._require(rules._instructions(owner, fn, refs), pattern, fn)

    api = locate("esp_flash_api_funcs_patched", 16)
    pointer("esp_flash_api_funcs_patched_ptr", api)
    bind(api, api, 16)
    chip = locate("default_chip", 36)
    bus = locate("esp_flash_default_host", 48)
    if words(chip, 4) != [bus]:
        raise ValueError("unrecognized default SPI host")
    host = locate("esp_flash_default_host", 88)
    ops = locate("esp_flash_spi1_default_os_functions", 40)
    if main:
        # The main IDF build selects between GPSPI and SPI1 via MOVEQZ.
        # The boot configuration is zero initialized (host_id == SPI1).
        cfg = "esp_flash_init_default_chip"
        setup(cfg, "mov a9,a1|l32i a7,a8,0|movi a10,0|movi a8,15|"
              "loop a8|s32i a10,a9,0|addi a9,a9,4", {})
        setup(cfg, "l32r a10,bus|mov a11,a1|s32i a8,a1,52|l32r a8,setup|callx8 a8",
              {bus: "bus", locate("memspi_host_init_pointers"): "setup"})
        init = "memspi_host_init_pointers"
        setup(init, "l32i a9,a3,32|mov a10,a2|mov a11,a3|bnez a8", {})
        # Branch target follows literal padding that objdump otherwise
        # consumes as the middle of an instruction.
        address = locate(init)
        body = owner.read(owner.elf, address, address + 80)
        if not re.search(r"bnez(?:\.n)?\s+a8, " + f"{address+80:x}" + r" ", body):
            raise ValueError("unverified SPI host selector")
        choice = rules._instructions(owner, init, {host: "host"}, offset=80)
        if choice[:4] != ["l32r a8,?", "l32r a12,host", "moveqz a8,a12,a9", "s32i a8,a10,0"]:
            raise ValueError("unverified default flash host")
        setup("esp_flash_app_init", "l32r a10,chip|l32r a8,enable|callx8 a8",
              {chip: "chip", locate("esp_flash_app_enable_os_functions"): "enable"})
        setup("esp_flash_app_enable_os_functions",
              "l32r a10,os|s32i a9,a8,4|s32i a9,a8,8|s32i a9,a8,12|s32i a9,a8,16|s32i a10,a2,8",
              {ops: "os"})
    else:
        setup("esp_flash_init_default_chip",
              "mov a11,a1|l32r a10,bus|l32r a8,setup|callx8 a8",
              {bus: "bus", locate("memspi_host_init_pointers"): "setup"})
        setup("memspi_host_init_pointers",
              "l32i a8,a11,32|bnez a8|l32r a8,host|s32i a8,a10,0", {host: "host"})
        setup("esp_flash_app_init", "l32r a10,chip|call8 enable",
              {chip: "chip", locate("esp_flash_app_enable_os_functions"): "enable"})
        setup("esp_flash_app_enable_os_functions", "l32r a8,os|s32i a8,a2,8", {ops: "os"})
    owner.tables[locate("esp_flash_default_chip", 4), 0] = {CHIP}
    owner.tables[CHIP, 0] = {HOST}
    owner.tables[CHIP, 4] = {CHIP_OPS}
    owner.tables[CHIP, 8] = {OS_OPS}
    owner.tables[HOST, 0] = {HOST_OPS}
    bind(HOST_OPS, host, 88)
    bind(OS_OPS, ops, 40)
    crypto = locate("esp_flash_encryption_default", 24)
    bind(crypto, crypto, 24)
    registered = locate("default_registered_chips", 36)
    pointer("esp_flash_registered_chips", registered)
    chips = words(registered, 36)
    known = {a for a, (size, name) in owner.symbols.items()
             if size == 124 and name.startswith("esp_flash_chip_")}
    if chips[-1] or len(known) != 8 or set(chips[:-1]) != known:
        raise ValueError("unverified flash chip registry")
    for addr in known:
        bind(CHIP_OPS, addr, 124)
    owner.inputs[locate("tlsf_walk_pool")] = {
        "a3": frozenset([locate("multi_heap_get_info_tlsf")])}
