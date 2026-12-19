"""Check the concrete NVS objects used by the pump owner and recovery journal."""

import re

HANDLE, PARTITION, ENTRY = -30, -31, -32
PAGE, STORAGE, REGISTRY = -33, -34, -35
FIND = "nvs_find_ns_handle(unsigned long, nvs::NVSHandleSimple**)"
MANAGER = "nvs::NVSPartitionManager::"
OPEN = MANAGER + "open_handle(char const*, char const*, nvs_open_mode_t, nvs::NVSHandleSimple**)"
LOOKUP = "nvs::partition_lookup::lookup_nvs_partition(char const*, nvs::NVSPartition**)"
STORAGE_LOOKUP = MANAGER + "lookup_storage_from_name(char const*)"
LOAD = "nvs::PageManager::load(nvs::Partition*, unsigned long, unsigned long)"
OUTPUTS = ((FIND, "a11", 4, HANDLE), (OPEN, "a14", 4, HANDLE), (LOOKUP, "a11", 0, PARTITION))


def initial(name):
    if name == STORAGE_LOOKUP:
        return {"a2": frozenset([REGISTRY])}
    if name.startswith("int nvs::NVSHandle::set_item<"):
        return {"a2": frozenset([HANDLE])}
    if name == "NVSHandleEntry::~NVSHandleEntry()":
        return {"a2": frozenset([ENTRY])}
    if name.startswith(MANAGER + "init_custom(") or name == LOAD:
        return {"a3": frozenset([PARTITION])}
    if name.startswith(STORAGE_LOOKUP + "::{lambda("):
        return {"a3": frozenset([STORAGE])}
    if name.startswith("nvs::Page::") and "::" not in name[11:].split("(")[0]:
        return {"a2": frozenset([PAGE])}
    return {}


def outputs(tables, targets, facts):
    # At successful lookup the caller receives a concrete object in a
    # local word. Include the same methods on the error path, where the
    # SDK either returns without dereference or skips a NULL destructor.
    for name, register, slot, kind in OUTPUTS:
        if targets == tables.get((name, 0)):
            if name == OPEN and (REGISTRY, 16) in tables:
                slot = 0
            if facts.get(register) != ("stack" if not slot else ("local", slot)):
                raise ValueError(f"unverified NVS destination at {name}")
            facts[slot] = frozenset([kind])


def bind(owner, rules, *, main=False):
    # NVS PageManager uses array new. On allocation failure libstdc++
    # consults a BSS slot before the IDF abort path. Verify that no handler
    # setter was linked and the getter only loads this zero-initialized slot.
    getter = "std::get_new_handler()"
    entries = re.findall(r"^([0-9a-f]+) 00000004 b \(anonymous namespace\)::__new_handler$",
                         owner.listing, re.M)
    if len(entries) != 1 or "set_new_handler(" in owner.listing:
        raise ValueError("unverified C++ allocation hook")
    reads = rules._instructions(owner, getter, {int(entries[0], 16): "hook"})
    if reads != ["entry a1,32", "l32r a8,hook", "memw", "l32i a2,a8,0", "memw", "retw"]:
        raise ValueError("unrecognized new handler lookup")
    owner.tables["new_handler", 0] = {owner.by_name[getter][0]}
    for name, _, _, _ in OUTPUTS:
        if not (main and name != OPEN):
            owner.tables[name, 0] = {owner.by_name[name][0]}
    owner.tables[ENTRY, 8] = {HANDLE}
    owner.tables[STORAGE_LOOKUP, 0] = {owner.by_name[STORAGE_LOOKUP][0]}
    page = "nvs::Page::load(nvs::Partition*, unsigned long)"
    rules._require(rules._instructions(owner, page, {}), "s32i a3,a2,80", page)
    owner.tables[PAGE, 80] = {PARTITION}
    owner.tables[STORAGE, 8] = {PARTITION}
    if main:
        # The optimized main image inlines the handle lookup and the two
        # constructors. Check the concrete list entry and its links before
        # propagating the handle type around the lookup loop.
        head, size = owner.by_name["s_nvs_handles"]
        if size != 12 or not 0x3fc00000 <= head < 0x3fe00000:
            raise ValueError("unverified NVS list")
        register = "nvs_open_from_partition$part$0"
        body = rules._instructions(owner, register, {head: "list", owner.by_name[OPEN][0]: "open"})
        rules._require(body, "mov a14,a1|mov a13,a4|or a12,a3,a3|call8 open", register)
        rules._require(body, "l32i a13,a1,0|beqz a10|l32r a12,?|l32r a8,list|"
                       "l32i a9,a12,0|l32i a11,a8,4|addi a9,a9,1|s32i a13,a10,8", register)
        rules._require(body, "s32i a10,a11,4|s32i a11,a10,0|l32i a12,a8,0|"
                       "movi a11,0|s32i a11,a10,4|s32i a10,a8,4|bnez a12|s32i a10,a8,0", register)
        owner.tables[head, 0] = owner.tables[ENTRY, 4] = {ENTRY}
        owner.tables[REGISTRY, 16] = owner.tables[STORAGE, 4] = {STORAGE}
        storage = MANAGER + "init_custom(nvs::Partition*, unsigned long, unsigned long)"
        rules._require(rules._instructions(owner, storage, {}), "s32i a3,a10,8", storage)
    else:
        storage = "nvs::Storage::Storage(nvs::Partition*)"
        rules._require(rules._instructions(owner, storage, {}), "s32i a3,a2,8", storage)
    for ref, cls, size, ctor, base in (
            (HANDLE, "NVSHandleSimple", 64, OPEN, "a10"),
            (PARTITION, "NVSPartition", 52,
             "nvs::NVSPartition::NVSPartition(esp_partition_t const*)", "a2")):
        prefix = "nvs::" + cls + "::"
        start, length = owner.by_name["vtable for nvs::" + cls]
        if length != size or not 0x3c000000 <= start < 0x3e000000:
            raise ValueError(f"unverified NVS vtable for {cls}")
        table = start + 8
        setup = f"l32r a8,methods|s32i a8,{base},0"
        if main:
            setup = ("l32r a11,methods|s16i a9,a8,16|l32i a10,a7,8|movi a9,1|s32i a11,a8,0"
                     if ref == HANDLE else "l32r a8,methods|s32i a3,a2,12|s32i a8,a2,0")
        rules._require(rules._instructions(owner, ctor, {table: "methods"}), setup, cls)
        owner.tables[ref, 0] = {table}
        for index, target in enumerate(owner.words(owner.elf, table, size - 8)):
            if not owner.symbols[target][1].startswith(prefix):
                raise ValueError(f"unverified {cls} method at {index}")
            owner.tables[table, 4 * index] = {target}
