"""Verify linked SQLite configuration, scalar reads and parameter lifetimes on the ESP32-S3.

The pinned amalgamation keeps the logger in private sqlite3Config.xLog.
Its only setter is sqlite3_config(SQLITE_CONFIG_LOG, ...). Verify the
initial value, linked entry points and actual dispatch operands before
excluding the optional logger. Bind both linked allocator families and
the default page cache for startup and shutdown. Database configuration
also needs the optional benign allocation hooks. sqlite3_step stays open.
"""
import re
import subprocess

if __package__:
    from . import check_rust_stack as xt, check_firmware_stacks as elf
else:
    import check_rust_stack as xt
    import check_firmware_stacks as elf

STORE = "<coffee::storage::sqlite_adapter::statements::connection::Store>::"
OPEN = STORE + "open"

# The storage task configures PAGECACHE, HEAP, MEMSTATUS and PCACHE_HDRSZ.
# SQLite also installs default MALLOC and PCACHE2 methods during startup.
OWNER = {7, 8, 9, 24}
DEFAULTS = {4, 18}
OPTIONS = OWNER | DEFAULTS
CONFIG = "sqlite3_config"


def _argument(code, call, register):
    # A branch into the middle of argument setup could skip a MOVI.
    # Only use a constant defined in the same straight-line basic block.
    destinations = {int(args[-1].split()[0], 16)
                    for _, op, args in code.values() if op in xt.BRANCHES or op == "j"}
    preceding = {end: (start, op, args) for start, (end, op, args) in code.items()}
    while call not in destinations and call in preceding:
        call, op, args = preceding[call]
        if op in xt.WRITES and args[0] == register:
            if register == "a11" and op == "l32r":
                if value := re.search(r"\(([0-9a-f]+)\b", args[1]):
                    return int(value[1], 16)
            if register == "a10" and op in ("movi", "movi.n"):
                return int(args[1], 0)
            break
        if op not in xt.WRITES | xt.STORES | {"nop", "nop.n", "memw"}:
            break
    raise ValueError(f"unverified SQLite configuration argument at {call:#x}")


def _calls(owner, name, config, indirect, *, register="a10"):
    start, size = owner.by_name[name]
    block = owner._blocks(owner.elf, start + size)
    frame, = owner.frames[start]
    code = xt.decode(block(start), start, size, frame, disassemble_at=block)
    sites = {}
    literals = set()
    for pc, (following, op, args) in code.items():
        if op == "call8" and int(args[0].split()[0], 16) == config:
            sites[pc] = _argument(code, pc, register)
        elif op == "l32r" and re.search(rf"\({config:x}\b", args[1]):
            if not indirect:
                raise ValueError("unexpected indirect SQLite configuration")
            literals.add(int(args[1].split()[0], 16))
            # Verify that the function address goes straight to CALLX8.
            # No copy, escape or additional use of the target register.
            at = following
            while at in code:
                end, instr, operands = code[at]
                if instr == "callx8" and operands == [args[0]]:
                    sites[pc] = _argument(code, at, register)
                    break
                if instr not in xt.WRITES | xt.STORES or args[0] in operands:
                    raise ValueError(f"ambiguous SQLite configuration literal at {pc:#x}")
                at = end
            else:
                raise ValueError("dangling SQLite configuration literal")
    return sites, literals


def _pointers(path, address):
    raw = path.read_bytes()
    target = address.to_bytes(4, "little")
    pointers = set()
    for section in elf._elf_headers(raw)[0]:
        if not (section[2] & 2) or section[1] == 8:
            continue
        data = elf._contents(raw, section)
        index = data.find(target)
        while index >= 0:
            pointers.add(section[3] + index)
            index = data.find(target, index + 1)
    return pointers


MEMORY = ("Malloc", "Free", "Realloc", "Size", "Roundup", "Init", "Shutdown")
CACHE = ("Init", "Shutdown", "Create", "Cachesize", "Pagecount", "Fetch",
         "Unpin", "Rekey", "Truncate", "Destroy", "Shrink")


def _methods(owner, name, entries):
    size = 4 * len(entries)
    matches = [pc for symbol, (pc, length) in owner.by_name.items()
               if symbol.split("$")[0] == name and length == size]
    if len(matches) != 1:
        raise ValueError(f"unknown SQLite method table {name} ({size} bytes)")
    address, = matches
    targets = [owner.by_name[n][0] if isinstance(n, str) else n for n in entries]
    if owner.words(owner.elf, address, size) != targets:
        raise ValueError(f"changed SQLite method table {name}")
    return address


def _startup_checks(owner, options):
    # On a cold start xMalloc and the page cache xInit may be null.
    # Record the exact loads that test for installation. In particular
    # the later reload of xInit *after* installing the cache is a call,
    # not a second optional test.
    start, size = owner.by_name["sqlite3Initialize"]
    block = owner._blocks(owner.elf, start + size)
    frame, = owner.frames[start]
    code = xt.decode(block(start), start, size, frame, disassemble_at=block)
    previous = {end: pc for pc, (end, _, _) in code.items()}
    checks = set()
    for call, option in options.items():
        branch = call
        for _ in range(4):  # literal, option, alignment and CALL8
            branch = previous[branch]
        load = previous[branch]
        offset = 32 if option == 4 else 108
        _, op, args = code[branch]
        if (code[load][1].removesuffix(".n") != "l32i"
                or code[load][2] != ["a8", "a7", str(offset)]
                or op.removesuffix(".n") != "bnez" or args[0] != "a8"
                or int(args[1].split()[0], 16) != code[call][0]):
            raise ValueError("unverified SQLite default method guard")
        checks.add(load)
    return checks


