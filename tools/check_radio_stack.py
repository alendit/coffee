"""ESP32-S3 radio startup contracts for the manager's synchronous call graph.

The Wi-Fi and Bluetooth tasks have different stacks. Follow the IPC enqueue,
timeout and cleanup paths here, including the coexistence failure logger.
The accepted SDK objects are those created by the pinned initialization
routines, with no external callback registration or stream reassignment.
"""
import hashlib
import re
import subprocess
from pathlib import Path

if __package__:
    from . import check_firmware_stacks as elf_image, check_rust_stack as xt, check_sqlite_stack as sqlite
else:
    import check_firmware_stacks as elf_image
    import check_rust_stack as xt
    import check_sqlite_stack as sqlite


# Two different application tasks can synchronously reach the Wi-Fi
# logger. Analyze both contexts separately, including the other guard's
# false path. No assumption about a marker in the other task is needed.
MARKERS = {
    "coffee_radio_starting_here": ("radio_starting", "coffee_scale_startup", "nimble_port_init"),
    "coffee_display_querying_here": ("display_reading", "coffee_display_wifi", "esp_wifi_sta_get_ap_info"),
}
CONTEXTS = {*MARKERS, "coffee_wifi_log", "coffee_wifi_logv"}
CALLERS = {caller for _, caller, _ in MARKERS.values()}

PRIV = 0x3FCEF958
COEX = 0x3FCEF824
WIFI = 0x3FCEF940
TCB, REENT, WITH_PTHREAD, KEY = -300, -301, -302, -303
DELETE = "vPortTCBPreDeleteHook"
CLEANUP = "pthread_cleanup_thread_specific_data_callback"
DESTRUCTORS = {"sys_thread_sem_free", "wifi_thread_semphr_free", "eh_globals_dtor(void*)"}
STREAMS = {slot: frozenset([-310 - slot]) for slot in (4, 8, 12)}
PHY_SPILLS = {
    # All local outputs in the pinned PHY calibration routines precede
    # these scalar spills. The slot may retain only &g_phyFuns.
    "get_rfcal_rxiq_data": 24, "pbus_rx_dco_cal": 92,
    "phy_rfcal_data_check_value": 28, "rxiq_cover_mg_mp": 20, "txiq_cover": 28,
}


def literal(platform, name, index, register):
    op, args = platform._body(name)[index]
    value = re.match(register + r", .*\(([0-9a-f]+) ", args)
    if op != "l32r" or not value:
        raise ValueError(f"unverified {name} literal")
    return int(value[1], 16)


def plain(code, expected, label):
    if code != expected.split("|"):
        raise ValueError(f"unexpected {label} code")


def _options(p, body, require):
    # The controller's reserved hooks contain zero or the Xtensa exception
    # vector, neither of which is a callable. Prove the disabled options
    # instead of silently dropping such targets.
    boot = body("nimble_port_init")
    plain(boot[:11],
          "entry a1,112|l32r a8,ble_npl_deiniting|movi a9,0|l32r a11,?|movi a12,72|"
          "s8i a9,a8,0|or a10,a1,a1|l32r a8,memcpy|callx8 a8|mov a10,a1|"
          "call8 esp_bt_controller_init", "NimBLE configuration copy")
    base = literal(p, "nimble_port_init", 3, "a11")
    config = p.words(p.elf, base, 72)
    if config[0] != 0x5A5AA5A5 or config[14] & 0xFF00:
        raise ValueError("unverified controller option at offset 57")
    for name in ("esp_bt_controller_init", "btdm_controller_init"):
        p.inputs[p.by_name[name][0]] = {"a2": "stack"}
    p.inputs[p.by_name["sdk_config_set_opts_ext"][0]] = {"a2": "config_extension"}
    plain(body("sdk_config_set_opts_ext"),
          "entry a1,32|l32r a10,sdk_cfg_opts_ext|movi a12,40|mov a11,a2|"
          "l32r a8,memcpy|callx8 a8|retw", "controller option extension")
    plain(body("r_sdk_config_get_opts_ext"),
          "entry a1,32|l32r a2,sdk_cfg_opts_ext|retw", "controller options getter")
    require(body("btdm_controller_init"),
            "addi a10,a4,32|call8 sdk_config_set_opts_ext|call8 sdk_config_overwrite_priv_opts",
            "controller option handoff")
    plain(body("sdk_config_overwrite_priv_opts"),
          "entry a1,32|l32r a9,s_rw_use_irq_fifo|l32r a8,sdk_cfg_priv_opts|"
          "l8ui a9,a9,0|s8i a9,a8,69|movi a9,0x2e5|s16i a9,a8,52|retw",
          "controller option overrides")
    a, b = p.words(p.rom, PRIV + 8, 8)
    if a & 0xFF00 or b & 0xFF or literal(p, "sdk_config_overwrite_priv_opts", 2, "a8") != PRIV:
        raise ValueError("unsupported private controller options")
    p.tables["options", 0] = {p.by_name["r_sdk_config_get_opts_ext"][0]}


def _pm_instructions(p, pc):
    """Check a split, unaligned vprintf_null byte pattern in Wi-Fi code.

    With the sink at 0x4223a200 its bytes can equal the last byte of a
    table pointer load and a complete L32I of the function slot. Require
    the exact reachable pair. These SDK objects lack unwind records, so
    the pinned ENTRY sizes establish boundaries only.
    """
    for name, length in (("pm_coex_schm_process", 439), ("pm_dream", 303)):
        start, size = p.by_name.get(name, (0, 0))
        if size != length or not start <= pc - 2 < pc + 3 < start + size:
            continue
        block = p._blocks(p.elf, start + size)
        body = xt.decode(block(start), start, size, 48, disassemble_at=block)
        return (body.get(pc - 2) == (pc + 1, "l32i", ["a3", "a3", "0"])
                and body.get(pc + 1) == (pc + 4, "l32i", ["a10", "a3", "0x108"]))
    return False


def _operands(p, names, context):
    # Search all byte offsets. A linear objdump sweep can mistake padding
    # and parts of adjacent Xtensa instructions for an L32R or CALL8, and
    # can also miss real references after that padding.
    raw = Path(p.elf).read_bytes()
    sections = [(s[3], s[2], elf_image._contents(raw, s)) for s in elf_image._elf_headers(raw)[0]
                if s[2] & 2 and s[1] != 8]
    targets = {p.by_name[n][0]: n for n in names}
    literals = {}
    for address, name in targets.items():
        pattern = re.escape(address.to_bytes(4, "little"))
        locations = []
        for base, flags, data in sections:
            for match in re.finditer(pattern, data):
                pc = base + match.start()
                if (pc % 4 and flags & 4 and name == "vprintf_null"
                        and _pm_instructions(p, pc)):
                    continue
                locations.append(pc)
        if len(locations) != names[name] or any(pc % 4 for pc in locations):
            raise ValueError(f"unverified {context} literals for {name} at {locations}")
        literals.update(dict.fromkeys(locations, name))

    for base, flags, data in sections:
        if not flags & 4:
            continue
        for offset in range(len(data) - 2):
            op = data[offset]
            if op & 15 == 1:  # L32R, negative word displacement
                pc = base + offset
                displacement = data[offset + 1] + (data[offset + 2] << 8) - 65536
                target = ((pc + 3) & ~3) + displacement * 4
                if target in literals:
                    yield pc, literals[target]
            elif op & 15 == 5 or op & 63 == 6:  # CALLn or J
                pc = base + offset
                displacement = (op >> 6) | (data[offset + 1] << 2) | (data[offset + 2] << 10)
                if displacement >= 1 << 17:
                    displacement -= 1 << 18
                target = ((pc & ~3) + 4 + displacement * 4
                          if op & 15 == 5 else pc + 4 + displacement)
                if target in targets:
                    yield pc, targets[target]


