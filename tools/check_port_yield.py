"""Pin the hand-written Xtensa voluntary context switch reached by M5GFX."""
import hashlib
import re
import subprocess


def _unique(listing, name):
    hits = re.findall(rf"^([0-9a-f]+) (?:[0-9a-f]+ )?\w {name}$", listing, re.M)
    if len(hits) != 1:
        raise ValueError(f"unknown port symbol {name}")
    return int(hits[0], 16)


def _signature(platform, start, length, refs):
    # The window spill routine is position independent. Normalize only
    # instruction relocations in the other routines. Verify *where* each
    # call and L32R points before replacing the displacement.
    end = start + length
    out = subprocess.check_output([platform.objdump, "-s",
        "--start-address=%#x" % start, "--stop-address=%#x" % end, platform.elf], text=True)
    data = bytearray()
    for line in out.splitlines():
        if m := re.match(r"^\s*([0-9a-f]{8}) (.*)", line):
            if int(m[1], 16) != start + len(data):
                raise ValueError("discontinuous port body")
            data.extend(bytes.fromhex(m[2][:35].strip()))
    if len(data) != length:
        raise ValueError("truncated port body")
    if refs:
        normalized = []
        cursor = start
        for line in platform.read(platform.elf, start, end).splitlines():
            match = re.match(r"^\s*([0-9a-f]+):\s+([0-9a-f]{4,6})\s+(\S+)\s*(.*)$", line)
            if not match:
                continue
            pc = int(match[1], 16)
            if pc != cursor:
                raise ValueError("unaccounted instruction in port body")
            cursor += len(match[2]) // 2
            if match[3] in ("call0", "call4", "l32r"):
                if match[3] == "l32r":
                    target = re.search(r"\(([0-9a-f]+)(?: |\))", match[4])
                    address = int(target[1], 16) if target else None
                else:
                    address = int(match[4].split(" ")[0], 16)
                if address not in refs or cursor - pc != 3:
                    raise ValueError(f"unverified {match[3]} at {pc:#x}")
                normalized.append((pc - start, match[3], refs[address]))
                # CALL uses a signed 18-bit displacement, L32R 16 bits.
                data[pc - start] &= 0xff if match[3] == "l32r" else 0x3f
                data[pc - start + 1:pc - start + 3] = b"\0\0"
        if cursor != end:
            raise ValueError("missing port tail")
        data.extend(str(normalized).encode("ascii"))
    return hashlib.sha256(data).hexdigest()


def validate(platform, listing):
    # In vPortYield the only new allocation is ENTRY 32. CALL0 helpers
    # flush the register windows to ABI save areas and use the reserved
    # coprocessor save area. The dispatch prefix uses CALL4 on this same
    # stack, then installs the selected task's saved SP from its TCB.
    names = ("xthal_window_spill_nw", "_xt_coproc_savecs", "_frxt_task_coproc_state",
             "_frxt_dispatch", "vTaskSwitchContext", "pxCurrentTCBs",
             "port_uxCoreStartupDone", "port_xSchedulerRunning", "port_interruptNesting", "offset_pxEndOfStack",
             "offset_cpsa", "_xt_coproc_sa_offset", "vPortYield")
    symbols = {name: _unique(listing, name) for name in names}
    refs = {address: name for name, address in symbols.items()}
    refs[0xfffbfff0] = "PS_MASK"
    # SHA-256 over the full pinned 5.5.5 bodies, through the first TCB
    # switch for _frxt_dispatch. No instruction in the spill routine has
    # a relocation. Reject changes even inside the alternate spill arm.
    bodies = {
        "vPortYield": (100, "a1d6521cc3050f1955ff59285d5d0e127fac5233d3223aec91193cb3846573e0"),
        "xthal_window_spill_nw": (273, "cd0fd9e403bc238bd495de1def1033b78203d34fce47ba3519fa7fb5da3f2374"),
        "_xt_coproc_savecs": (38, "f6596b9a3eb4faeea7067c2bf713b174bac8daea5442344fa3518174b1de6036"),
        "_frxt_task_coproc_state": (64, "36fc62a7f256967833d24b72d4e1e9298c3e579cd6dd6dbf933bdef9aafb1355"),
        "_frxt_dispatch": (21, "ee6678e072951838b60540f0fbdf7d1962480f7d49bd39dbd7ad8f5fb2351678"),
    }
    for name, (length, expected) in bodies.items():
        literals = {} if name == "xthal_window_spill_nw" else refs
        if _signature(platform, symbols[name], length, literals) != expected:
            raise ValueError(f"unverified Xtensa context switch in {name}")
    return symbols["vPortYield"], symbols["vTaskSwitchContext"]