def _allocators(owner, state, config, options):
    # The pinned engine copies exactly these three tables into private
    # storage. No application CONFIG_MALLOC or CONFIG_PCACHE2 call is
    # admitted by bind(). Follow *both* allocator families, even though
    # the usual boot path selects the dedicated PSRAM heap.
    default = _methods(owner, "defaultMethods",
                       ["sqlite3Mem" + k for k in MEMORY] + [0])
    heap = _methods(owner, "memsys5Methods", ["memsys5" + k for k in MEMORY] + [0])
    cache = _methods(owner, "defaultMethods", [1, 0] + ["pcache1" + k for k in CACHE])
    if (any(owner.words(owner.elf, state + 32, 32)) or
            any(owner.words(owner.elf, state + 100, 52))):
        raise ValueError("unexpected initial SQLite allocator")
    # Require the table literal to reach the second argument on the
    # straight-line path into each internal call. A branch past its load
    # would permit an arbitrary table even with the correct option.
    sources, _ = _calls(owner, "sqlite3Initialize", config, False, register="a11")
    if {options[pc]: src for pc, src in sources.items()} != {4: default, 18: cache}:
        raise ValueError("unverified SQLite default method sources")
    # Check the sizes, destination offsets and HEAP's own table source
    # in the linked switch, including the join at the memcpy dispatch.
    start, size = owner.by_name[CONFIG]
    block = owner._blocks(owner.elf, start + size)
    frame, = owner.frames[start]
    switch = owner.frame_type(CONFIG, owner.noreturn, owner.tables, owner.inputs)
    switch.read_words = lambda base, length: owner.words(owner.elf, base, length)
    code = xt.decode(block(start), start, size, frame, disassemble_at=block, platform=switch)

    def follow(pc, seq):
        for op, args in seq:
            if pc not in code:
                return False
            pc, instr, operands = code[pc]
            if instr.removesuffix(".n") != op or operands != args:
                return False
        return pc

    def literal(reg, address):
        sites = [pc for pc, (_, op, args) in code.items()
                 if op == "l32r" and args[0] == reg and re.search(rf"\({address:x}\b", args[1])]
        if len(sites) != 1:
            raise ValueError(f"unverified SQLite method literal {address:#x}")
        return sites[0]

    copy = literal("a8", 0x400011f4)  # ESP32-S3 ROM memcpy
    if not follow(code[copy][0], [("callx8", ["a8"])]):
        raise ValueError("unverified SQLite method copy")

    def joins(pc):
        return pc in code and code[pc][1] == "j" and int(code[pc][2][0].split()[0], 16) == copy

    for length, offset in ((32, 32), (52, 100)):
        seq = [("l32i", ["a11", "a8", "0"]), ("movi", ["a12", str(length)]),
               ("addi", ["a10", "a7", str(offset)])]
        if sum(joins(follow(pc, seq)) for pc in code) != 1:
            raise ValueError("unverified SQLite method layout")
    dest = literal("a10", state + 32)
    source = literal("a11", heap)
    branch = follow(code[dest][0], [("movi", ["a12", "32"])])
    if (not branch or code[branch][1].removesuffix(".n") != "bnez"
            or code[branch][2][0] != "a11"
            or int(code[branch][2][-1].split()[0], 16) != source
            or not joins(code[source][0])):
        raise ValueError("unverified SQLite heap table copy")

    # xMalloc and xInit may still be null on the startup tests. Preserve
    # both arms before the defaults are installed. The engine invokes
    # mandatory methods only after installation.
    owner.tables["sqlite_install", state] = _startup_checks(owner, options)
    for i, method in enumerate(MEMORY):
        owner.tables[state, 32 + 4 * i] = {
            owner.by_name[family + method][0] for family in ("memsys5", "sqlite3Mem")}
    for i, method in enumerate(CACHE[:2]):
        owner.tables[state, 108 + 4*i] = {owner.by_name["pcache1" + method][0]}


def _hooks(owner, rules):
    # sqlite3Hooks is zero-filled. Its sole setter in the pinned source
    # belongs to the omitted test-control API. Refuse a linked setter,
    # non-BSS storage, an extra address literal or a changed dispatch.
    hooks, size = owner.by_name["sqlite3Hooks"]
    if size != 8 or any(n.startswith(("sqlite3_test_control", "sqlite3BenignMallocHooks"))
                        for n in owner.by_name):
        raise ValueError("unknown SQLite benign allocation hooks")
    if not any(s[1] == 8 and s[2] & 2 and s[3] <= hooks and hooks + size <= s[3]+s[5]
               for s in elf._elf_headers(owner.elf.read_bytes())[0]):
        raise ValueError("SQLite hooks are not zero-initialized")
    literals = set()
    for i, phase in enumerate(("Begin", "End")):
        name = f"sqlite3{phase}BenignMalloc"
        code = rules._instructions(owner, name, {hooks: "hooks"}, blocks=True)
        if code != ["entry a1,32", "l32r a8,hooks", f"l32i a8,a8,{i * 4}",
                    "beqz a8", "callx8 a8", "retw"]:
            raise ValueError("unexpected SQLite benign allocation dispatch")
        literals.add(int(owner._body(name, blocks=True)[1][1].split(",")[1].split()[0], 16))
    if _pointers(owner.elf, hooks) != literals or _pointers(owner.elf, hooks + 4):
        raise ValueError("unknown SQLite hook reference")
    owner.tables[hooks, 0] = owner.tables[hooks, 4] = {0}