def _digest_literals(p, pc):
    """Check the pinned lwIP md5_process literal pool, independent of placement.

    An unaligned decode of one constant (0xfd987193) can look like
    L32R a7 pointing at the TLS setter. Require all 64 contiguous words
    to be outside sized symbols, consumed in order by the linked routine
    and identical to the little-endian table in the pinned library.
    """
    loads = [int(args.split(",")[1].split()[0], 16)
             for op, args in p._body("md5_process", blocks=True) if op == "l32r"]
    if len(loads) != 64 or pc != loads[13] + 1 or loads[0] % 4:
        return False
    start, end = loads[0], loads[0] + 256
    if loads != list(range(start, end, 4)) or any(
            a < end and start < a + size for a, (size, _) in p.symbols.items()):
        return False
    raw = b"".join(w.to_bytes(4, "little") for w in p.words(p.elf, start, end - start))
    return hashlib.sha256(raw).hexdigest() == (
        "62e6f13b53d67fdd780e20d89a6e8ee503b197ac16ac3f1d2571c147fdd324c9")


def _sdio_masks(p, pc):
    """Classify a putative TLS load straddling two SDIO interrupt masks.

    The high half of the set mask and low byte of the clear mask can
    decode as an L32R to a pthread_key_create literal. Require both words
    outside code and their independent, reachable loads in the driver.
    """
    base = pc - 2
    if base % 4 or any(a < base + 8 and base < a + size
                       for a, (size, _) in p.symbols.items()):
        return False
    if any(base <= entry < base + 8 for entry in p.frames):
        return False
    name = "sdmmc_host_io_int_wait"
    start, size = p.by_name.get(name, (0, 0))
    if size != 168 or p.frames.get(start) != {32}:
        return False
    if p.words(p.elf, base, 8) != [1 << 16, 0xffffffff ^ (1 << 17)]:
        return False
    code = reference_body(p, start, size, name, 32, pc, "SDIO")
    for offset, register, word in ((0x1a, "a6", base), (0x39, "a11", base + 4)):
        site = code.get(start + offset)
        if (not site or site[1] != "l32r" or site[2][0] != register
                or int(site[2][1].split()[0], 16) != word):
            return False
    # Slot 0 writes the interrupt bit and slot 1 clears the corresponding
    # enable bit. Neither consumer loads the address of a registration API.
    return (code.get(start + 0x29, (0,))[1:] == ("s32i", ["a6", "a8", "68"])
            and code.get(start + 0x3f, (0,))[1:] == ("and", ["a9", "a9", "a11"])
            and code.get(start + 0x45, (0,))[1:] == ("s32i", ["a9", "a8", "36"]))


def verify_tls_sites(p):
    register = "pthread_key_create"
    setter = "vTaskSetThreadLocalStoragePointer"
    callback = setter + "AndDelCallback"
    expected = {
        ("sys_init", register): "call8",
        ("wifi_thread_semphr_get_wrapper", register): "l32r",
        ("_GLOBAL__sub_I__ZN17__eh_globals_init7_S_initE", register): "l32r",
        ("mp_thread_set_state", setter): "l32r",
        ("pthread_setspecific", callback): "l32r",
        (CLEANUP, "s_keys"): "l32r",
        (register, "s_keys"): "l32r",
        ("pthread_setspecific", "s_keys"): "l32r",
    }
    words = {register: 2, setter: 1, callback: 1, "s_keys": 1}
    _verify_sites(p, words, expected, "TLS")


class _FormatterSwitch:
    """Decode newlib's format-character dispatch for instruction boundaries only."""

    def __init__(self, owner):
        self.owner = owner
        self.site = None

    def terminal(self, op, args, at_end):
        return False

    def decode_switch(self, code, site):
        # The unsigned index covers ASCII space through z inclusive.
        # Decode the entire table before excluding any apparent reference.
        if self.site is not None or code[site][2] != ["a8"]:
            raise ValueError("unexpected formatter dispatch")
        _, op, args = code.get(site - 8, (None, None, []))
        if (op != "l32r" or args[0] != "a9"
                or code.get(site - 5, ())[1:] != ("addx4", ["a8", "a8", "a9"])
                or code.get(site - 2, ())[1:] != ("l32i.n", ["a8", "a8", "0"])):
            raise ValueError("unverified formatter table load")
        table = self.owner._word(self.owner.elf, int(args[1].split()[0], 16))
        size = 91 * 4
        if table % 4 or not 0x3c000000 <= table <= 0x3e000000 - size:
            raise ValueError("invalid formatter table")
        self.site = site
        self.targets = set(self.owner.words(self.owner.elf, table, size))
        return self.targets

    def verify(self, code, start):
        if self.site is None:
            raise ValueError("missing formatter dispatch")
        guard, load = self.site - 14, self.site - 8
        _, op, args = code.get(guard, (None, None, []))
        if (op != "bgeu" or args[:2] != ["a10", "a8"]
                or int(args[-1].split()[0], 16) != load
                or code.get(guard + 3, (None, None))[1] != "j"):
            raise ValueError("unverified formatter index guard")

        # No direct branch or switch case may bypass the comparison,
        # reload the target with a different index or skip the load.
        predecessors = {pc: set() for pc in code}
        for pc, (end, op, args) in code.items():
            if op in ("loop", "loopnez"):
                raise ValueError("unexpected formatter hardware loop")
            if op in xt.BRANCHES or op == "j":
                predecessors[int(args[-1].split()[0], 16)].add(pc)
            if op == "jx":
                for case in self.targets:
                    predecessors[case].add(pc)
            elif op not in ("j", "retw", "retw.n"):
                predecessors[end].add(pc)
        for pc, source in ((load, guard), (load + 3, load), (load + 6, load + 3),
                           (self.site, load + 6)):
            if predecessors[pc] != {source}:
                raise ValueError("formatter dispatch bypasses index guard")

        # Parsing width or precision digits can loop back to the guard.
        # Every incoming path must have established the same maximum,
        # including paths through any previously selected switch case.
        pending, seen = [guard], set()
        while pending:
            pc = pending.pop()
            if pc in seen:
                continue
            seen.add(pc)
            if pc == start or not predecessors[pc]:
                raise ValueError("missing formatter index bound")
            for prev in predecessors[pc]:
                _, op, args = code[prev]
                if (op, args) == ("movi.n", ["a10", "90"]):
                    continue
                if not (op in xt.BRANCHES | xt.STORES | {"j", "jx"}
                        or op in xt.WRITES and args[0] != "a10"):
                    raise ValueError("unverified formatter index bound")
                pending.append(prev)


def reference_body(p, start, size, name, frame, pc, context, decoded=None):
    """Prove instruction boundaries from the entry along all branches.

    Only a byte strictly inside one of these instructions can be rejected
    as a false reference. Padding and unreachable bytes remain suspect.
    """
    # A possible call can start in a shift or atomic-update routine.
    # This pass checks instruction boundaries only. SAR setup, conditional
    # stores and MOVSP fall through. In the mDNS goodbye path the final
    # byte of SLLI and the following ADDI.N can mimic a TLS literal load.
    # The task walk still requires a separate bound for any stack change.
    allowed = xt.WRITES | xt.STORES | xt.BRANCHES | {
        "entry", "call8", "callx8", "j", "memw", "retw", "retw.n", "loop",
        "ssai", "ssl", "ssr", "wsr.scompare1", "s32c1i", "movsp"}
    if decoded and name in decoded:
        # esp_restart ends in a verified non-returning CALLX8. The
        # ordinary decoder only accepts a returning function here.
        code = decoded[name]
    else:
        block = p._blocks(p.elf, start + size)
        switch = _FormatterSwitch(p) if name == "_vfprintf_r" else None
        code = xt.decode(block(start), start, size, frame, disassemble_at=block,
                         platform=switch)
        if switch:
            switch.verify(code, start)
            allowed.add("jx")
    for end, op, args in code.values():
        # A hardware LOOP repeats from the next instruction to the
        # encoded end. Both must be decoded instruction boundaries.
        if op in ("loop", "loopnez"):
            limit = int(args[-1].split()[0], 16)
            if end >= limit or end not in code or limit not in code:
                raise ValueError(f"unverified loop in {name}")
        # In sqlite3Insert an apparent registration can start inside
        # L16UI. Verify the trap at the end of the function too. Following
        # its continuation conservatively covers resumption by a debugger.
        # This is only an instruction boundary check, never a stack bound.
        if (context == "shutdown" and name == "sqlite3Insert"
                and op == "break" and args == ["1", "15"]
                and end == start + size - 2 and end in code
                and code[end][:2] == (start + size, "retw.n")):
            continue
        if op not in allowed:
            raise ValueError(f"unverified {context} instruction {op} in {name} at candidate {pc:#x}")
    return code


