"""Verify the SQLite global configuration calls on the ESP32-S3.

The pinned amalgamation keeps the logger in private sqlite3Config.xLog.
Its only setter is sqlite3_config(SQLITE_CONFIG_LOG, ...). Verify the
initial value, linked entry points and actual dispatch operands before
excluding the optional logger. No claim is made about sqlite3_step.
"""
import re
import subprocess

if __package__:
    from . import check_rust_stack as xt, check_firmware_stacks as elf
else:
    import check_rust_stack as xt
    import check_firmware_stacks as elf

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
            if op in ("movi", "movi.n"):
                return int(args[1], 0)
            break
        if op not in xt.WRITES | xt.STORES | {"nop", "nop.n", "memw"}:
            break
    raise ValueError(f"unverified SQLite configuration argument at {call:#x}")


def _calls(owner, name, config, indirect):
    start, size = owner.by_name[name]
    block = owner._blocks(owner.elf, start + size)
    frame, = owner.frames[start]
    code = xt.decode(block(start), start, size, frame, disassemble_at=block)
    sites = {}
    literals = set()
    for pc, (following, op, args) in code.items():
        if op == "call8" and int(args[0].split()[0], 16) == config:
            sites[pc] = _argument(code, pc, "a10")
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
                    sites[pc] = _argument(code, at, "a10")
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


def bind(owner, rules):
    config, size = owner.by_name[CONFIG]
    state, length = owner.by_name["sqlite3Config"]
    if length != 280 or owner._word(owner.elf, state + 236) != 0:
        raise ValueError("unknown SQLite initial logger")
    rules._require(rules._instructions(owner, "sqlite3_log", {state: "state"}, blocks=True),
                   "l32i a8,a8,236|mov a10,a2|mov a11,a3|beqz a8", "SQLite log test")
    rust, literals = _calls(owner, "coffee_db_open", config, True)
    init, _ = _calls(owner, "sqlite3Initialize", config, False)
    if sorted(rust.values()) != sorted(OWNER) or sorted(init.values()) != sorted(DEFAULTS):
        raise ValueError(f"unexpected SQLite config calls {rust}, {init}")
    if not literals or _pointers(owner.elf, config) != literals:
        raise ValueError("unverified SQLite configuration pointer")
    # Include references outside the roots walked for task bounds. The two
    # internal recursive calls belong to GETMALLOC and GETPCACHE2, which
    # are not requested here. Any reachable self-call fails the DAG check.
    listing = subprocess.check_output([owner.objdump, "-d", owner.elf], text=True)
    found = {int(m[1], 16) for m in re.finditer(
        rf"^([0-9a-f]+):[^\n]*\b{config:x} <sqlite3_config>", listing, re.M)}
    outside = {pc for pc in found if not config <= pc < config + size}
    if outside != set(rust) | set(init):
        raise ValueError(f"unknown SQLite configuration call sites {outside ^ (set(rust) | set(init))}")
    owner.tables[state, 236] = {0}
    owner.inputs[config] = {"a2": "sqlite_option"}
