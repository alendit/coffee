"""Identify the pinned NimBLE and ESP32-S3 controller dispatch tables.

These are setup checks, before walking actual calls. A table word becomes
a call edge only when the register walk sees its address, dereference and
slot offset. All firmware, ROM and controller targets must still decode.
"""
import re

if __package__:
    from . import check_radio_stack as radio
else:
    import check_radio_stack as radio


GATT = ("gatt_exchange_mtu", "gatt_discover_service", "gatt_discover_characteristics",
        "gatt_discover_descriptors", "gatt_write_cccd")

# In these two callees GCC writes the length back to its incoming
# argument slot. Pin the frame, register and byte offset in the caller.
LENGTH_SPILLS = {
    "ble_att_clt_tx_find_type_value": (48, "a9", 0),
    "coffee_scale_att_trace_reserve_packet": (64, "a8", 8),
}

# The controller library is distributed without CFI. Require its linked
# extent and ENTRY allocation as well as a complete walk of every path.
CONTROLLER = {
    "API_vhci_host_check_send_available": (57, 32),
    "API_vhci_host_send_packet": (188, 32),
    "btdm_in_wakeup_requesting_set": (54, 32),
    "btdm_power_state_active": (13, 32),
    "r_btdm_task_post_impl": (180, 48),
    "r_btdm_vnd_offload_post": (33, 32),
    "r_btdm_vnd_ol_task_env_get": (8, 32),
    "r_vhci_check_packet_allow": (64, 32),
}

# The named ROM globals are addresses, not symbols with unwind data.
SLOTS = {
    "r_plf_funcs_ro": (0x3FCEFF5C, 0x118, (8, 36, 40, 56, 64, 68, 208, 232, 240, 244, 248, 260)),
    "osi_funcs_ro": (0x3FCEFF60, 252, (12, 20, 24, 36, 40, 52, 56, 76, 80, 84,
                                     100, 104, 116, 120, 124, 232)),
    "r_modules_funcs_ro": (0x3FCEFF64, 0x3D0, (496, 508, 524, 632)),
    "r_ip_funcs_ro": (0x3FCEFF68, 0x9E4, (64, 68, 88, 224, 228, 576, 580, 1228, 1232, 1340)),
    "npl_funcs_ro": (None, 176, (0, 4, 8, 20, 24, 36, 40, 60, 68, 72, 76, 84, 96,
                                100, 104, 108, 132, 136, 144, 160, 164, 168)),
}
POOL = -2  # Abstract, initialized NimBLE memory pool.


def _instructions(platform, name, literals, *, offset=0, blocks=False):
    """Normalize compressed variants and relocate named literals by address."""
    result = []
    for op, args in platform._body(name, offset=offset, blocks=blocks):
        op = op.removesuffix(".n")
        if op == "l32r":
            m = re.search(r"\(([0-9a-f]+)(?: |\))", args)
            value = literals.get(int(m[1], 16), "?") if m else "?"
            args = args.split(",")[0] + "," + value
        elif op == "call8":
            args = literals.get(int(args.split()[0], 16), "?")
        elif op.startswith("b") or op == "loop":
            args = args.rsplit(",", 1)[0]
        result.append((op + " " + args.replace(" ", "")).strip())
    return result


def _require(code, pattern, context):
    expected = pattern.split("|")
    if sum(code[i:i + len(expected)] == expected for i in range(len(code))) != 1:
        raise ValueError(f"unverified {context} setup")


def _console(platform, body):
    # CONFIG_ESP_CONSOLE_NONE on both builds. CPU1 clears both ROM outputs
    # before it signals ready. With both slots null, the pinned ROM
    # ets_printf returns before its lock and formatter. Installing an
    # output channel at runtime would invalidate this precondition.
    _require(body("call_start_cpu1"),
             "movi a11,0|movi a10,1|call8 esp_rom_install_channel_putc|"
             "movi a11,0|movi a10,2|call8 esp_rom_install_channel_putc", "ROM console")
    setter = body("esp_rom_install_channel_putc")
    for slot in (1, 2):
        _require(setter, "mov a10,a3|s32i a3,a8,0|"
                 f"l32r a8,ets_install_putc{slot}|callx8 a8", "putc")
    for slot in (0x3FCEF754, 0x3FCEF750):
        platform.tables[slot, 0] = {0}