def _verify_sites(p, words, expected, context, *, decoded=None):
    """Check all uses of each linked literal and direct call target.

    For multiple uses by one caller the expected list is in instruction
    order. Return the decoded callers so an argument check can reject
    incoming edges that bypass the setup of an indirect call.
    """
    callers = {}
    uses = {pair: [ops] if isinstance(ops, str) else list(ops)
            for pair, ops in expected.items()}
    for pc, target in _operands(p, words, context):
        # Resolve only candidates covered by exactly one linked function.
        # An instruction crossing the candidate byte rules out a reference
        # only if all branches decode without overlap or unresolved jumps.
        owners = [(start, size, name) for start, (size, name) in p.symbols.items()
                  if start <= pc < start + size]
        if (not owners and context == "TLS" and target == "pthread_key_create"
                and _sdio_masks(p, pc)):
            continue
        if (not owners and context == "TLS" and target == "vTaskSetThreadLocalStoragePointerAndDelCallback"
                and _digest_literals(p, pc)):
            continue
        if (not owners and context == "shutdown"
                and target in ("esp_register_shutdown_handler", "esp_unregister_shutdown_handler")
                and sqlite.is_strftime_literal(p, pc)):
            continue
        if len(owners) != 1:
            raise ValueError(f"unverified {context} reference to {target} at {pc:#x}")
        start, size, name = owners[0]
        frames = p.frames.get(start)
        if frames is not None and len(frames) == 1:
            frame, = frames
        elif frames is None and (name, size) == ("ieee80211_encap_esfbuf", 1104):
            # This vendor object has no unwind record. A BBCI operand
            # followed by L32R can look like a direct call to vprintf_null.
            # Check its ENTRY and decode every reachable branch below.
            # This establishes instruction boundaries only, never a stack
            # allowance for the Wi-Fi task or an allowed call site.
            frame = 96
        else:
            raise ValueError(f"unverified {context} reference to {target} at {pc:#x}")
        code = reference_body(p, start, size, name, frame, pc, context, decoded)
        if any(at < pc < end for at, (end, _, _) in code.items()):
            continue
        ops = uses.get((name, target))
        if not ops or pc not in code or code[pc][1] != ops.pop(0):
            raise ValueError(f"unexpected {context} reference to {target} in {name} at {pc:#x}")
        callers[name] = code
    if missing := [key for key, ops in uses.items() if ops]:
        raise ValueError(f"missing {context} references: {missing}")
    return callers


def verify_netconn_callbacks(p):
    """Trace the pinned lwIP socket constructor and TCP accept inheritance.

    Assume normal lwIP object lifetime, no writes to the callback field
    after allocation and a valid listener argument at accept_function.
    """
    new = "netconn_new_with_proto_and_callback"
    alloc = "netconn_alloc"
    event = "event_callback"
    create = "lwip_socket"
    accept = "accept_function"
    # Only the constructors create a netconn. Other users of the event
    # handler cannot install it or replace it in a socket by calling it.
    sites = _verify_sites(p, {new: 0, alloc: 0}, {
        (create, new): ["call8"] * 3,
        (new, alloc): "call8", (accept, alloc): "call8",
    }, "netconn")
    start, size = p.by_name[alloc]
    sites[alloc] = reference_body(p, start, size, alloc, 32, start, "netconn")

    def sequence(name, offset, expected):
        # No branch may skip a register setup or enter at the call itself.
        code = sites[name]
        first = pc = p.by_name[name][0] + offset
        for instruction in expected.split("|"):
            if pc not in code:
                raise ValueError(f"missing netconn setup in {name}")
            pc, op, args = code[pc]
            if op == "l32r":
                literal = int(args[1].split()[0], 16)
                args = [args[0], event] if p._word(p.elf, literal) == p.by_name[event][0] else []
            elif op == "call8":
                args = [p.symbols.get(int(args[0].split()[0], 16), (0, "?"))[1]]
            if (op + " " + ",".join(args)).strip() != instruction:
                raise ValueError(f"unverified netconn setup in {name}")
        for _, op, args in code.values():
            if op in ("loop", "loopnez") or (
                    (op in xt.BRANCHES or op == "j") and first < int(args[-1].split()[0], 16) < pc):
                raise ValueError(f"unexpected netconn setup branch in {name}")

    # CALL8 rotates a12 to a4 and a11 to a3. All three socket types
    # supply the same handler. Accept copies it from the parent's slot.
    sequence(create, 0x13, f"l32r a12,{event}|addi a2,a2,-2|movi a10,64|"
             f"extui a11,a4,0,8|movnez a10,a8,a2|call8 {new}")
    sequence(create, 0x49, f"l32r a12,{event}|movi a11,0|call8 {new}")
    sequence(create, 0x5b, f"l32r a12,{event}|addi a2,a2,-2|movi a10,16|"
             f"movi a11,0|movnez a10,a8,a2|call8 {new}")
    sequence(new, 0, f"entry a1,80|mov.n a10,a2|mov.n a11,a4|call8 {alloc}")
    sequence(accept, 0x36, f"l32i a11,a2,48|l32i a10,a2,0|call8 {alloc}")
    sequence(alloc, 0, "entry a1,32|movi.n a10,7|call8 __wrap_memp_malloc|mov.n a7,a2|mov.n a2,a10")
    sequence(alloc, 0x39, "addi a10,a2,16|call8 sys_mbox_new")
    sequence(alloc, 0x59, "mov.n a11,a2|movi.n a10,7|call8 __wrap_memp_free")
    # Track every path to RETW. A non-null return must be the allocated
    # pointer with the original second argument stored at offset 48.
    pending = [(start, False, False)]
    seen = set()
    while pending:
        state = pending.pop()
        if state in seen:
            continue
        seen.add(state)
        pc, initialized, null = state
        end, op, args = sites[alloc][pc]
        if op == "retw.n":
            if not (initialized or null):
                raise ValueError("uninitialized netconn callback")
            continue
        if op == "call8" and pc - start not in (5, 0x3c, 0x5d):
            raise ValueError("unexpected netconn helper")
        if op in xt.WRITES and args[0] in ("a2", "a3"):
            if op == "mov.n" and args == ["a2", "a10"] and pc == start + 10:
                initialized = null = False
            elif op == "movi.n" and args == ["a2", "0"]:
                null = True
            else:
                raise ValueError("unverified netconn pointer or callback")
        if op in xt.STORES:
            if args == ["a3", "a2", "48"] and op == "s32i.n":
                initialized = True
            elif args[1] != "a2" or int(args[2], 0) > 44:
                raise ValueError("unverified netconn store")
        if op in xt.BRANCHES or op == "j":
            pending.append((int(args[-1].split()[0], 16), initialized, null))
        elif op not in xt.WRITES | xt.STORES | {"entry", "call8"}:
            raise ValueError("unverified netconn allocator instruction")
        if op != "j":
            pending.append((end, initialized, null))
    return {name: hex(p.by_name[name][0]) for name in (create, new, accept, alloc, event)}