def is_strftime_literal(owner, pc):
    """Distinguish SQLite string pointers from apparent shutdown calls.

    For some layouts CALL12 encodings occupy the upper three bytes of
    these literals. Require an aligned gap outside all sized symbols, a
    returning predecessor, and a decoded load of the expected flash data.
    This checks instruction boundaries only, never a sqlite3_step bound.
    """
    prev, length = owner.by_name["timediffFunc"]
    start, size = owner.by_name["strftimeFunc"]
    word = pc - 1
    # The linker can share the milliseconds-per-day literal with an
    # earlier function. Anchor the switch to the beginning of the pool,
    # and identify each string by its reachable load, not by a fixed
    # displacement from the end of the pool.
    pool = prev + length + 1
    strings = {
        0x99: b"%02d", 0x93: b"%2d", 0x206: b"PM", 0x200: b"pm",
        0x215: b"AM", 0x20f: b"am", 0xd0: b"%06.3f", 0xdd: b"%04d-%02d-%02d",
        0x410: b"%04d", 0x1b7: b"%03d", 0x1d8: b"%.16g", 0x22d: b"%02d:%02d",
        0x267: b"%.3f", 0x2c3: b"%02d:%02d:%02d",
    }
    if (start - pool not in (64, 68, 72) or start % 4 or word % 4 or not pool <= word < start
            or any(a < start and a + n > prev + length
                   for a, (n, _) in owner.symbols.items())
            or any(prev + length <= a < start for a in owner.frames)):
        return False

    def decode(entry, length, switch=None):
        frame, = owner.frames[entry]
        block = owner._blocks(owner.elf, entry + length)
        return xt.decode(block(entry), entry, length, frame,
                         disassemble_at=block, platform=switch)

    before = decode(prev, length)
    if before.get(prev + length - 2, ())[:2] != (prev + length, "retw.n"):
        return False

    class FormatSwitch:
        def terminal(self, op, args, at_end):
            return False

        def decode_switch(self, code, site):
            # The pinned formatter indexes a 50-entry flash table (F..w).
            # Decode every case, rejecting out-of-body or overlapping code.
            if site != start + 0x8b or code[site][2] != ["a8"]:
                raise ValueError("unexpected SQLite date switch")
            _, op, args = code[site - 8]
            if (op != "l32r" or args[0] != "a9" or int(args[1].split()[0], 16) != pool + 24
                    or code[site - 5][1:] != ("addx4", ["a8", "a8", "a9"])
                    or code[site - 2][1:] != ("l32i.n", ["a8", "a8", "0"])):
                raise ValueError("unverified SQLite date table load")
            table = owner._word(owner.elf, pool + 24)
            if table % 4 or not 0x3c000000 <= table <= 0x3e000000 - 200:
                raise ValueError("invalid SQLite date table")
            targets = owner.words(owner.elf, table, 200)
            if any(start + 0x7d <= case <= site for case in targets):
                raise ValueError("unverified SQLite date case")
            return targets

    body = decode(start, size, FormatSwitch())
    # BGEU 49,index enters the table load. No other branch may skip
    # either the upper bound or a step of the indexed jump.
    guard = start + 0x7d
    load = guard + 6
    jump = load + 8
    if (body[guard - 2][1:] != ("movi.n", ["a9", "49"])
            or body[guard][1] != "bgeu" or body[guard][2][:2] != ["a9", "a8"]
            or int(body[guard][2][-1].split()[0], 16) != load
            or body[guard + 3][1] != "j"):
        return False
    for at, (_, op, args) in body.items():
        if op in xt.BRANCHES or op == "j":
            target = int(args[-1].split()[0], 16)
            if guard <= target <= jump and (at, target) != (guard, load):
                return False
    def literal(at, reg):
        _, opcode, operands = body.get(start + at, (None, None, None))
        if opcode == "l32r" and operands[0] == reg:
            return int(operands[1].split()[0], 16)

    # The linker can pool the ROM divider and day constant independently.
    # A 68-byte gap alone cannot identify which one is local. Check both
    # consumers and require the exact resulting end of the literal pool.
    day = literal(0x100, "a12")
    divide = literal(0x1ce, "a8")
    if day is None or divide is None:
        return False

    def external(address):
        return (address % 4 == 0 and address < prev
                and not any(a < address + 4 and a + n > address
                            for a, (n, _) in owner.symbols.items())
                and not any(address <= a < address + 4 for a in owner.frames))

    local_day = day == pool + 40
    if not local_day and not external(day):
        return False
    end = pool + 64 + 4 * local_day
    if divide == end:
        end += 4
    elif not external(divide):
        return False
    if (end != start or owner._word(owner.elf, divide) != 0x40002250
            or literal(0x25f, "a8") != divide
            or any(body.get(start + off, ())[1:] != ("callx8", ["a8"])
                   for off in (0x1d1, 0x262))):
        return False
    if (owner._word(owner.elf, day) != 86400000
            or any(literal(at, reg) != day for at, reg in (
                (0x12e, "a11"), (0x2e1, "a12"), (0x349, "a12"),
                (0x375, "a11"), (0x3d5, "a12")))):
        return False
    matches = [data for at, data in strings.items() if literal(at, "a11") == word]
    if len(matches) != 1:
        return False
    address = owner._word(owner.elf, word)
    expected = matches[0] + b"\x00"
    if not 0x3c000000 <= address <= 0x3e000000 - len(expected):
        return False
    data = owner.words(owner.elf, address & ~3, (address % 4 + len(expected) + 3) & ~3)
    return b"".join(x.to_bytes(4, "little") for x in data)[address % 4:].startswith(expected)