def _controller(body):
    _require(body("esp_bt_controller_init"),
             "l32r a5,osi_funcs_p|s32i a10,a5,0|beqz a10|"
             "l32r a11,osi_funcs_ro|movi a12,252|"
             "l32r a8,memcpy|callx8 a8|l32i a10,a5,0|"
             "l32r a8,btdm_osi_funcs_register|callx8 a8", "OSI copy")
    register = body("btdm_osi_funcs_register")
    if register[1] != "mov a3,a2" or register[-4:] != [
            "l32r a2,r_osi_funcs_p", "s32i a3,a2,0", "movi a2,0", "retw"]:
        raise ValueError("unverified OSI table publication")
    init = body("btdm_controller_init")
    _require(init,
             "l32r a5,r_plf_funcs_p|s32i a10,a5,0|beqz a10|"
             "l32i a2,a3,0|movi a10,0x3d0|l32i a2,a2,120|callx8 a2|"
             "l32r a2,r_modules_funcs_p|s32i a10,a2,0|beqz a10|"
             "l32i a6,a3,0|movi a7,0x279|l32i a6,a6,120|slli a7,a7,2|mov a10,a7|"
             "callx8 a6|l32r a6,r_ip_funcs_p|s32i a10,a6,0|beqz a10|"
             "l32r a11,r_plf_funcs_ro|l32i a10,a5,0|movi a12,0x118|"
             "l32r a8,memcpy|callx8 a8|"
             "l32r a11,r_modules_funcs_ro|l32i a10,a2,0|movi a12,0x3d0|"
             "l32r a8,memcpy|callx8 a8|"
             "l32r a11,r_ip_funcs_ro|l32i a10,a6,0|mov a12,a7|"
             "l32r a8,memcpy|callx8 a8", "Bluetooth controller")


def _pools(platform, listing, body):
    # Ordinary pools never dispatch. The sole extension installed by the
    # pinned transport is ACL put. Include that path for every pool.
    if "os_ext_mempool_register_cb" in listing:
        raise ValueError("replaceable NimBLE pool hooks")
    _require(body("os_mempool_ext_init"),
             "mov a7,a2|mov a2,a10|bnez a10|s32i a10,a7,28|s32i a10,a7,32|"
             "s32i a10,a7,36|s32i a10,a7,40|retw", "pool initialization")
    _require(body("ble_transport_init"),
             "addi a10,a10,100|call8 os_mempool_ext_init|l32i a8,a7,0|"
             "movi a10,144|addi a11,a8,100|add a10,a8,a10|movi a13,24|"
             "movi a12,0x12c|l32r a8,os_mbuf_pool_init|callx8 a8|l32i a8,a7,0|"
             "l32r a9,ble_transport_acl_put|s32i a9,a8,128", "ACL pool")
    platform.tables[POOL, 36] = {0}
    platform.tables[POOL, 28] = {platform.by_name["ble_transport_acl_put"][0]}


def bind(platform, listing):
    if "npl_funcs_ro" not in platform.by_name:
        return
    literals = {a: name for name, (a, _) in platform.by_name.items()}
    for a, name in re.findall(r"^([0-9a-f]+) A (\w+)$", listing, re.M):
        literals[int(a, 16)] = name
    literals[0x400011F4] = "memcpy"

    def body(name, offset=0):
        return _instructions(platform, name, literals, offset=offset)

    _require(body("npl_freertos_funcs_init"),
             "movi a11,176|movi a10,1|l32r a8,nimble_mem_calloc|callx8 a8|"
             "l32r a8,npl_funcs|l32r a11,npl_funcs_ro|movi a12,176|"
             "s32i a10,a8,0|l32r a8,memcpy|callx8 a8|retw", "NPL")
    _pools(platform, listing, body)
    _console(platform, body)
    _controller(body)
    radio.bind(platform, listing, body, _require)
    for name, (slot, size, offsets) in SLOTS.items():
        table, actual = platform.by_name[name]
        if slot is None:
            slot = platform.by_name["npl_funcs"][0]
        if actual != size:
            raise ValueError(f"unexpected {name} size")
        platform.tables[slot, 0] = {table}
        words = platform.words(platform.elf, table, size)
        for offset in offsets:
            value = words[offset // 4]
            if value in (0, 0x40000000):
                raise ValueError(f"missing {name} entry at {offset}")
            page = offset & ~255 if offset >= 1024 else 0
            platform.tables[table + page, offset - page] = {value}
    allocator = platform.by_name["ble_hs_hci_frag_alloc"][0]
    split = platform.by_name["mem_split_frag"][0]
    platform.inputs[split] = {"a4": frozenset([allocator])}
    for name, (_, _, slot) in LENGTH_SPILLS.items():
        if name in platform.by_name:
            platform.inputs[platform.by_name[name][0]] = {f"stack_arg{slot}": True}