def verify_shutdown(p, rules, restart):
    """Check all linked writers and the arguments of both registrations."""
    reg, clear = "esp_register_shutdown_handler", "esp_unregister_shutdown_handler"
    timer = "esp_timer_impl_init_system_time"
    start, stop = "set_default_wifi_handlers", "clear_default_wifi_handlers$isra$0"
    slot = "shutdown_handlers"
    address, length = p.by_name[slot]
    if length != 20 or not re.search(rf"^{address:x} 00000014 b shutdown_handlers$", p.listing, re.M):
        raise ValueError("unverified shutdown table")
    code = _verify_sites(p, {reg: 1, clear: 1, slot: 1}, {
        (reg, slot): ("l32r", "l32r"), (clear, slot): ("l32r", "l32r"),
        ("esp_restart", slot): "l32r", (timer, reg): "call8",
        (start, reg): "l32r", (stop, clear): "l32r",
    }, "shutdown", decoded={"esp_restart": restart})
    literals = {p.by_name[n][0]: n for n in (
        reg, clear, slot, "esp_sync_timekeeping_timers", "esp_wifi_stop")}

    def instructions(name):
        return rules._instructions(p, name, literals, blocks=True)

    def edges(name):
        return [(i, int(args[-1].split()[0], 16))
                for i, pc in enumerate(sorted(code[name]))
                for _, op, args in (code[name][pc],)
                if op in xt.BRANCHES or op in ("j", "loop", "loopnez")]

    # Validate that the only store is the argument or zero, in one
    # of the five words. Check branch and hardware loop targets too.
    def writer(name, expected, targets):
        ops = ["j" if op.startswith("j ") else op for op in instructions(name)]
        points = sorted(code[name])
        if (ops != expected.split("|") or
                edges(name) != [(i, points[j]) for i, j in targets]):
            raise ValueError(f"unverified shutdown writer {name}")

    writer(reg, "entry a1,32|l32r a9,shutdown_handlers|movi a11,0|movi a10,5|loop a10|"
           "l32i a8,a9,0|addi a9,a9,4|beq a8,a2|bnez a8|l32r a9,shutdown_handlers|"
           "addx4 a11,a11,a9|s32i a2,a11,0|mov a2,a8|j|addi a11,a11,1|"
           "movi a2,0x101|j|movi a2,0x103|retw",
           [(4, 15), (7, 17), (8, 14), (13, 18), (16, 18)])
    writer(clear, "entry a1,32|l32r a8,shutdown_handlers|movi a10,0|movi a9,5|loop a9|"
           "l32i a11,a8,0|addi a8,a8,4|bne a11,a2|l32r a8,shutdown_handlers|"
           "movi a2,0|addx4 a10,a10,a8|s32i a2,a10,0|j|addi a10,a10,1|movi a2,0x103|retw",
           [(4, 14), (7, 13), (12, 15)])

    for caller, sequence in (
            (timer, ["l32r a10,esp_sync_timekeeping_timers", "s32i a7,a9,4",
                     "s32i a6,a9,0", "call8 " + reg]),
            (start, ["l32r a10,esp_wifi_stop", "l32r a8," + reg, "callx8 a8"]),
            (stop, ["l32r a10,esp_wifi_stop", "l32r a8," + clear, "callx8 a8"])):
        ops = instructions(caller)
        if ops.count(sequence[0]) != 1:
            raise ValueError(f"unverified shutdown argument in {caller}")
        i = ops.index(sequence[0])
        points = sorted(code[caller])[i:i + len(sequence)]
        if (ops[i:i + len(sequence)] != sequence or
                any(target in points[1:] for _, target in edges(caller)) or
                any(code[caller][pc][0] != nxt for pc, nxt in zip(points, points[1:]))):
            raise ValueError(f"unverified shutdown call in {caller}")


def verify_formatter_recursion(p):
    """Bound the direct newlib unbuffered-stream recursion.

    The first formatter requires (flags & 26) == 10 and a valid fd.
    The helper stores flags & ~2 at temporary FILE + 12, leaves write
    enabled, and supplies a non-null buffer at +16. The next invocation
    skips __swsetup_r and fails the mask test. This does not bound
    re-entry from other libc routines or a driver logging recursively.
    Assume the locale and lock routines respect their arguments, the
    temporary stack buffer is non-null and the ABI preserves caller data.
    """
    targets = ("__sbprintf", "_vfprintf_r", "__retarget_lock_init_recursive",
               "__retarget_lock_release_recursive", "__retarget_lock_acquire_recursive",
               "__sinit", "__swsetup_r", "strlen", "_localeconv_r")
    names = {p.by_name[n][0]: n for n in targets}

    def check(name, target, expected):
        start, size = p.by_name[name]
        frame, = p.frames[start]
        block = p._blocks(p.elf, start + size)
        switch = _FormatterSwitch(p) if name == "_vfprintf_r" else None
        code = xt.decode(block(start), start, size, frame, disassemble_at=block,
                         platform=switch)
        if switch:
            switch.verify(code, start)
        # Match the entire setup through the sole direct call. Preserve
        # branch destinations and reject any later jump into this prefix.
        sequence = []
        end = None
        branches = []
        sites = {}
        for pc, (after, op, args) in sorted(code.items()):
            if op in ("loop", "loopnez"):
                raise ValueError(f"unverified formatter loop in {name}")
            if op == "l32r" and end is None:
                word = p._word(p.elf, int(args[-1].split()[0], 16))
                if word == p.by_name[target][0]:
                    raise ValueError(f"unexpected indirect formatter reference in {name}")
                args = [args[0], names.get(word, "?")]
            elif op == "call8":
                args = [names.get(int(args[0].split()[0], 16), "?")]
                if args[0] == target:
                    if end is not None:
                        raise ValueError(f"duplicate formatter call in {name}")
                    end = after
            elif op in xt.BRANCHES or op == "j":
                dest = int(args[-1].split()[0], 16)
                branches.append((pc, dest))
                args = [*args[:-1], hex(dest - start)]
            if end is None or pc < end:
                sites[pc - start] = len(sequence)
                sequence.append((op.removesuffix(".n") + " " + ",".join(args)).strip())
        # A late error can return to the -1 result block, which jumps to
        # the epilogue without reaching the unbuffered helper.
        # Compressed instruction substitutions can shift later labels.
        # Pin the landing instruction of each branch within the prefix.
        labels = {0x44: 24, 0x62: 34, 0x72: 40, 0x89: 48, 0x91: 51, 0xa9: 59, 0xd9: 75}
        if switch and (any(sites.get(pc) != index for pc, index in labels.items())
                       or 0xfc in sites):
            raise ValueError("unverified formatter branch destination")
        if (end is None or sequence != expected.split("|")
                or (switch and min(switch.targets) < end)
                or any(pc >= end and dest < end and not (switch and dest == start + 0x89)
                       for pc, dest in branches)):
            raise ValueError(f"unverified formatter recursion in {name}")

    check("__sbprintf", "_vfprintf_r",
        "entry a1,0x120|mov a8,a7|mov a7,a2|movi a2,240|add a2,a1,a2|s32i a8,a2,8|"
        "l16ui a8,a3,12|movi a9,-3|and a8,a8,a9|s16i a8,a1,140|l32i a8,a3,100|s32i a6,a2,4|"
        "s32i a8,a1,228|l16ui a8,a3,14|movi a6,128|s16i a8,a1,142|l32i a8,a3,32|"
        "s32i a6,a1,136|s32i a8,a1,160|l32i a8,a3,40|s32i a6,a1,148|add a6,a1,a6|s32i a5,a2,0|"
        "s32i a8,a1,168|addi a10,a6,88|movi a8,0|s32i a8,a1,152|s32i a1,a1,128|s32i a1,a1,144|"
        "l32r a8,__retarget_lock_init_recursive|callx8 a8|l32i a13,a2,0|l32i a14,a2,4|"
        "l32i a15,a2,8|mov a12,a4|mov a11,a6|or a10,a7,a7|or a1,a1,a1|call8 _vfprintf_r")
    check("_vfprintf_r", "__sbprintf",
        "entry a1,0x320|s32i a4,a1,0x27c|mov a10,a2|s32i a5,a1,0x270|s32i a6,a1,0x274|"
        "s32i a7,a1,0x278|s32i a2,a1,0x284|s32i a3,a1,0x280|or a1,a1,a1|call8 _localeconv_r|"
        "l32i a8,a10,0|addi a4,a1,16|mov a10,a8|s32i a8,a1,0x2c4|l32r a8,strlen|callx8 a8|"
        "l32i a8,a1,0x284|s32i a10,a1,0x2b4|beqz a8,0x44|l32i a8,a8,40|bnez a8,0x44|"
        "l32i a10,a1,0x284|or a1,a1,a1|call8 __sinit|l32i a8,a1,0x280|l32i a8,a8,100|"
        "bbsi a8,0,0x62|l32i a8,a1,0x280|l16ui a8,a8,12|bbsi a8,9,0x62|l32i a8,a1,0x280|"
        "l32i a10,a8,88|l32r a8,__retarget_lock_acquire_recursive|callx8 a8|l32i a8,a1,0x280|"
        "l16ui a8,a8,12|bbci a8,3,0x72|l32i a8,a1,0x280|l32i a8,a8,16|bnez a8,0xa9|"
        "l32i a11,a1,0x280|l32i a10,a1,0x284|or a1,a1,a1|call8 __swsetup_r|beqz a10,0xa9|"
        "l32i a8,a1,0x280|l32i a8,a8,100|bbci a8,0,0x91|movi a8,-1|s32i a8,a1,0x2b8|j 0x2c90|"
        "l32i a8,a1,0x280|l16ui a8,a8,12|bbsi a8,9,0x89|l32i a8,a1,0x280|l32i a10,a8,88|"
        "l32r a8,__retarget_lock_release_recursive|callx8 a8|j 0x89|l32i a8,a1,0x280|"
        "l16si a9,a8,12|movi a8,26|and a8,a9,a8|bnei a8,10,0xfc|l32i a8,a1,0x280|"
        "l16si a8,a8,14|bltz a8,0xfc|l32i a8,a1,0x280|l32i a8,a8,100|bbsi a8,0,0xd9|"
        "bbsi a9,9,0xd9|l32i a8,a1,0x280|l32i a10,a8,88|"
        "l32r a8,__retarget_lock_release_recursive|callx8 a8|l32i a13,a4,0x260|"
        "l32i a14,a4,0x264|l32i a15,a4,0x268|l32i a12,a1,0x27c|l32i a11,a1,0x280|"
        "l32i a10,a1,0x284|addmi a4,a4,0x200|or a1,a1,a1|call8 __sbprintf")