def _inside_instruction(owner, radio, pc):
    # A narrow store followed by a constant can spell a three-byte
    # L32R to a literal for sqlite3_config. Require a unique sized
    # function with unwind data and a consistent decode across all
    # branches. A reference at an instruction start still fails.
    matches = [(start, size, name) for start, (size, name) in owner.symbols.items()
               if start <= pc < start + size]
    if len(matches) != 1:
        return False
    start, size, name = matches[0]
    frames = owner.frames.get(start, ())
    if len(frames) != 1:
        return False
    frame, = frames
    code = radio.reference_body(owner, start, size, name, frame, pc, CONFIG)
    return any(at < pc < end for at, (end, _, _) in code.items())


def _between_functions(owner, listing, pc):
    """Distinguish a decoded CALL8 from bytes inside a linker literal pool.

    Stripping .xt.prop makes objdump decode literals between functions.
    Only exclude a complete word outside every sized symbol when it holds
    a known entry address and an actual reachable L32R/CALLX8 consumes it.
    """
    word = pc & ~3
    if pc + 3 > word + 4 or any(
            start < word + 4 and word < start + size
            for start, (size, _) in owner.symbols.items()):
        return False
    value = owner._word(owner.elf, word)
    if value not in owner.frames or value not in owner.symbols:
        return False
    refs = re.finditer(rf"^([0-9a-f]+):[^\n]*\bl32r\s+a\d+,\s*{word:x}\b", listing, re.M)
    for match in refs:
        site = int(match[1], 16)
        for start, (size, _) in owner.symbols.items():
            if not start <= site < start + size or len(owner.frames.get(start, ())) != 1:
                continue
            block = owner._blocks(owner.elf, start + size)
            frame, = owner.frames[start]
            code = xt.decode(block(start), start, size, frame, disassemble_at=block)
            if site not in code:
                continue
            following, op, args = code[site]
            if (op == "l32r" and int(args[1].split()[0], 16) == word
                    and following in code and code[following][1:] == ("callx8", [args[0]])):
                return True
    return False


def bind(owner, rules):
    config, size = owner.by_name[CONFIG]
    state, length = owner.by_name["sqlite3Config"]
    if length != 280 or owner._word(owner.elf, state + 236) != 0:
        raise ValueError("unknown SQLite initial logger")
    rules._require(rules._instructions(owner, "sqlite3_log", {state: "state"}, blocks=True),
                   "l32i a8,a8,236|mov a10,a2|mov a11,a3|beqz a8", "SQLite log test")
    rust, literals = _calls(owner, OPEN, config, True)
    init, _ = _calls(owner, "sqlite3Initialize", config, False)
    if sorted(rust.values()) != sorted(OWNER) or sorted(init.values()) != sorted(DEFAULTS):
        raise ValueError(f"unexpected SQLite config calls {rust}, {init}")
    if not literals or _pointers(owner.elf, config) != literals:
        raise ValueError("unverified SQLite configuration pointer")
    # Include references outside the roots walked for task bounds. The two
    # internal recursive calls belong to GETMALLOC and GETPCACHE2, which
    # are not requested here. Any reachable self-call fails the DAG check.
    # After padding, a linear sweep can both invent a load of the
    # setter and skip a real call (e.g. select_rtc_slow_clk). Scan
    # every byte, following L32R to the *value* of the aligned word.
    found = {pc for pc, _ in rules.radio._operands(owner, {CONFIG: len(literals)}, CONFIG)}
    outside = {pc for pc in found if not config <= pc < config + size}
    expected = set(rust) | set(init)
    for pc in outside - expected:
        if _inside_instruction(owner, rules.radio, pc):
            outside.remove(pc)
    if extra := outside - expected:
        listing = subprocess.check_output([owner.objdump, "-d", owner.elf], text=True)
        for pc in extra:
            if _between_functions(owner, listing, pc):
                outside.remove(pc)
    if outside != expected:
        sites = sorted(map(hex, outside ^ expected))
        raise ValueError(f"unknown SQLite configuration call sites {sites}")
    _allocators(owner, state, config, init)
    _hooks(owner, rules)
    _misuse(owner, rules)
    scalar_inputs(owner)
    verify_lengths(owner, rules)
    owner.tables[state, 236] = {0}
    owner.inputs[config] = {"a2": "sqlite_option"}


