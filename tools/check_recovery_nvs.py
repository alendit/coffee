"""Check the concrete NVS objects used by the recovery diagnostics and journal."""

import re

HANDLE, PARTITION, ENTRY = -30, -31, -32
PAGE, STORAGE = -33, -34
FIND = "nvs_find_ns_handle(unsigned long, nvs::NVSHandleSimple**)"
MANAGER = "nvs::NVSPartitionManager::"
OPEN = MANAGER + "open_handle(char const*, char const*, nvs_open_mode_t, nvs::NVSHandleSimple**)"
LOOKUP = "nvs::partition_lookup::lookup_nvs_partition(char const*, nvs::NVSPartition**)"
STORAGE_LOOKUP = MANAGER + "lookup_storage_from_name(char const*)"
LOAD = "nvs::PageManager::load(nvs::Partition*, unsigned long, unsigned long)"
OUTPUTS = ((FIND, "a11", 4, HANDLE), (OPEN, "a14", 4, HANDLE), (LOOKUP, "a11", 0, PARTITION))


def initial(name):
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
        if targets == tables[name, 0]:
            if facts.get(register) != ("stack" if not slot else ("local", slot)):
                raise ValueError(f"unverified NVS destination at {name}")
            facts[slot] = frozenset([kind])


def bind(owner, rules):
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
        owner.tables[name, 0] = {owner.by_name[name][0]}
    owner.tables[ENTRY, 8] = {HANDLE}
    owner.tables[STORAGE_LOOKUP, 0] = {owner.by_name[STORAGE_LOOKUP][0]}
    for kind, offset, constructor in (
            (PAGE, 80, "nvs::Page::load(nvs::Partition*, unsigned long)"),
            (STORAGE, 8, "nvs::Storage::Storage(nvs::Partition*)")):
        rules._require(rules._instructions(owner, constructor, {}),
                       f"s32i a3,a2,{offset}", constructor)
        owner.tables[kind, offset] = {PARTITION}
    for ref, cls, size, ctor, base in (
            (HANDLE, "NVSHandleSimple", 64, OPEN, "a10"),
            (PARTITION, "NVSPartition", 52,
             "nvs::NVSPartition::NVSPartition(esp_partition_t const*)", "a2")):
        prefix = "nvs::" + cls + "::"
        start, length = owner.by_name["vtable for nvs::" + cls]
        if length != size or not 0x3c000000 <= start < 0x3e000000:
            raise ValueError(f"unverified NVS vtable for {cls}")
        table = start + 8
        rules._require(rules._instructions(owner, ctor, {table: "methods"}),
                       f"l32r a8,methods|s32i a8,{base},0", cls)
        owner.tables[ref, 0] = {table}
        for index, target in enumerate(owner.words(owner.elf, table, size - 8)):
            if not owner.symbols[target][1].startswith(prefix):
                raise ValueError(f"unverified {cls} method at {index}")
            owner.tables[table, 4 * index] = {target}