def bind_log(p, rules):
    """The IDF logger can call the libc formatter or MicroPython's null sink."""
    verify_formatter_recursion(p)
    slot, setter, silent = "esp_log_vprint_func", "esp_log_set_vprintf", "vprintf_null"
    address, size = p.by_name[slot]
    if size != 4 or p.words(p.elf, address, size) != [p.by_name["vprintf"][0]]:
        raise ValueError("unverified initial IDF log sink")
    code = _verify_sites(p, {slot: 2, setter: 1, silent: 1}, {
        ("esp_log", slot): "l32r", ("esp_log_va", slot): "l32r",
        (setter, slot): "l32r", ("mp_task", silent): "l32r",
        ("mp_task", setter): ("l32r", "l32r"),
    }, "IDF log")
    # The only exchange either installs the null sink or restores a value
    # returned by a prior exchange. Early exit may leave the null sink set.
    literals = {p.by_name[n][0]: n for n in (slot, setter, silent,
                "__atomic_exchange_4", "pyexec_raw_repl")}
    def body(name):
        return rules._instructions(p, name, literals, blocks=True)

    exchange = ("entry a1,32|l32r a10,esp_log_vprint_func|mov a11,a2|movi a12,5|"
                "l32r a8,__atomic_exchange_4|callx8 a8|mov a2,a10|retw")
    if body(setter) != exchange.split("|"):
        raise ValueError("unverified IDF log exchange")
    # Both readers only dereference the slot as a function pointer.
    read = ("l32r a8,esp_log_vprint_func|l32i a11,a1,0|l32i a8,a8,0|"
            "l32i a12,a1,4|l32i a13,a1,8|mov a10,a4|callx8 a8|retw").split("|")
    for reader in ("esp_log", "esp_log_va"):
        if body(reader)[-len(read):] != read:
            raise ValueError(f"unverified IDF log reader {reader}")
    # Xtensa CALL8 preserves a6 across pyexec_raw_repl. No control flow
    # may jump directly into the swap or the restore sequence.
    sequence = ("l32r a10,vprintf_null|l32r a8,esp_log_set_vprintf|callx8 a8|"
                "or a6,a10,a10|call8 pyexec_raw_repl|bnez a10|or a10,a6,a6|"
                "l32r a8,esp_log_set_vprintf|callx8 a8").split("|")
    task = code["mp_task"]
    ops = body("mp_task")
    if sequence[0] not in ops or len(ops) != len(task):
        raise ValueError("missing IDF log exchange in the VM")
    index = ops.index(sequence[0])
    points = sorted(task)[index:index + len(sequence)]
    targets = {int(args[-1].split()[0], 16) for _, op, args in task.values()
               if op in xt.BRANCHES or op in ("j", "loop", "loopnez")}
    if (ops[index:index + len(sequence)] != sequence or targets.intersection(points[1:])
            or any(task[a][0] != b for a, b in zip(points, points[1:]))):
        raise ValueError("unverified VM log sink restoration")
    p.tables[address, 0] = {p.by_name[n][0] for n in ("vprintf", silent)}


def _task_destructors(p, body, require):
    """Cover both empty and populated TLS on every task deletion.

    The socket receiver can acquire a pthread semaphore. Walk all three
    linked destructors, including the C++ exception cleanup and abort,
    regardless of which keys a particular deleted task actually used.
    """
    register = "pthread_key_create"
    setter = "vTaskSetThreadLocalStoragePointer"
    callback = setter + "AndDelCallback"
    verify_tls_sites(p)
    require(body("sys_init"),
            "l32r a11,sys_thread_sem_free|l32r a10,sys_thread_sem_key|call8 pthread_key_create",
            "lwIP destructor")
    require(body("wifi_thread_semphr_get_wrapper"),
            "l32r a11,wifi_thread_semphr_free|or a10,a7,a7|l32r a8,pthread_key_create|callx8 a8",
            "Wi-Fi destructor")
    require(body("_GLOBAL__sub_I__ZN17__eh_globals_init7_S_initE"),
            "l32r a11,eh_globals_dtor(void*)|l32r a10,?|l32r a8,pthread_key_create|callx8 a8",
            "C++ destructor")
    require(body(register),
            "s32i a8,a7,0|s32i a3,a7,4|s32i a9,a7,8|s32i a7,a11,0",
            "pthread key publication")
    require(body("pthread_setspecific"),
            f"movi a11,0|l32r a13,{CLEANUP}|mov a12,a10|mov a10,a11|"
            f"l32r a8,{callback}|callx8 a8", "pthread callback")
    require(body(callback),
            "addx4 a2,a3,a2|l32r a10,xKernelLock|s32i a4,a2,92|s32i a5,a2,100",
            "pthread TCB slots")
    # The plain setter can address the upper two words. Its sole user
    # installs the current VM state in slot one, below both callbacks.
    require(body("mp_thread_set_state"),
            f"movi a11,1|movi a10,0|l32r a8,{setter}|callx8 a8", "VM thread slot")
    require(body(setter), "addx4 a3,a3,a2|s32i a4,a3,92", "VM TCB slot")
    p.tables[WITH_PTHREAD, 100] = {p.by_name[CLEANUP][0]}
    p.tables[WITH_PTHREAD, 104] = {0}
    p.tables[p.by_name["s_keys"][0], 0] = {KEY, 0}
    p.tables[KEY, 8] = {KEY, 0}
    p.tables[KEY, 4] = {p.by_name[name][0] for name in DESTRUCTORS}


def _cleanup(p, listing, body, require):
    # All modeled tasks inherit the three standard streams. Verify the
    # callback and stream slots copied by newlib and the pthread hooks.
    _task_destructors(p, body, require)
    require(body("esp_libc_init"),
            "l32r a8,_impure_data|l32r a9,_global_impure_ptr|movi a10,4|"
            "s32i a8,a9,0|l32r a9,esp_cleanup_r|s32i a9,a8,40", "newlib cleanup")
    require(body("esp_reent_init"),
            "l32r a8,_impure_data|l32i a9,a8,40|l32i a10,a8,12|l32i a11,a8,8|"
            "l32i a12,a8,4|l32i a8,a8,24|s32i a9,a2,40|s32i a12,a2,4|"
            "s32i a11,a2,8|s32i a10,a2,12", "inherited standard streams")
    for offset, token in STREAMS.items():
        p.tables[REENT, offset] = token
        p.tables[p.by_name["_impure_data"][0], offset] = token
    p.tables[REENT, 40] = {p.by_name["esp_cleanup_r"][0]}
    for slot in (100, 104):
        p.tables[TCB, slot] = {0}
    release = re.findall(r"^([0-9a-f]+) T _xt_coproc_release$", listing, re.M)
    if len(release) != 1:
        raise ValueError("missing coprocessor release")
    p.symbols[int(release[0], 16)] = (65, "_xt_coproc_release")