# A prepared statement has an array of 40-byte Mem parameters. Rust
# supplies only integer/double or TRANSIENT text/blob bindings. SQLite
# copies the latter to zMalloc. No binding has MEM_Dyn or MEM_Agg, and
# the bytecode accesses values via OP_Variable, never as accumulators.
# sqlite3VdbeMemRelease can still free zMalloc. Follow that path in full.
COPIES = {"sqlite3_bind_blob", "sqlite3_bind_text"}
BINDINGS = COPIES | {"sqlite3_bind_double", "sqlite3_bind_int64", "sqlite3_clear_bindings"}
PARAMETERS = BINDINGS | {"vdbeUnbind", "bindText"}
# These callees can report OK, NOMEM or TOOBIG. Verify the return register
# on every live RETW before using that fact at a caller. The ordinary graph
# walk rejects cycles, so the summaries compose from leaves to roots.
RESIZE = {"sqlite3VdbeMemSetText", "sqlite3VdbeMemSetStr", "sqlite3VdbeChangeEncoding",
          "sqlite3VdbeMemTranslate", "sqlite3VdbeMemMakeWriteable", "sqlite3VdbeMemGrow",
          "sqlite3VdbeMemExpandBlob", "vdbeMemAddTerminator", "sqlite3VdbeMemClearAndResize"}
COPY_RESULTS = RESIZE | {"sqlite3ErrorToParser"}
RELEASE = {"sqlite3VdbeMemSetInt64", "sqlite3VdbeMemSetNull",
           "sqlite3VdbeMemRelease", "vdbeMemClear"}


def _misuse(owner, rules):
    # Include the invalid-state path even when every statement loan is
    # fresh. Verify MISUSE survives both calls in the actual executable.
    address = owner.by_name["sqlite3MisuseError"][0]
    targets = {owner.by_name["sqlite3ReportError"][0]: "report",
               owner.by_name["sqlite3_log"][0]: "log"}
    for entry, expected in (
            ("sqlite3MisuseError", "entry a1,32|l32r a12,?|mov a11,a2|movi a10,21|"
             "or a1,a1,a1|call8 report|mov a2,a10|retw"),
            ("sqlite3ReportError", "entry a1,32|l32r a14,?|l32r a11,?|mov a13,a3|"
             "mov a12,a4|mov a10,a2|or a1,a1,a1|call8 log|retw")):
        if rules._instructions(owner, entry, targets, blocks=True) != expected.split("|"):
            raise ValueError(f"unverified SQLite misuse result in {entry}")
    owner.tables["sqlite_misuse", 0] = {address}


def _binding_value(name, op, args, facts):
    src = facts.get(args[1]) if len(args) > 1 else None
    if op in ("l32i", "l32i.n") and src == "statement" and int(args[2], 0) == 100:
        return "parameter_base"
    if op in ("addi", "addi.n") and src == "bind_index" and int(args[2], 0) == -1:
        return "parameter_index"
    if (op == "extui" and args[2:] == ["0", "16"]
            and (src == "parameter_index" or name == "sqlite3_clear_bindings")):
        return "parameter_index"
    if (op == "addx4" and args[1] == args[2]
            and src in ("parameter_index", "bind_index")):
        return "index5" if src == "parameter_index" else "bind5"
    if op == "slli" and src in ("index5", "bind5") and int(args[2], 0) == 3:
        return "index40" if src == "index5" else "bind40"
    if op in ("addi", "addi.n") and src == "bind40" and int(args[2], 0) == -40:
        return "index40"
    if op == "addx8" and src == "index5" and facts.get(args[2]) == "parameter_base":
        return "owned_cell"
    if op in ("add", "add.n") and {src, facts.get(args[2])} == {"index40", "parameter_base"}:
        return "owned_cell"


# Only direct Rust calls on the exclusive connection or statement loan
# qualify. Calls inside prepare, reset, step and result conversions stay open.
ERROR_TEXT = {"sqlite3_value_text", "sqlite3ValueText", "valueToText"}
LENGTH = "sqlite3_column_bytes"
SCALARS = {LENGTH, "sqlite3_errmsg", "sqlite3_column_type",
           "sqlite3_column_int64", "sqlite3_column_double"}
OOM = "sqlite3OomFault$isra$0"


def _same_column(code, sites, end, conversions):
    # Walk back to the preceding conversion. No incoming edge may skip
    # argument preparation, the conversion itself or its non-null guard.
    targets = {int(args[-1].split()[0], 16) for _, op, args in code.values()
               if op in xt.BRANCHES or op == "j"}
    if any(op in ("loop", "loopnez", "jx") for _, op, _ in code.values()):
        return False
    previous = {after: pc for pc, (after, _, _) in code.items()}
    at = end
    while at not in targets and at in previous:
        at = previous[at]
        if at in sites:
            break
    if len(sites.get(at, ())) != 1 or not sites[at] <= conversions:
        return False
    # Each current caller needs at most three instructions (statement,
    # index and call target). Missing facts fail the equality test.
    first = at
    for _ in range(3):
        if first in targets or first not in previous:
            break
        pc = previous[first]
        if code[pc][1].removesuffix(".n") not in ("mov", "movi", "l32r", "l32i"):
            break
        first = pc
    values = {f"a{i}": i for i in range(16)}
    pc, guarded = first, False
    while pc != end:
        following, op, args = code[pc]
        op = op.removesuffix(".n")
        dest = args[0]
        if pc == at:
            statement, index = values["a10"], values["a11"]
            # The register window preserves a0..a7. Give all volatile
            # registers distinct new identities, including the result.
            values.update({f"a{i}": i + 16 for i in range(8, 16)})
            result = values["a10"]
        elif op == "mov":
            values[dest] = values[args[1]]
        elif op == "movi":
            values[dest] = ("constant", int(args[1], 0))
        elif op == "l32r":
            values[dest] = ("literal", pc)
        elif op == "l32i" and dest == "a10" and args[1] in ("a2", "a5") and args[2] == "0":
            # The cursor holds an immutable statement pointer at offset
            # zero. SQLite receives the pointer, never the Rust slot.
            values[dest] = ("statement", values[args[1]])
        elif op == "s32i" and args == ["a10", "a1", "0"] and pc > at:
            pass  # Spill the result to the Rust frame.
        elif op == "beqz" and pc > at and values[dest] == result:
            guarded = True
        else:
            return False
        pc = following
    return guarded and statement == values["a10"] and index == values["a11"]


def verify_lengths(owner, rules):
    """Bound a byte count only on the same live, already converted cell."""
    length = owner.by_name[LENGTH][0]
    conversions = {owner.by_name["sqlite3_column_" + kind][0] for kind in ("text", "blob")}
    checked = False
    for start, node in owner.rust.items():
        if hex(length) not in node["platform_callees"]:
            continue
        size, name = owner.symbols[start]
        frame, = owner.frames[start]
        body = owner.read(owner.elf, start, start + size)
        sites = {}
        xt.calls(body, start, size, frame, name, call_sites=sites)
        code = xt.decode(body, start, size, frame)
        if not any(length in targets for targets in sites.values()):
            raise ValueError(f"missing SQLite byte count in {name}")
        for pc, targets in sites.items():
            if length in targets:
                if targets != {length} or not _same_column(code, sites, pc, conversions):
                    raise ValueError(f"unverified SQLite column loan at {pc:#x}")
                checked = True
    if not checked:
        raise ValueError("missing SQLite column loans")

    # The pinned SQLite conversion returns non-null only for MEM_Str
    # in UTF-8 (including formatted numbers) or MEM_Blob. A failed
    # numeric resize sets enc=0 and z=NULL. columnMallocFailure updates
    # the statement status without replacing the row. Check the linked
    # wrappers preserve the requested cell and use SQLITE_UTF8 (=1).
    targets = {owner.by_name[n][0]: n for n in ("columnMem", "columnMallocFailure",
               "sqlite3_value_bytes", "sqlite3_value_text", "sqlite3_value_blob",
               "sqlite3ValueBytes")}
    for kind in ("bytes", "text", "blob"):
        name = "sqlite3_column_" + kind
        expected = ("entry a1,32|mov a11,a3|or a10,a2,a2|or a1,a1,a1|call8 columnMem|"
                    f"mov a7,a2|or a1,a1,a1|call8 sqlite3_value_{kind}|mov a2,a10|"
                    "mov a10,a7|or a1,a1,a1|call8 columnMallocFailure|retw")
        if rules._instructions(owner, name, targets, blocks=True) != expected.split("|"):
            raise ValueError(f"unverified SQLite column transfer in {name}")
    expected = ("entry a1,32|mov a10,a2|movi a11,1|or a1,a1,a1|"
                "call8 sqlite3ValueBytes|mov a2,a10|retw")
    if rules._instructions(owner, "sqlite3_value_bytes", targets, blocks=True) != expected.split("|"):
        raise ValueError("unverified SQLite byte count encoding")

    # Only the MEM_Blob arm can remain after the UTF-8 fast return.
    # Match the actual branch destinations as offsets, including the
    # jump to RETW. The walker still charges both MEM_Zero cases.
    start, size = owner.by_name["sqlite3ValueBytes"]
    block = owner._blocks(owner.elf, start + size)
    frame, = owner.frames[start]
    code = xt.decode(block(start), start, size, frame, disassemble_at=block)
    prefix = []
    for pc in sorted(code):
        _, op, args = code[pc]
        if op in xt.BRANCHES or op == "j":
            args = args[:-1] + [hex(int(args[-1].split()[0], 16) - start)]
        prefix.append(op.removesuffix(".n") + " " + ",".join(args))
        if pc >= start + 0x1f:
            break
    expected = ("entry a1,32|l16ui a8,a2,16|mov a10,a2|or a11,a3,a3|bbci a8,1,0x1f|"
                "l8ui a9,a2,18|bne a9,a3,0x19|l32i a2,a10,12|j 0x3c|beqi a3,1,0x1f|"
                "bnei a9,1,0x14|bbci a8,4,0x2e")
    if (prefix != expected.split("|") or pc != start + 0x1f
            or code.get(start + 0x19, (None, None))[1] != "beqi"
            or code.get(start + 0x3c, (None, None))[1] not in ("retw", "retw.n")):
        raise ValueError("unverified SQLite byte count dispatch")
    owner.tables["sqlite_blob_path", 0] = {pc}