def _adapters(p, listing, body, require):
    # The Wi-Fi service is already active when boot.py starts the scale.
    # Check its OS dispatch registration and the only coexistence start
    # callback, and walk both the registered and unregistered cases.
    require(body("__esp_system_init_fn_init_coexist"),
            "l32r a10,g_coex_adapter_funcs|movi a2,0|l32r a8,esp_coex_adapter_register|"
            "callx8 a8|l32r a8,coex_pre_init|callx8 a8", "coexistence")
    # MicroPython passes a stack wifi_init_config_t. The first word
    # precedes the WPA table memcpy and is the OS adapter pointer.
    init = body("esp_initialise_wifi")
    require(init, "l32r a8,g_wifi_osi_funcs|l32r a11,g_wifi_default_wpa_crypto_funcs|"
            "s32i a10,a5,8|memw|s8i a7,a5,12|movi a12,44|addi a10,a1,4|"
            "s32i a8,a1,0|l32r a8,memcpy|callx8 a8", "Wi-Fi OS adapter")
    # The linker can relax L32R/CALLX8 to a direct CALL8 within range.
    wifi_init = ("call8 esp_wifi_init" if "call8 esp_wifi_init" in init
                 else "l32r a8,esp_wifi_init|callx8 a8")
    require(init, "or a10,a1,a1|" + wifi_init, "Wi-Fi configuration")
    require(body("esp_wifi_init"), "mov a10,a2|call8 esp_wifi_init_internal", "Wi-Fi config handoff")
    plain(body("esp_wifi_init_internal", 25)[:3],
          "l32i a10,a2,0|or a1,a1,a1|call8 wifi_osi_funcs_register", "Wi-Fi OS registration")
    for slot, pointer, table, size, setter in (
        (COEX, "g_coa_funcs_p", "g_coex_adapter_funcs", 80, "esp_coex_adapter_register"),
        (WIFI, "g_osi_funcs_p", "g_wifi_osi_funcs", 480, "wifi_osi_funcs_register"),
    ):
        setup = body(setter)
        address, actual = p.by_name[table]
        if (actual != size or setup[1] != "l32r a9," + pointer or
                literal(p, setter, 1, "a9") != slot or setup[-3:] !=
                ["s32i a2,a9,0", "mov a2,a8", "retw"]):
            raise ValueError(f"unverified {table} dispatch")
        words = p.words(p.elf, address, size)
        if words[-1] != 0xDEADBEAF:
            raise ValueError(f"invalid {table} magic")
        p.tables[slot, 0] = {address}
        for index, method in enumerate(words[1:-1], 1):
            if method:
                p.tables[address, index * 4] = {method}
    wifi = p.by_name["g_wifi_osi_funcs"][0]
    for offset, target in ((460, "coex_register_start_cb_wrapper"),
                           (164, "xTaskGetCurrentTaskHandle"), (372, "wifi_zalloc_wrapper"),
                           (332, "coffee_wifi_log"), (336, "coffee_wifi_logv")):
        if p.tables.get((wifi, offset)) != {p.by_name[target][0]}:
            raise ValueError(f"unexpected Wi-Fi callback at {offset}")
    require(body("ic_init"),
            "l32r a3,g_osi_funcs_p|l32r a10,esp_wifi_internal_on_coex_start|"
            "l32i a8,a3,0|l32i a8,a8,0x1cc|callx8 a8", "Wi-Fi start callback")
    require(body("coex_register_start_cb_wrapper"),
            "mov a10,a2|call8 coex_register_start_cb", "Wi-Fi callback adapter")
    require(body("coex_core_register_start_cb"),
            "mov a3,a2|mov a2,a10|bnez a10|l32r a8,coex_env|s32i a3,a8,12",
            "coexistence callback publication")
    coex, size = p.by_name["coex_env"]
    if size != 16 or p._word(p.elf, coex + 12):
        raise ValueError("unexpected coexistence start callback")
    p.tables[coex, 12] = {0, p.by_name["esp_wifi_internal_on_coex_start"][0]}
    # The optional LP clock setter is discarded on this board. Require
    # the accessed slot itself to be in the linked zero-initialized BSS.
    clock = literal(p, "coex_update_lpclk_interval", 1, "a8")
    sections = subprocess.check_output([p.objdump, "-h", p.elf], text=True)
    bss = re.findall(r"^\s*\d+ \.dram0\.bss\s+(\w+)\s+(\w+)", sections, re.M)
    if ("coex_wifi_register_update_lpclk_callback" in listing or len(bss) != 1
            or not 0 <= clock - int(bss[0][1], 16) <= int(bss[0][0], 16) - 4):
        raise ValueError("unverified LP clock callback")
    p.tables[clock, 0] = {0}
    # Local lock/unlock symbols are stripped from the vendor archive.
    # Use their linked extent relative to the exported function, then
    # decode reachable instructions, ENTRY, stores and callees as usual.
    anchor = p.by_name["coex_register_start_cb"][0]
    for offset, length, name in ((20, 83, "coex_core_lock"), (104, 62, "coex_core_unlock")):
        if anchor + offset in p.symbols:
            raise ValueError("unexpected coexistence symbol layout")
        p.symbols[anchor + offset] = (length, name)
    plain(body("current_task_is_wifi_task"),
          "entry a1,32|l32r a2,g_osi_funcs_p|l32i a2,a2,0|l32i a10,a2,164|callx8 a10|"
          "l32r a2,s_wifi_task_hdl|movi a8,0|l32i a2,a2,0|sub a10,a2,a10|movi a2,1|"
          "movnez a2,a8,a10|retw", "Wi-Fi task identity")


def bind(p, listing, body, require):
    _options(p, body, require)
    _cleanup(p, listing, body, require)
    _adapters(p, listing, body, require)
    for name in ("g_phyFuns", "radio_starting", "xTaskGetCurrentTaskHandle",
                 "display_reading", "coffee_display_querying_here", "esp_wifi_sta_get_ap_info",
                 "xPortInIsrContext", "coffee_radio_starting_here", "nimble_port_init",
                 "current_task_is_wifi_task", "esp_efuse_utility_fill_buff", "r_ip_funcs_ro"):
        p.tables["radio", name] = frozenset([p.by_name[name][0]])
    p.inputs[p.by_name["esp_efuse_utility_process"][0]] = {
        "a5": p.tables["radio", "esp_efuse_utility_fill_buff"]}


def initial(name):
    if name == "vPortTCBPreDeleteHook":
        return {"a2": frozenset([TCB])}
    if name in ("_reclaim_reent", "esp_cleanup_r"):
        return {"a2": frozenset([REENT])}
    if name == "ieee80211_ioctl":
        return {"a2": "ipc_request"}
    return {}


def private_spill(frame, slot, value):
    if slot == PHY_SPILLS.get(frame.name):
        return value == frame.tables.get(("radio", "g_phyFuns"))
    if frame.name == "rfcal_txiq" and slot == 16:
        return value == frozenset([0x40035acc])
    if frame.name == "esp_efuse_utility_process" and slot == 16:
        return value == frame.tables.get(("radio", "esp_efuse_utility_fill_buff"))
    return False