def verify_scalars(rust, reachable):
    """Confine specialized frames to row reads and parameter updates."""
    data = rust["platform"]
    graph = data["functions"]
    names = {pc: n["name"] for pc, n in graph.items()}
    incoming = {}
    for pc, node in graph.items():
        for child in node["callees"]:
            incoming.setdefault(child, set()).add(pc)

    scoped = {OOM, "sqlite3Error", "sqlite3ErrorFinish", "sqlite3SystemError",
              "columnMem", "columnMallocFailure", "apiHandleError", "vdbeUnbind"} | RELEASE
    scoped |= COPY_RESULTS | ERROR_TEXT | {"bindText", "sqlite3_value_bytes", "sqlite3ValueBytes"}
    # The same unconditional MISUSE return and logger dispatch also serve
    # sqlite3_config and sqlite3_extended_errcode. Neither borrows a Mem.
    shared = {"sqlite3MisuseError", "sqlite3ReportError"}
    entries = SCALARS | BINDINGS
    if missing := (entries | scoped | shared) - set(names.values()):
        raise ValueError(f"missing SQLite statement paths {sorted(missing)}")
    # A statement parameter also owns its bytes, but it can be numeric.
    # Only the private diagnostic cell qualifies for the type constraint.
    text_parent = {"sqlite3_value_bytes": LENGTH, "sqlite3ValueBytes": "sqlite3_value_bytes",
                   "sqlite3_value_text": "sqlite3_errmsg",
                   "sqlite3ValueText": "sqlite3_value_text", "valueToText": "sqlite3ValueText"}
    for pc, name in names.items():
        if (name in text_parent and {names.get(caller) for caller in incoming.get(pc, ())}
                != {text_parent[name]}):
            raise ValueError(f"unverified SQLite scalar caller for {name}")
        if name in entries and any(caller not in rust["functions"] or
                rust["functions"][caller]["platform_callees"].get(pc) != name
                for caller in incoming.get(pc, ())):
            raise ValueError(f"nested SQLite statement access at {name}")
    roots = [r["address"] for r in data["roots"].values()]
    other = reachable(roots, entries)
    if unexpected := scoped & {names[pc] for pc in other}:
        raise ValueError(f"unverified SQLite error context {sorted(unexpected)}")
    for pc, name in names.items():
        if name in ("sqlite3VdbeMemSetNull", "sqlite3VdbeMemSetInt64", "sqlite3SystemError", OOM) and graph[pc]["callees"]:
            raise ValueError(f"unexpected callback under statement loan in {name}")


# The pinned engine owns db->pErr exclusively. sqlite3ErrorWithMsg uses
# SQLITE_DYNAMIC (buffer becomes zMalloc), sqlite3VdbeTransferError uses
# SQLITE_TRANSIENT (copied). Neither creates MEM_Dyn or MEM_Agg. A plain
# value, NULL or this buffer therefore never invokes a destructor here.
# Only db->pErr and aVar slots qualify. Never infer this for a result column.
# All incoming arguments are checked at each linked CALL8/CALLX8.
def scalar_inputs(owner):
    for name in ("sqlite3Error", "sqlite3ErrorFinish", "sqlite3SystemError"):
        owner.inputs[owner.by_name[name][0]] = {"a3": "scalar_error"}
    for name in RELEASE | RESIZE | ERROR_TEXT:
        owner.inputs[owner.by_name[name][0]] = {"a2": "owned_cell"}
    owner.inputs[owner.by_name["vdbeUnbind"][0]] = {
        "a2": "statement", "a3": "parameter_index"}

    owner.inputs[owner.by_name["sqlite3ErrorToParser"][0]] = {"a3": "scalar_error"}
    owner.tables["copy_results", 0] = {owner.by_name[n][0] for n in COPY_RESULTS}
    bind = owner.by_name["bindText"][0]
    # The public API wrappers receive SQLITE_TRANSIENT in a6 and pass it
    # to bindText via a stack argument. Check both the store and the actual
    # value at the call. ENTRY moves the incoming slot to a1+48.
    if owner.frames.get(bind) != {48}:
        raise ValueError("unexpected SQLite bindText argument frame")
    owner.inputs[bind] = {"a2": "statement", "a3": "bind_index", "stack_arg0": True}
    owner.tables["bind_text", 0] = {bind}
    owner.tables["error_text", 0] = {owner.by_name["valueToText"][0]}
    for name, reg in (("sqlite3VdbeMemSetText", "a6"), ("sqlite3VdbeMemSetStr", "a7")):
        owner.inputs[owner.by_name[name][0]][reg] = "transient"


def copy_arguments(frame, targets, facts, pc):
    if targets & frame.tables.get(("error_text", 0), set()):
        if frame.name != "sqlite3ValueText" or not facts.get("error_present"):
            raise ValueError(f"unverified SQLite message type at {pc:#x}")
    if targets & frame.tables.get(("bind_text", 0), set()):
        if frame.name not in COPIES or facts.get(0) != "transient":
            raise ValueError(f"unverified SQLite destructor spill at {pc:#x}")