def compute(frame, op, args, facts):
    name = frame.name
    if name == "btdm_controller_init" and op in ("addi", "addi.n"):
        if facts.get(args[1]) == "stack" and int(args[2], 0) == 32:
            return "config_extension"
    if op == "addmi" and ("radio", "r_ip_funcs_ro") in frame.tables:
        table = frame.tables["radio", "r_ip_funcs_ro"]
        delta = int(args[2], 0)
        if facts.get(args[1]) == table and delta in (0x400, 0x500, 0x900):
            return frozenset([next(iter(table)) + delta])
    if name in MARKERS and name == frame.guard:
        if (op in ("l32i", "l32i.n") and int(args[2], 0) == 0
                and facts.get(args[1]) == frame.tables["radio", MARKERS[name][0]]):
            return "owner_handle"
        if op == "sub" and facts.get(args[1]) == facts.get(args[2]) == "owner_handle":
            return frozenset([0])
        if op in ("movi", "movi.n") and args[1] == "1":
            return "true"
        if op == "nsau" and facts.get(args[1]) == frozenset([0]):
            return "thirty_two"
        if op == "srli" and args[2] == "5" and facts.get(args[1]) == "thirty_two":
            return "true"
        if op == "movnez" and facts.get(args[2]) == frozenset([0]):
            return facts.get(args[0])
    if name == "ieee80211_ioctl":
        if op in ("movi", "movi.n") and args[1] == "1":
            return "queued"
        if op == "or" and "queued" in (facts.get(args[1]), facts.get(args[2])):
            return "queued"
        if (op == "l8ui" and facts.get(args[1]) == "ipc_request"
                and args[2] == "1" and facts.get("queue_bit")):
            return "queued"
    return None


def store(frame, op, args, facts):
    source, base, offset = args
    if frame.name in CALLERS:
        for marker, caller, _ in MARKERS.values():
            if frame.name == caller and facts.get(base) == frame.tables["radio", marker]:
                facts["radio_active"] = (op in ("s32i", "s32i.n") and offset == "0"
                                         and facts.get(source) == "owner_handle")
    if frame.name == "ieee80211_ioctl":
        # The request is private until enqueue. Only the flag byte
        # and completion semaphore are initialized in the posting path.
        if facts.get(base) != "ipc_request":
            raise ValueError("unverified Wi-Fi IPC store")
        if op == "s8i" and offset == "1":
            facts["queue_bit"] = facts.get(source) == "queued"
        elif op not in ("s32i", "s32i.n") or offset != "16":
            raise ValueError("unexpected Wi-Fi IPC request update")


def result(frame, targets):
    if targets == frame.tables.get(("options", 0)):
        return "controller_options"
    if frame.name in CALLERS or frame.name in MARKERS:
        if targets == frame.tables.get(("radio", "xTaskGetCurrentTaskHandle")):
            return "owner_handle"
        if targets == frame.tables.get(("radio", "xPortInIsrContext")):
            return frozenset([0])
    if frame.name in ("coffee_wifi_log", "coffee_wifi_logv"):
        if targets == frame.tables.get(("radio", frame.guard)):
            return "nonnull"
    if (frame.name == "ieee80211_ioctl"
            and targets == frame.tables.get(("radio", "current_task_is_wifi_task"))):
        # Neither owner is the Wi-Fi task. Its handle is compared
        # against s_wifi_task_hdl by the checked predicate above.
        return frozenset([0])
    return None


def branch(frame, op, args, facts):
    value = facts.get(args[0])
    if (frame.name == "esp_cleanup_r" and op == "beq" and value in STREAMS.values()
            and facts.get(args[1]) == value):
        return True
    if (frame.name in MARKERS and frame.name == frame.guard and value == "owner_handle"
            and op in ("bnez", "bnez.n", "beqz", "beqz.n")):
        return op.startswith("bnez")
    if (frame.name == "ieee80211_ioctl" and op in ("bbsi", "bbci")
            and value == "queued" and args[1] == "0"):
        return op == "bbsi"
    if (frame.name in ("r_lld_env_init", "r_lld_env_deinit") and op in ("beqi", "bnei")
            and value == frozenset([0])):
        return (int(args[1], 0) == 0) == (op == "beqi")
    return None


# Vendor archives have no CFI. Pin linked symbol extent and ENTRY bytes.
# This gates frame recognition only. Calls and instructions must still
# pass the same reachability and register checks as functions with CFI.
RADIO_FRAMES = {
    "esf_buf_recycle": (227, 32),
    "esf_buf_recycle_default_handler": (26, 32),
    "esp_wifi_stop": (363, 48),
    "reset_cs_thres": (39, 32),
    "set_rx_sense": (428, 32),
    "read_hw_noisefloor": (22, 32),
    "API_vhci_host_register_callback": (20, 32),
    "_xt_coproc_release": (65, 16),
    "advFilter_stack_enableDupExcListVsCmd": (22, 32),
    "adv_stack_enableClearLegacyAdvVsCmd": (22, 32),
    "ant_btrx_cfg": (129, 32),
    "ant_bttx_cfg": (55, 32),
    "ant_dft_cfg": (33, 32),
    "ant_rx_cfg": (34, 32),
    "ant_tx_cfg": (22, 32),
    "ant_wifirx_cfg": (129, 32),
    "ant_wifitx_cfg": (58, 32),
    "bb_init": (223, 32),
    "bias_reg_set": (100, 32),
    "ble_42_adv_funcs_reset": (97, 32),
    "ble_base_funcs_reset": (170, 32),
    "ble_cmd_handler_register": (36, 32),
    "ble_con_funcs_reset": (158, 32),
    "ble_dtm_funcs_reset": (22, 32),
    "ble_enc_funcs_reset": (63, 32),
    "ble_ext_adv_funcs_reset": (73, 32),
    "ble_ext_scan_funcs_reset": (43, 32),
    "ble_init_funcs_reset": (19, 32),
    "ble_min_conn_interval_enable": (25, 32),
    "ble_scan_funcs_reset": (117, 32),
    "ble_txpwr_set_inter": (292, 32),
    "bt_chan_pwr_interp": (114, 32),
    "bt_controller_txpwr_level_2_index": (53, 32),
    "bt_tx_gain_init": (35, 32),
    "bt_tx_pwctrl_init": (372, 48),
    "bt_txdc_cal": (164, 32),
    "bt_txiq_cal": (155, 32),
    "bt_txpwr_freq": (118, 32),
    "btbb_wifi_bb_cfg2": (24, 32),
    "btdm_controller_deinit": (65, 32),
    "btdm_controller_deinit_internal": (365, 32),
    "btdm_controller_disable": (40, 32),
    "btdm_controller_enable": (62, 32),
    "btdm_controller_enable_sleep": (34, 32),
    "btdm_controller_get_mode": (18, 32),
    "btdm_controller_init": (1472, 80),
    "btdm_funcs_table_destroy": (72, 32),
    "btdm_hli_funcs_register": (90, 32),
    "btdm_hli_get_funcs": (8, 32),
    "btdm_hli_get_null_funcs": (8, 32),
    "btdm_lpclk_select_src": (58, 32),
    "btdm_lpclk_set_div": (56, 32),
    "btdm_osi_funcs_register": (94, 32),
    "btdm_vnd_offload_task_deregister": (22, 32),
    "btdm_vnd_offload_task_register": (36, 32),
    "chan14_mic_cfg": (67, 32),
    "chanSel_stack_enableSetCsaVsCmd": (22, 32),
    "chip_v7_set_chan": (192, 48),
    "chip_v7_set_chan_ana": (28, 32),
    "chip_v7_set_chan_misc": (78, 64),
    "chip_v7_set_chan_offset": (106, 32),
    "coex_core_disable": (52, 32),
    "coex_core_enable": (68, 32),
    "coex_core_init": (7, 32),
    "coex_core_lock": (83, 64),
    "coex_core_unlock": (62, 48),
    "coex_disable": (11, 32),
    "coex_enable": (13, 32),
    "coex_init": (13, 32),
    "coex_pti_v2": (245, 32),
    "coex_update_lpclk_interval": (15, 32),
    "correct_rfpll_offset": (145, 32),
    "current_task_is_wifi_task": (31, 32),
    "dig_gain_check": (69, 32),
    "esp_wifi_internal_on_coex_start": (52, 48),
    "esp_wifi_sta_get_ap_info": (74, 32),
    "esp_wifi_ipc_internal": (254, 32),
    "force_txrx_off": (103, 32),
    "freq_get_i2c_data": (411, 64),
    "freq_i2c_data_write": (70, 128),
    "freq_i2c_write_set": (1404, 48),
    "gen_rx_gain_table": (266, 96),
    "get_bias_ref_code": (107, 32),
    "get_chip_version": (20, 32),
    "get_fm_sar_dout": (22, 32),
    "get_iq_value": (69, 32),
    "get_power_atten": (192, 64),
    "get_power_db": (54, 48),
    "get_rc_dout": (251, 32),
    "get_rf_freq_init": (330, 80),
    "get_rfcal_rxiq_data": (228, 64),
    "get_sar_sig_ref": (49, 32),
    "get_temp_init": (68, 32),
    "get_tone_sar_dout": (51, 48),
    "get_tx_gain_value": (152, 32),
    "i2c_bbpll_set": (158, 32),
    "ieee80211_ioctl": (422, 32),
    "llm_hci_env_deinit": (27, 32),
    "llm_hci_env_init": (44, 32),
    "pbus_rx_dco_cal": (832, 128),
    "pbus_rx_dco_cal_1step": (890, 128),
    "phy_11p_set": (430, 32),
    "phy_2448m_spur_pwr": (298, 48),
    "phy_bbpll_en_usb": (14, 32),
    "phy_check_rx_sat": (130, 48),
    "phy_close_rf": (8, 32),
    "phy_dig_reg_backup": (18, 32),
    "phy_force_rx_gain_trig": (82, 32),
    "phy_freq_correct": (349, 32),
    "phy_freq_module_resetn": (40, 32),
    "phy_get_i2c_data": (129, 32),
    "phy_get_rf_cal_version": (8, 32),
    "phy_get_romfunc_addr": (203, 32),
    "phy_get_vdd33": (130, 32),
    "phy_i2c_bbtop_wakeup": (54, 32),
    "phy_i2c_init2": (628, 32),
    "phy_init_param_set": (17, 32),
    "phy_param_track_tot": (104, 32),
    "phy_rfcal_data_check": (99, 32),
    "phy_rfcal_data_check_value": (783, 80),
    "phy_rfcal_data_sub": (68, 32),
    "phy_rx_table_init": (66, 32),
    "phy_set_freq": (22, 48),
    "phy_set_mac_data": (27, 32),
    "phy_set_most_tpw": (30, 32),
    "phy_set_tx_seed": (30, 32),
    "phy_wait_freq_hw_hop_done": (11, 32),
    "phy_wakeup_init": (51, 32),
    "phy_wifi_enable_set": (35, 32),
    "phy_xpd_tsens": (29, 32),
    "pll_cap_mem_update": (128, 32),
    "pp_post": (314, 48),
    "pwdet_code_cal": (38, 32),
    "pwdet_ref_code": (101, 32),
    "pwdet_tone_start": (101, 32),
    "pwr_limit_force": (72, 64),
    "r_hci_tl_env_deinit": (42, 32),
    "r_hci_tl_env_init": (51, 32),
    "r_intc_deinit": (47, 32),
    "r_lld_env_deinit": (99, 32),
    "r_lld_env_init": (108, 32),
    "r_llm_env_deinit": (118, 32),
    "r_llm_env_init": (146, 32),
    "r_sdk_cfg_priv_opts_ext_get": (8, 32),
    "r_sdk_config_get_opts_ext": (8, 32),
    "ram_bt_get_tx_gain": (231, 128),
    "ram_bt_set_tx_gain": (110, 64),
    "ram_bt_track_tx_power": (24, 32),
    "ram_disable_wifi_agc": (67, 32),
    "ram_enable_wifi_agc": (67, 32),
    "ram_fe_i2c_reg_renew": (170, 32),
    "ram_get_chan_target_power": (131, 48),
    "ram_get_rate_fcc_index": (84, 32),
    "ram_i2c_master_reset": (83, 32),
    "ram_iq_est_enable": (183, 32),
    "ram_phy_close_rf": (84, 32),
    "ram_phy_dis_hw_set_freq": (32, 32),
    "ram_phy_en_hw_set_freq": (24, 32),
    "ram_phy_i2c_init1": (446, 112),
    "ram_phy_wakeup_init": (318, 32),
    "ram_read_sar2_code": (29, 48),
    "ram_set_chan_cal_interp": (104, 32),
    "ram_set_noise_floor": (5, 32),
    "ram_set_pbus_reg": (74, 32),
    "ram_set_txcap_reg": (187, 48),
    "ram_temp_to_power": (56, 32),
    "ram_tsens_code_read": (48, 32),
    "ram_tsens_temp_read": (19, 32),
    "ram_txpwr_cal_track": (282, 48),
    "ram_wifi_get_tx_gain": (239, 112),
    "ram_wifi_set_tx_gain": (216, 96),
    "ram_wifi_track_tx_power": (24, 32),
    "ram_wifi_tx_dig_gain": (76, 48),
    "ram_wifi_tx_dig_gain_reg": (160, 32),
    "ram_write_pll_cap": (52, 32),
    "rc_cal": (354, 64),
    "read_pll_cap": (54, 32),
    "register_chipv7_phy": (366, 272),
    "register_chipv7_phy_init_param": (284, 64),
    "restart_cal": (94, 32),
    "rf_cal_data_backup": (17, 32),
    "rf_cal_data_recovery": (37, 32),
    "rf_init": (200, 48),
    "rfcal_pwrctrl": (398, 96),
    "rfcal_rxiq": (94, 48),
    "rfcal_txcap": (271, 48),
    "rfcal_txiq": (313, 64),
    "rfpll_cap_correct": (452, 80),
    "rfpll_cap_init_cal": (194, 48),
    "rfpll_cap_track": (168, 48),
    "rfpll_set_freq": (97, 32),
    "rfrx_sat_rst": (91, 32),
    "rx_11b_opt": (295, 32),
    "rx_agc_reg_opt": (118, 32),
    "rx_chan_dc_sort": (145, 48),
    "rxdc_est_min": (111, 48),
    "rxiq_cover_mg_mp": (204, 80),
    "rxiq_get_mis": (274, 48),
    "rxiq_set_reg": (132, 32),
    "save_pbus_reg": (74, 32),
    "scan_stack_enableAdvFlowCtrlVsCmd": (64, 32),
    "sdk_config_extend_set_pll_track": (22, 32),
    "sdk_config_overwrite_priv_opts": (23, 32),
    "sdk_config_set_derived_opts": (35, 32),
    "sdk_config_set_mask": (10, 32),
    "sdk_config_set_opts_ext": (18, 32),
    "set_chan_freq_hw_init": (150, 32),
    "set_chan_freq_sw_start": (182, 32),
    "set_channel_rfpll_freq": (68, 32),
    "set_pbus_mem": (524, 224),
    "set_rf_freq_offset": (19, 48),
    "set_rfpll_freq": (72, 32),
    "set_rx_gain_cal_dc": (691, 144),
    "set_rx_gain_cal_iq": (694, 128),
    "set_rx_gain_param": (364, 64),
    "set_rx_gain_table": (684, 544),
    "spur_coef_cfg_new": (324, 48),
    "start_tx_tone_step": (313, 32),
    "stop_tx_tone": (124, 32),
    "tsens_read_init_new": (86, 32),
    "tx_cap_init": (183, 32),
    "tx_gain_set": (234, 240),
    "tx_pwctrl_init": (108, 32),
    "tx_pwctrl_init_cal": (261, 96),
    "txcal_debuge_mode": (100, 32),
    "txcal_work_mode": (42, 32),
    "txdc_cal_init": (127, 32),
    "txdc_cal_v70": (367, 48),
    "txiq_cal_init": (87, 48),
    "txiq_cover": (297, 64),
    "txiq_get_mis_pwr": (159, 32),
    "txiq_set_reg": (106, 32),
    "txpwr_offset": (103, 32),
    "txtone_linear_pwr": (59, 48),
    "ulp_code_track": (104, 32),
    "ulp_ext_code_set": (98, 32),
    "wait_freq_set_busy": (62, 32),
    "wait_hw_freq_busy": (22, 32),
    "wait_rfpll_cal_end": (62, 32),
    "wifi_api_lock": (71, 32),
    "wifi_api_unlock": (33, 32),
    "wifi_get_init_state": (10, 32),
    "wifi_init_completed": (42, 32),
    "wifi_is_stop_in_progress": (11, 32),
    "wifi_log": (140, 112),
    "wr_rf_freq_mem": (95, 32),
    "wr_rx_gain_mem": (485, 96),
    "write_rfpll_sdm": (98, 32),
}