def scalar_initial(name):
    if name in COPIES:
        # check_rust_stack proves a14=-1 at every Rust call. verify_scalars
        # rejects any other incoming edge to these API entries.
        return {"a2": "statement", "a3": "bind_index", "a6": "transient"}
    if name == "bindText":
        return {48: "transient"}
    if name in BINDINGS:
        return {"a2": "statement", "a3": "bind_index"}
    if name in ("sqlite3ErrorFinish", "sqlite3_errmsg"):
        return {"a2": "error_db"}
    if name == OOM:
        # The task holds the connection during each row access. It cannot
        # run a parser during this loan. sqlite3ParseObjectReset restored
        # pParse before prepare/step returned. A failed allocation can
        # still set mallocFailed, but cannot format a Parse error.
        return {"a2": "row_db"}


def scalar_compute(name, op, args, facts):
    if name in PARAMETERS and (value := _binding_value(name, op, args, facts)) is not None:
        return value
    if (name == OOM and op in ("l32i", "l32i.n")
            and facts.get(args[1]) == "row_db" and int(args[2], 0) == 0x114):
        return frozenset([0])
    # SQLITE_RANGE, SQLITE_NOMEM and the checked SQLITE_MISUSE result
    # cannot yield SQLITE_IOERR after SQLite's 0xfb mask. xGetLastError
    # cannot be called. Follow both outcomes of all earlier checks.
    if (name in PARAMETERS | {"columnMem", "apiHandleError"} and op in ("movi", "movi.n")
            and int(args[1], 0) in (7, 25)):
        return "scalar_error"
    if name == "sqlite3SystemError":
        if op in ("movi", "movi.n") and int(args[1], 0) == 251:
            return "error_mask"
        if op == "and" and facts.get(args[1]) == "scalar_error" and facts.get(args[2]) == "error_mask":
            return "masked_error"
    if (name in ("sqlite3ErrorFinish", "sqlite3_errmsg") and op in ("l32i", "l32i.n")
            and facts.get(args[1]) == "error_db" and int(args[2], 0) == 0x124):
        return "owned_cell"
    if name in RESIZE and op in ("movi", "movi.n") and int(args[1], 0) in (0, 7, 18):
        return "scalar_error"
    if name in ("bindText", "sqlite3VdbeMemSetStr", "sqlite3VdbeMemSetText"):
        if (op in ("addi", "addi.n") and facts.get(args[1]) == "transient"
                and int(args[2], 0) == -1):
            return "destructor_minus_one"
        if op in ("movi", "movi.n") and int(args[1], 0) == -3:
            return "minus_three"
    if name in ERROR_TEXT:
        if op == "l16ui" and facts.get(args[1]) == "owned_cell" and int(args[2], 0) == 16:
            return "message_flags"
        if op in ("movi", "movi.n") and int(args[1], 0) == 18:
            return "text_or_blob"
    if name in RELEASE | RESIZE:
        if op == "l16ui" and facts.get(args[1]) == "owned_cell" and int(args[2], 0) == 16:
            return "owned_flags"
        if op.startswith("movi") and int(args[1], 0) == -7:
            return "negative_seven"
        if op == "slli" and facts.get(args[1]) == "negative_seven" and int(args[2], 0) == 12:
            return "dynamic_mask"


def error_present(name, op, args, facts):
    # sqlite3ValueText skips conversion on MEM_Null. Only its fallthrough
    # can use the stronger fact. A join with any unchecked path loses it.
    return (name == "sqlite3ValueText" and op == "bbsi" and int(args[1], 0) == 0
            and facts.get(args[0]) == "message_flags")


def scalar_branch(name, op, args, facts):
    # sqlite3ErrorWithMsg and sqlite3VdbeTransferError only install text
    # in the private error cell. The guarded call excluded a null cell.
    # Trace allocation, translation, termination and their failure paths.
    if (name == "valueToText" and op == "bnone" and facts.get(args[0]) == "message_flags"
            and facts.get(args[1]) == "text_or_blob"):
        return False
    # For SQLITE_TRANSIENT, (unsigned)-3 < (unsigned)(xDel - 1).
    # Both the bad-index path and the oversize path skip the destructor.
    if name in ("bindText", "sqlite3VdbeMemSetStr", "sqlite3VdbeMemSetText"):
        if (op == "bltu" and facts.get(args[0]) == "minus_three"
                and facts.get(args[1]) == "destructor_minus_one"):
            return True
        if (op in ("beqi", "bnei") and facts.get(args[0]) == "transient"
                and int(args[1], 0) == -1):
            return op == "beqi"
    # Resize also tests MEM_Dyn independently before replacing zMalloc.
    if (name == "sqlite3VdbeMemGrow" and op in ("bbci", "bbsi")
            and facts.get(args[0]) == "owned_flags" and int(args[1], 0) == 12):
        return op == "bbci"
    if (name == "sqlite3SystemError" and op == "bnei" and facts.get(args[0]) == "masked_error"
            and int(args[1], 0) == 10):
        return True
    if (name in RELEASE and op in ("bnone", "bany")
            and facts.get(args[0]) == "dynamic_mask" and facts.get(args[1]) == "owned_flags"):
        return op == "bnone"
