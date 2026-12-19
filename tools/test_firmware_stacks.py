"""Exercise analysis-copy integrity with the real Xtensa ELF and objcopy."""

import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

from tools.check_firmware_stacks import check, verify_analysis_copy, verify_receipt


@unittest.skipUnless(os.getenv("COFFEE_BUILD_WORKSPACE"), "requires a firmware build")
class FirmwareReceiptTests(unittest.TestCase):
    def test_linked_restart_exit_and_callback_targets(self):
        # Replacing PCACHE_HDRSZ with CONFIG_LOG changes the available
        # callback targets without changing a single ENTRY frame.
        from tools import check_firmware_stacks as gate, check_sqlite_stack as sqlite
        from tools import check_platform_stack as platform, check_telemetry_stack as task
        work = Path(os.environ["COFFEE_BUILD_WORKSPACE"])
        report = json.loads((work / "stack-checks/result.json").read_text())
        image = Path(os.environ["COFFEE_DIAG_BUILD_PATH"]) / "micropython.elf"
        self.assertEqual(hashlib.sha256(image.read_bytes()).hexdigest(), report["elf_sha256"],
                         f"{image} and {work}/stack-checks/result.json are from different builds")
        tool = "xtensa-esp32s3-elf-"
        with tempfile.TemporaryDirectory() as output:
            copy = Path(output) / image.name
            subprocess.run([tool + "objcopy", "-R", ".xt.prop", image, copy],
                           capture_output=True, check=True)
            symbols = task._parse_symbols(task._run([tool + "nm", "-C", "-S", str(copy)]))
            frames = task._parse_frames(task._run([
                tool + "readelf", "--debug-dump=frames", str(copy)]))
            owner = platform.Platform(Path(shutil.which(tool + "objdump")), copy,
                                      symbols, frames, report["rust"])
            raw = bytearray(copy.read_bytes())

            def offset(address):
                for section in gate._elf_headers(raw)[0]:
                    if (section[2] & 2 and section[1] != 8
                            and section[3] <= address < section[3] + section[5]):
                        return section[4] + address - section[3]
                self.fail(f"missing allocated byte at {address:#x}")

            # Redirect just the second ROM recycler slot. The first
            # diagnostic and all linked function frames are unchanged.
            slot = offset(owner.by_name["wdev_funcs_init"][0] + 0x221)
            raw[slot] ^= 1
            with self.assertRaisesRegex(ValueError, "packet release literal in wdev_funcs_init"):
                gate.verify_linked_frames(bytes(raw), report["rust"], False)
            raw[slot] ^= 1
            gate.verify_linked_frames(bytes(raw), report["rust"], False)

            # Redirect the recycler free slot to another valid wrapper.
            # The maximum is still set by logging, so peaks alone miss it.
            table = owner.by_name["g_wifi_osi_funcs"][0]
            slot = offset(table + 176)
            original = raw[slot:slot + 4]
            lock = offset(table + 84)
            raw[slot:slot + 4] = raw[lock:lock + 4]
            with self.assertRaisesRegex(ValueError, "unverified recycler dispatch at 176"):
                gate.verify_linked_frames(raw, report["rust"], False)
            raw[slot:slot + 4] = original

            # Changing the receive callback register keeps every frame and
            # named callee intact. Check the original dispatch instruction.
            trace = report["rust"]["platform"]["socket_walk"]
            receive = owner.by_name["netconn_recv_data"][0]
            register = offset(int(trace["dispatch"][hex(receive)], 16)) + 1
            raw[register] ^= 1
            with self.assertRaisesRegex(ValueError, "unverified socket CALLX8"):
                gate.verify_linked_frames(raw, report["rust"], False)
            raw[register] ^= 1

            # Mutate only the callback store, leaving the dispatch, call
            # graph and all stack frames intact. The slot must be offset 48.
            store = offset(owner.by_name["netconn_alloc"][0] + 0x4b)
            raw[store + 1] ^= 0x10
            copy.write_bytes(raw)
            with self.assertRaisesRegex(ValueError, "netconn"):
                platform.ble.radio.verify_netconn_callbacks(owner)
            raw[store + 1] ^= 0x10
            copy.write_bytes(raw)
            platform.ble.radio.verify_netconn_callbacks(owner)

            # The driver table is part of the production SD walk. A
            # different frequency must not be hidden by a hardcoded value.
            host = platform.io.verify_sd_host(owner, platform.ble)
            speed = offset(host + 8)
            raw[speed] ^= 1
            copy.write_bytes(raw)
            with self.assertRaisesRegex(ValueError, "unverified SD host initializer"):
                platform.io.verify_sd_host(owner, platform.ble)
            raw[speed] ^= 1
            copy.write_bytes(raw)

            # A returning reset loop invalidates the terminal CALLX8 in
            # the update worker even if every stack frame stays the same.
            start, size = owner.by_name["esp_restart_noos"]
            loop = offset(start + size - 3)
            saved = raw[loop:loop + 2]
            raw[loop:loop + 2] = bytes.fromhex("1df0")  # retw.n
            copy.write_bytes(raw)
            with self.assertRaisesRegex(ValueError, "unverified restart exit"):
                owner.verify_restart_exit()
            raw[loop:loop + 2] = saved
            copy.write_bytes(raw)
            owner.verify_restart_exit()

            # A different operand could switch to _bss_end even though the
            # caller is internal and the terminal control flow is unchanged.
            guard = platform.internal_reset_branch(owner)
            move = offset(guard - 5)
            raw[move] ^= 0x10  # mov.n a10,a1 -> mov.n a11,a1
            copy.write_bytes(raw)
            with self.assertRaisesRegex(ValueError, "reset stack switch"):
                platform.internal_reset_branch(owner)
            raw[move] ^= 0x10
            copy.write_bytes(raw)

            # The display failure path assumes the sprite control
            # blocks start empty. Replace the first zero with the actual
            # sprite pointer, preserving all call sites and stack sizes.
            start, size = owner.by_name[platform.panel.CONSTRUCTOR]
            first = offset(start)
            store = raw.index(bytes.fromhex("695a696a697a"), first, first + size)
            raw[store] = 0x79  # s32i.n a7,a10,20 instead of the saved zero
            copy.write_bytes(raw)
            with self.assertRaisesRegex(ValueError, "unverified empty sprite resources"):
                platform.panel.bind_board(owner, platform.ble, platform.touch)
            raw[store] = 0x69
            # A different source invalidates the initialization flag.
            flag = raw.index(bytes.fromhex("2247fc"), store, first + size)
            raw[flag] = 0x62  # store zero instead of one
            copy.write_bytes(raw)
            with self.assertRaisesRegex(ValueError, "unverified empty sprite resources"):
                platform.panel.bind_board(owner, platform.ble, platform.touch)
            raw[flag] = 0x22
            copy.write_bytes(raw)
            platform.panel.bind_board(owner, platform.ble, platform.touch)

            # Keep the same palette method, call targets and frame sizes,
            # but send the geometry pointer in place of the borrowed canvas.
            start, size = owner.by_name["coffee_display_capture_service"]
            first = offset(start)
            move = raw.index(bytes.fromhex("ad02"), first, first + size)
            raw[move + 1] = 11  # mov.n a10,a11 instead of a2
            copy.write_bytes(raw)
            with self.assertRaisesRegex(ValueError, "unverified a10"):
                platform.panel.verify_capture(owner, platform.xt)
            raw[move + 1] = 2
            copy.write_bytes(raw)

            # A TLS setter load can appear in the 14th lwIP constant.
            # Keep its bytes intact and change another word in the pool.
            radio = platform.ble.radio
            words = [int(args.split(",")[1].split()[0], 16)
                     for op, args in owner._body("md5_process", blocks=True) if op == "l32r"]
            candidate = words[13] + 1
            self.assertTrue(radio._digest_literals(owner, candidate))
            raw[offset(words[-1])] ^= 1
            copy.write_bytes(raw)
            self.assertFalse(radio._digest_literals(owner, candidate))
            raw[offset(words[-1])] ^= 1
            copy.write_bytes(raw)

            # Build 20261219111155 had a phantom TLS registration load
            # spanning the two SDIO masks. Keep both data words intact,
            # redirect either load, and require the exception to disappear.
            start, _ = owner.by_name["sdmmc_host_io_int_wait"]
            first, second = start + 0x1a, start + 0x39

            def literal_address(load):
                index = offset(load) + 1
                delta = int.from_bytes(raw[index:index + 2], "little") - 65536
                return ((load + 3) & ~3) + delta * 4

            base, clear = literal_address(first), literal_address(second)
            # Linker pooling can separate the two constants. Require
            # rejection in that case, then recreate the adjacent pair on
            # the analysis copy to exercise the original failure as well.
            self.assertEqual(radio._sdio_masks(owner, base + 2), clear == base + 4)
            slot, arg = offset(clear - 4), offset(first) + 1
            old_word, old_arg = raw[slot:slot + 4], raw[arg:arg + 2]
            if clear != base + 4:
                raw[slot:slot + 4] = raw[offset(base):offset(base) + 4]
                delta = (clear - 4 - ((first + 3) & ~3)) // 4
                self.assertTrue(-65536 <= delta < 0)
                raw[arg:arg + 2] = (65536 + delta).to_bytes(2, "little")
                copy.write_bytes(raw)
            candidate = clear - 2
            self.assertTrue(radio._sdio_masks(owner, candidate))
            for site in (first, second):
                index = offset(site) + 1
                raw[index] ^= 1
                copy.write_bytes(raw)
                self.assertFalse(radio._sdio_masks(owner, candidate))
                raw[index] ^= 1
                copy.write_bytes(raw)
            raw[slot:slot + 4], raw[arg:arg + 2] = old_word, old_arg
            copy.write_bytes(raw)

            # Build 20261219181907 had a possible shutdown registration
            # in the last byte of a load. Changing the trap immediate
            # must invalidate the decode even with that load unchanged.
            name = "sqlite3Insert"
            start, size = owner.by_name[name]
            frame, = owner.frames[start]
            candidate = start + 0x2a3
            code = radio.reference_body(owner, start, size, name, frame, candidate, "shutdown")
            self.assertEqual(code[candidate - 2][:2], (candidate + 1, "l16ui"))
            trap = offset(start + size - 5)
            raw[trap] ^= 0x10
            copy.write_bytes(raw)
            with self.assertRaisesRegex(ValueError, "unverified shutdown instruction break"):
                radio.reference_body(owner, start, size, name, frame, candidate, "shutdown")
            raw[trap] ^= 0x10
            copy.write_bytes(raw)

            # Build 20261219115051 contained an apparent log reference
            # inside BEQZ in newlib. Keep those bytes unchanged while
            # enlarging the switch range or sending a case past its guard.
            name = "_vfprintf_r"
            start, size = owner.by_name[name]
            frame, = owner.frames[start]
            candidate = start + 0x10dc

            def formatter():
                return radio.reference_body(owner, start, size, name, frame, candidate, "IDF log")

            # A third activation of the 800-byte formatter would exceed
            # the shutdown reserve. Keep all entry sizes and call edges
            # intact, but let the temporary stream stay unbuffered.
            radio.verify_formatter_recursion(owner)
            mask = offset(owner.by_name["__sbprintf"][0] + 0x11) + 1
            raw[mask] ^= 0x20  # movi.n a9,-1 instead of -3
            copy.write_bytes(raw)
            with self.assertRaisesRegex(ValueError, "formatter recursion"):
                radio.verify_formatter_recursion(owner)
            raw[mask] ^= 0x20
            copy.write_bytes(raw)
            body = formatter()
            self.assertTrue(any(pc < candidate < end for pc, (end, _, _) in body.items()))
            limit = offset(start + 0x1f8) + 1
            raw[limit] ^= 0x10  # movi.n a10,91 instead of 90
            copy.write_bytes(raw)
            with self.assertRaisesRegex(ValueError, "formatter index bound"):
                formatter()
            raw[limit] ^= 0x10
            load = start + 0x20c
            table = owner._word(copy, int(body[load][2][1].split()[0], 16))
            last = offset(table + 90 * 4)
            saved = raw[last:last + 4]
            raw[last:last + 4] = load.to_bytes(4, "little")
            copy.write_bytes(raw)
            with self.assertRaisesRegex(ValueError, "bypasses index guard"):
                formatter()
            raw[last:last + 4] = saved
            copy.write_bytes(raw)

            # Two SDK loads straddle apparent log sink addresses. A
            # different receiver cannot use the same classification.
            for name in ("pm_coex_schm_process", "pm_dream"):
                start, size = owner.by_name[name]
                first = offset(start)
                site = raw.index(bytes.fromhex("322300a22342"), first, first + size)
                candidate = start + site - first + 2
                self.assertTrue(radio._pm_instructions(owner, candidate))
                raw[site + 4] ^= 1
                copy.write_bytes(raw)
                self.assertFalse(radio._pm_instructions(owner, candidate))
                raw[site + 4] ^= 1
                copy.write_bytes(raw)

            # In standard builds the upper bytes of the PM and time
            # pointers looked like calls to register and unregister a
            # shutdown handler. Keep each word intact but remove its
            # consumer. Both classifications must now fail closed.
            start, _ = owner.by_name["strftimeFunc"]
            # A shared day constant moves the PM pointers by one word.
            # Decode their actual L32R displacements from the image.
            for use in (0x206, 0x200, 0x267, 0x2c3):
                load = start + use
                word = literal_address(load)
                self.assertTrue(sqlite.is_strftime_literal(owner, word + 1))
                site = offset(load)
                raw[site] ^= 0x10  # load a10 instead of a11
                copy.write_bytes(raw)
                self.assertFalse(sqlite.is_strftime_literal(owner, word + 1))
                raw[site] ^= 0x10
                copy.write_bytes(raw)

            # Leave every string pointer and its consumer intact. Redirect
            # one of the six day loads to a neighbouring literal. Neither a
            # shared nor an in-pool constant can now justify the layout.
            word = literal_address(start + 0x206)
            site = offset(start + 0x12e) + 1
            raw[site] ^= 1
            copy.write_bytes(raw)
            self.assertFalse(sqlite.is_strftime_literal(owner, word + 1))
            raw[site] ^= 1
            copy.write_bytes(raw)

            # A local division veneer and an earlier day literal can have
            # the same pool size as the opposite layout. A redirected
            # divider must invalidate the classification in either case.
            site = offset(start + 0x25f) + 1
            raw[site] ^= 1
            copy.write_bytes(raw)
            self.assertFalse(sqlite.is_strftime_literal(owner, word + 1))
            raw[site] ^= 1
            copy.write_bytes(raw)

            # Mutate only the destination register of the Wi-Fi callback
            # load. The slot inventory and stack frame sizes stay intact.
            start, size = owner.by_name["set_default_wifi_handlers"]
            block = owner._blocks(copy, start + size)
            frame, = owner.frames[start]
            ops = platform.xt.decode(block(start), start, size, frame, disassemble_at=block)
            site, = (pc for pc, (_, op, args) in ops.items()
                     if op == "l32r" and "<esp_wifi_stop>" in args[1])
            target = offset(site)
            raw[target] ^= 0x10  # l32r a10 -> l32r a11
            copy.write_bytes(raw)
            with self.assertRaisesRegex(ValueError, "unverified shutdown argument"):
                owner.verify_restart_exit()
            raw[target] ^= 0x10
            copy.write_bytes(raw)

            # The VM can suppress logging during raw REPL. Restoring a
            # different register opens an indirect call without changing
            # the pointer inventory or any frame in the graph.
            start, size = owner.by_name["mp_task"]
            code = owner._blocks(copy, start + size)
            frame, = owner.frames[start]
            ops = platform.xt.decode(code(start), start, size, frame, disassemble_at=code)
            setters = sorted(pc for pc, (_, op, args) in ops.items()
                             if op == "l32r" and "<esp_log_set_vprintf>" in args[1])
            restore = offset(setters[1] - 3)
            saved = raw[restore:restore + 3]
            raw[restore] ^= 1 << 4  # or a10,a6,a6 -> or a10,a6,a7
            copy.write_bytes(raw)
            with self.assertRaisesRegex(ValueError, "unverified VM log sink restoration"):
                platform.ble.radio.bind_log(owner, platform.ble)
            raw[restore:restore + 3] = saved
            copy.write_bytes(raw)

            # At one link address the final byte of a BBCI and the first
            # two bytes of the next L32R looked like a CALL8 to vprintf_null.
            # A real CALL8 at the branch boundary must still be rejected.
            start, size = owner.by_name["ieee80211_encap_esfbuf"]
            # Find the reachable branch, independent of the relocated
            # literal displacement in the following instruction.
            block = owner._blocks(copy, start + size)
            body = platform.xt.decode(block(start), start, size, 96, disassemble_at=block)
            here, = [pc for pc, (end, op, args) in body.items()
                     if op == "bbci" and args[:2] == ["a4", "5"] and end == pc + 3
                     and body[end][1] == "l32r" and "<ieee80211_ethbroadcast>" in body[end][2][1]]
            branch = offset(here)
            saved = raw[branch:branch + 3]
            delta = owner.by_name["vprintf_null"][0] - (here & ~3) - 4
            self.assertTrue(-(1 << 19) <= delta < (1 << 19) and not delta % 4)
            call = 0x25 | (((delta // 4) & 0x3FFFF) << 6)
            raw[branch:branch + 3] = call.to_bytes(3, "little")
            copy.write_bytes(raw)
            with self.assertRaisesRegex(ValueError, "unexpected IDF log reference to vprintf_null"):
                platform.ble.radio.bind_log(owner, platform.ble)
            raw[branch:branch + 3] = saved
            copy.write_bytes(raw)

            # Insert another reachable load of the same TLS setter.
            # The allocated pointer inventory alone cannot detect this.
            start, size = owner.by_name["mp_thread_set_state"]
            first = offset(start)
            source = raw.index(bytes.fromhex("a2a00081"), first, first + size)
            saved = raw[source:source + 3]
            here = start + source - first
            displacement = int.from_bytes(raw[source + 4:source + 6], "little") - 65536
            literal = ((here + 6) & ~3) + displacement * 4
            load = (literal - ((here + 3) & ~3)) // 4
            raw[source:source + 3] = bytes([0x81]) + (load & 0xFFFF).to_bytes(2, "little")
            copy.write_bytes(raw)
            with self.assertRaisesRegex(ValueError, "unexpected TLS reference"):
                platform.ble.radio.verify_tls_sites(owner)
            raw[source:source + 3] = saved
            copy.write_bytes(raw)

            # Redirect the store that installs a pthread destructor to
            # the key number. All registered target addresses still exist.
            start, size = owner.by_name["pthread_key_create"]
            first = offset(start)
            store = raw.index(bytes.fromhex("3917"), first, first + size)
            raw[store] = 0x89  # s32i.n a8,a7,4 instead of a3
            copy.write_bytes(raw)
            with self.assertRaisesRegex(ValueError, "pthread key publication"):
                platform.ble.bind(owner, owner.listing)
            raw[store] = 0x39
            copy.write_bytes(raw)

            # Mutate linked operands without changing the stack frame.
            # IOERR instead of RANGE/TOOBIG, an unowned memory cell, a
            # lost copy sentinel and a changed MEM_Dyn test can all
            # introduce callbacks excluded from a valid statement loan.
            for name, old, new, diagnostic in (
                    ("columnMem", "1c9b", "0cab", "unverified a11"),
                    ("sqlite3VdbeMemSetText", "1c2b", "0cab", "unverified a11"),
                    ("sqlite3_clear_bindings", "a22219", "a22218", "unverified a10"),
                    ("sqlite3ErrorFinish", "a22249", "a22248", "unverified a10"),
                    ("sqlite3_errmsg", "a22249", "a22248", "unverified a10"),
                    ("sqlite3ValueText", "07e809", "17e809", "message type"),
                    ("bindText", "e8c1", "e8d1", "unresolved call"),
                    ("sqlite3_bind_blob", "6901", "5901", "destructor spill"),
                    ("sqlite3VdbeMemGrow", "821208", "821209", "unresolved call")):
                address, size = owner.by_name[name]
                start = offset(address)
                before = bytes.fromhex(old)
                index = raw.index(before, start, start + size)
                raw[index:index + len(before)] = bytes.fromhex(new)
                copy.write_bytes(raw)
                with self.assertRaisesRegex(ValueError, diagnostic):
                    owner.visit(address)
                raw[index:index + len(before)] = before
            copy.write_bytes(raw)

            # Keep both call targets and frame sizes. Invert the null
            # branch, request a different column or change the blob
            # flag. Each can reopen the conversion path.
            for fn, before, after, diagnostic in (
                    (sqlite.STORE + "expect", "7d0a1667", "7d0a5667", "column loan"),
                    (sqlite.STORE + "expect", "1667050c0b", "1667050c1b", "column loan"),
                    ("sqlite3ValueBytes", "47680b", "57680b", "byte count dispatch")):
                address, size = owner.by_name[fn]
                start = offset(address)
                original = bytes.fromhex(before)
                index = raw.index(original, start, start + size)
                raw[index:index + len(original)] = bytes.fromhex(after)
                copy.write_bytes(raw)
                with self.assertRaisesRegex(ValueError, diagnostic):
                    sqlite.verify_lengths(owner, platform.ble)
                raw[index:index + len(original)] = original
            copy.write_bytes(raw)

            # Replace SQLITE_TRANSIENT with an arbitrary destructor sentinel
            # in the actual Rust caller. The API target and frame are unchanged.
            bind = owner.by_name["sqlite3_bind_text"][0]
            caller = next(int(pc, 16) for pc, fn in report["rust"]["functions"].items()
                          if hex(bind) in fn["platform_callees"])
            size, name = owner.symbols[caller]
            frame, = frames[caller]

            def read_binding():
                return sqlite.xt.calls(owner.read(copy, caller, caller + size), caller,
                                       size, frame, name, transient={bind})

            self.assertIn(bind, read_binding())
            start = offset(caller)
            index = raw.index(bytes.fromhex("7cfe"), start, start + size)
            raw[index + 1] = 0xee  # movi.n a14, -2
            copy.write_bytes(raw)
            with self.assertRaisesRegex(ValueError, "unverified SQLite destructor"):
                read_binding()
            raw[index + 1] = 0xfe
            copy.write_bytes(raw)

            # A linear sweep used to decode the two padding bytes and
            # miss this last CALL8. Redirect the real call to sqlite3_config
            # without changing the stack frame or the literal inventory.
            start, size = owner.by_name["select_rtc_slow_clk"]
            site = start + size - 5
            target = offset(site)
            saved = raw[target:target + 3]
            self.assertEqual(saved[0] & 63, 0x25)
            delta = owner.by_name[sqlite.CONFIG][0] - (site & ~3) - 4
            self.assertTrue(-(1 << 19) <= delta < (1 << 19) and not delta % 4)
            call = 0x25 | (((delta // 4) & 0x3FFFF) << 6)
            raw[target:target + 3] = call.to_bytes(3, "little")
            copy.write_bytes(raw)
            with self.assertRaisesRegex(ValueError, "unknown SQLite configuration call sites"):
                sqlite.bind(owner, platform.ble)
            raw[target:target + 3] = saved
            copy.write_bytes(raw)

            # In build 20261219104734 the second byte of an S32I.N
            # and both bytes of MOVI.N looked like an L32R to the
            # SQLite setter. The same literal at a real instruction
            # boundary must fail, even in that same UART function.
            start, size = owner.by_name["coffee_uart_supervisor_task"]
            frame, = owner.frames[start]
            code = radio.reference_body(owner, start, size, "coffee_uart_supervisor_task",
                                        frame, start, sqlite.CONFIG)
            word, = sqlite._pointers(copy, owner.by_name[sqlite.CONFIG][0])
            site = next(pc for pc, (_, op, _) in code.items()
                        if op == "l32r" and 0 < ((pc + 3) & ~3) - word <= 4 * 65536)
            self.assertTrue(sqlite._inside_instruction(owner, radio, site + 1))
            index = offset(site) + 1
            saved = raw[index:index + 2]
            displacement = (word - ((site + 3) & ~3)) // 4
            raw[index:index + 2] = (displacement & 0xffff).to_bytes(2, "little")
            copy.write_bytes(raw)
            with self.assertRaisesRegex(ValueError, "unknown SQLite configuration call sites"):
                sqlite.bind(owner, platform.ble)
            raw[index:index + 2] = saved
            copy.write_bytes(raw)

            # A different xInit in either method family changes the
            # call tree even if the registering caller has the same frame.
            for table, field in (("memsys5Methods", 20), ("defaultMethods", 8)):
                target, = [a for name, (a, size) in owner.by_name.items()
                           if name.split("$")[0] == table and size == (32 if field == 20 else 52)]
                index = offset(target + field)
                raw[index] ^= 4
                copy.write_bytes(raw)
                with self.assertRaisesRegex(ValueError, "changed SQLite method table"):
                    sqlite.bind(owner, platform.ble)
                raw[index] ^= 4
            addr = offset(owner.by_name["sqlite3Config"][0] + 236)
            raw[addr] = 1
            copy.write_bytes(raw)
            with self.assertRaisesRegex(ValueError, "initial logger"):
                sqlite.bind(owner, platform.ble)
            raw[addr] = 0
            sites, _ = sqlite._calls(owner, sqlite.OPEN, owner.by_name["sqlite3_config"][0], True)
            pc = next(site for site, op in sites.items() if op == 24)
            # MOVI.N a10,24 -> MOVI.N a10,16 in the linked call setup.
            index = offset(pc)
            setup = raw.rfind(bytes((0x1c, 0x8a)), index - 16, index)
            self.assertGreaterEqual(setup, 0)
            raw[setup + 1] = 0x0a
            copy.write_bytes(raw)
            with self.assertRaisesRegex(ValueError, "unexpected SQLite config calls"):
                sqlite.bind(owner, platform.ble)

    def test_shutdown_keeps_the_logger_when_scale_and_panel_guards_are_absent(self):
        # Both guarded owner walks suppress logging at this wrapper. Reusing
        # their successors during shutdown would silently lose the longer
        # of two routes to the formatter, even though the other still logs.
        from tools.check_platform_stack import rom_costs, wifi_costs
        work = Path(os.environ["COFFEE_BUILD_WORKSPACE"])
        data = json.loads((work / "stack-checks/result.json").read_text())["rust"]["platform"]
        wifi_costs(data)
        graph = data["wifi_stop"]
        wrapper, = [v for v in graph.values() if v["name"] == "coffee_wifi_log"]
        emit, = [pc for pc, v in graph.items() if v["name"] == "esp_log_writev"]
        wrapper["callees"].remove(emit)
        # Recompute every peak so a simple arithmetic check will still pass.
        known = rom_costs()
        known.update({pc: v["frame_bytes"] for pc, v in data["storage_boundaries"].items()})
        for pc, node in sorted(graph.items(), key=lambda pair: pair[1]["peak_bytes"]):
            known[pc] = node["peak_bytes"] = node["frame_bytes"] + max(
                (known[child] for child in node["callees"]), default=0)
        with self.assertRaisesRegex(ValueError, "missing unguarded Wi-Fi logger"):
            wifi_costs(data)

    def test_watchdog_covers_unbuffered_output_after_console_allocation_failure(self):
        # The former watchdog budget admitted the first vprintf frame.
        # It could not cover both activations plus the stream lock.
        from tools.check_firmware_stacks import verify_linked_frames
        work = Path(os.environ["COFFEE_BUILD_WORKSPACE"])
        elf = Path(os.environ["COFFEE_DIAG_BUILD_PATH"]) / "micropython.elf"
        rust = json.loads((work / "stack-checks/result.json").read_text())["rust"]
        raw = elf.read_bytes()
        verify_linked_frames(raw, rust, False)
        # Trial inspection can hold the machine but never initiates
        # restart. Startup still has a restart path on spawn failure.
        self.assertEqual(set(rust["required_trial_subtree_limits_bytes"]), {"vprintf"})
        start = rust["required_start_subtree_limits_bytes"]
        original = start["esp_restart"]
        # The earlier 3,328-byte restart budget accommodated both
        # formatters and the first lock, but missed the USB write.
        start["esp_restart"] = 3328
        with self.assertRaisesRegex(ValueError, "start Wi-Fi shutdown and formatter"):
            verify_linked_frames(raw, rust, False)
        start["esp_restart"] = original
        rust["required_watch_subtree_limits_bytes"]["vprintf"] = 2096
        with self.assertRaisesRegex(ValueError, "watch formatter and lock"):
            verify_linked_frames(raw, rust, False)

    def test_receiver_covers_logging_on_socket_cleanup(self):
        # The former 4096-byte stack passed the socket ENTRY check, but
        # left too little for semaphore allocation failure during cleanup
        # with an unbuffered console. Exercise both limits independently.
        from tools.check_firmware_stacks import verify_linked_frames
        work = Path(os.environ["COFFEE_BUILD_WORKSPACE"])
        raw = (Path(os.environ["COFFEE_DIAG_BUILD_PATH"]) / "micropython.elf").read_bytes()
        rust = json.loads((work / "stack-checks/result.json").read_text())["rust"]
        verify_linked_frames(raw, rust, False)
        limits = rust["required_receiver_subtree_limits_bytes"]
        for caller, old in (("lwip_select", 3376), ("lwip_recv", 3408)):
            with self.subTest(caller=caller):
                altered = dict(rust, required_receiver_subtree_limits_bytes={**limits, caller: old})
                with self.assertRaisesRegex(ValueError, f"{caller} cleanup and formatter"):
                    verify_linked_frames(raw, altered, False)

        # Counting only the outer drain accepts this budget. The second
        # activation retains another 64 bytes above the same console path.
        nested = rust["platform"]["socket_costs"]["lwip_select"]["required_subtree_limits_bytes"]
        short = limits["lwip_select"] - (nested["vprintf"] - 2912) - 16
        altered = dict(rust, required_receiver_subtree_limits_bytes={**limits, "lwip_select": short})
        from tools.check_platform_stack import socket_costs
        data = dict(rust["platform"])
        data["socket_costs"] = socket_costs(data, altered["required_receiver_subtree_limits_bytes"])
        with self.assertRaisesRegex(ValueError, "lwip_select nested cleanup and formatter"):
            verify_linked_frames(raw, dict(altered, platform=data), False)

        # The receive callback still has both data readers on its stack.
        # 3,856 B passes the outer and nested cleanup checks alone.
        altered = dict(rust, required_receiver_subtree_limits_bytes={**limits, "lwip_recv": 3856})
        data["socket_costs"] = socket_costs(data, altered["required_receiver_subtree_limits_bytes"])
        with self.assertRaisesRegex(ValueError, "receive event and formatter"):
            verify_linked_frames(raw, dict(altered, platform=data), False)

        # A 4,608-byte receiver cleared the nested event check by 48 bytes.
        # It still missed the packet release diagnostic by 368 bytes.
        altered = dict(rust, required_receiver_subtree_limits_bytes={**limits, "lwip_recv": 3920})
        data["socket_costs"] = socket_costs(data, altered["required_receiver_subtree_limits_bytes"])
        with self.assertRaisesRegex(ValueError, "lwip_recv Wi-Fi packet release and formatter"):
            verify_linked_frames(raw, dict(altered, platform=data), False)

    def test_receipt_rejects_consistently_understated_client_entry(self):
        # A closed VM entry has no incoming task edge. Its recorded frame,
        # peak and root can agree even while understating the linked code.
        work = Path(os.environ["COFFEE_BUILD_WORKSPACE"])
        elf = Path(os.environ["COFFEE_DIAG_BUILD_PATH"]) / "micropython.elf"
        report = json.loads((work / "stack-checks/result.json").read_text())
        rust = report["rust"]
        name = "coffee_client_snapshot"
        node = next(n for n in rust["functions"].values() if n["name"] == name)
        delta = -16 if node["frame_bytes"] >= 32 else 16
        node["frame_bytes"] += delta
        node["peak_bytes"] += delta
        rust["entry_peaks_bytes"][name] += delta
        with tempfile.TemporaryDirectory() as output:
            changed = Path(output) / "changed.json"
            changed.write_text(json.dumps(report))
            with self.assertRaisesRegex(ValueError, "linked ENTRY frame mismatch"):
                verify_receipt(elf, changed)

    def test_recovery_driver_addresses_match_elf_even_if_both_graphs_agree(self):
        if not os.getenv("COFFEE_BUILD_OUTPUT"):
            self.skipTest("requires a matching recovery bundle")
        output = Path(os.environ["COFFEE_BUILD_OUTPUT"])
        receipt = output / "stack-checks/recovery/result.json"
        report = json.loads(receipt.read_text())
        rust = report["rust"]
        # Swapping two labels in both graphs preserves all stack arithmetic
        # and call edges. Only an independent ELF address check can tell.
        a, b = "coffee_recover_read", "coffee_recover_write"
        exchange = {a: b, b: a}
        for node in rust["recovery"]["functions"].values():
            node["name"] = exchange.get(node["name"], node["name"])
        for node in rust["functions"].values():
            calls = node["platform_callees"]
            for address, name in calls.items():
                calls[address] = exchange.get(name, name)
        with tempfile.TemporaryDirectory() as tmp:
            changed = Path(tmp) / "changed.json"
            changed.write_text(json.dumps(report))
            with self.assertRaisesRegex(ValueError, "unverified ELF symbol address"):
                verify_receipt(output / "recovery.elf", changed, recovery=True)

    def test_recovery_graph_rejects_sdk_allowances_and_tampered_task_bounds(self):
        if not os.getenv("COFFEE_BUILD_OUTPUT"):
            self.skipTest("requires a matching recovery bundle")
        output = Path(os.environ["COFFEE_BUILD_OUTPUT"])
        elf = output / "recovery.elf"
        receipt = output / "stack-checks/recovery/result.json"
        verify_receipt(elf, receipt, recovery=True)
        with tempfile.TemporaryDirectory() as tmp:
            changed = Path(tmp) / "changed.json"
            for change in ("sdk", "reserve", "cycle", "peak", "allocation", "console", "dma", "flash",
                           "nvs", "restart", "sd", "slot_read", "slot_flash", "slot_hash",
                           "image_read", "image_hash", "sd_abort", "sd_commit", "sd_tail", "record_probe", "power", "lcd", "confirm", "flush", "save", "warning", "disconnected"):
                with self.subTest(change=change):
                    report = json.loads(receipt.read_text())
                    data = report["rust"]["recovery"]
                    start = data["functions"][data["entry"]]
                    if change == "sdk":
                        data["external"]["0x1"] = "snprintf"
                        data["external_allowance_bytes"] = 3072
                    elif change == "reserve":
                        data["available_bytes"] += 16
                    elif change == "cycle":
                        start["callees"].append(data["entry"])
                    elif change == "peak":
                        start["peak_bytes"] -= 16
                    elif change == "allocation":
                        node = next(n for n in data["functions"].values() if n["dynamic_bytes"])
                        node["dynamic_bytes"] = 0
                    elif change == "console":
                        # The ROM UART dispatcher must stay reachable from
                        # the formatter even when it is off the deepest path.
                        for node in data["functions"].values():
                            if "0x40043ce8" in node["callees"]:
                                node["callees"].remove("0x40043ce8")
                    elif change in ("dma", "flash", "nvs", "restart", "sd", "slot_read",
                                    "slot_flash", "slot_hash", "image_read", "image_hash",
                                    "sd_abort", "sd_commit", "sd_tail", "record_probe", "power", "lcd", "confirm", "flush", "save", "warning"):
                        target = {
                            "slot_read": "coffee_recover_read",
                            "slot_flash": "coffee_recover_write",
                            "slot_hash": "coffee_recover_hash_end",
                            "confirm": "coffee_boot_confirm",
                            "flush": "coffee_boot_flush",
                            "save": "coffee_boot_save",
                            "warning": "coffee_boot_warning",
                            "power": "coffee_board_write",
                            "lcd": "coffee_board_released",
                            "sd_abort": "coffee_sd_abort",
                            "sd_commit": "coffee_journal_sync",
                            "sd_tail": "coffee_journal_tail",
                            "record_probe": "coffee_kv_blob",
                            "image_read": "coffee_image_read",
                            "image_hash": "coffee_image_hash_update",
                            "dma": "gdma_ahb_hal_start_with_desc",
                            "flash": "spi_flash_chip_winbond_erase_sector",
                            "nvs": "nvs::NVSHandleSimple::commit()",
                            "restart": "esp_sync_timekeeping_timers",
                            "sd": "sdspi_host_do_transaction",
                        }[change]
                        method = next(a for a, n in data["functions"].items()
                                      if n["name"] == target)
                        for node in data["functions"].values():
                            if method in node["callees"]:
                                node["callees"].remove(method)
                    else:
                        data["functions"]["0x1"] = dict(start)
                    changed.write_text(json.dumps(report))
                    with self.assertRaises(ValueError):
                        verify_receipt(elf, changed, recovery=True)

    def test_receipt_is_bound_to_the_image_and_requires_consistent_bounds(self):
        work = Path(os.environ["COFFEE_BUILD_WORKSPACE"])
        elf = Path(os.environ["COFFEE_DIAG_BUILD_PATH"]) / "micropython.elf"
        receipt = work / "stack-checks/result.json"
        verify_receipt(elf, receipt)
        # Add a platform callback while keeping the leaf frame and its
        # retained classification consistent. Even an approved platform
        # import must not escape a radio diagnostic entry under owner_mux.
        evidence = json.loads(receipt.read_text())["rust"]
        diagnostic = "coffee_scale_att_trace_state"
        if diagnostic in evidence["entry_peaks_bytes"]:
            from tools.check_firmware_stacks import verify_rust_bounds
            node = next(n for n in evidence["functions"].values() if n["name"] == diagnostic)
            lock = next(pc for pc, n in evidence["platform"]["functions"].items()
                        if n["name"] == "coffee_slot_lock")
            node["platform_callees"][lock] = "coffee_slot_lock"
            node["excludes_external_callback"] = True
            evidence["retained_at_callback_bytes"][diagnostic] = node["frame_bytes"]
            with self.assertRaisesRegex(ValueError, "diagnostic entry reaches a platform callback"):
                verify_rust_bounds(evidence)
        creations = json.loads(receipt.read_text())["rust"]["platform"]["task_creations"]
        for task in ("telemetry", "touch", "display", "pump", "body"):
            self.assertLess(creations["coffee_storage_task"]["priority"],
                            creations[f"coffee_{task}_task"]["priority"])
        with tempfile.TemporaryDirectory() as output:
            path = Path(output) / "changed.json"
            for change in ("image", "cycle", "peak", "callback", "overflow",
                           "driver", "prefix", "allocation", "import", "task_budget",
                           "telemetry", "detached_recorder", "detached_receiver", "ring_method", "creation",
                           "gatt", "radio_start", "coexistence", "cleanup", "destructor", "readback", "journal_write", "journal_sync", "boot_mark", "mount_reader", "controller", "yield",
                           "mixer", "mixer_budget", "panel", "display_observation", "speaker", "network", "touch_device", "storage_owner", "storage_reserve",
                           "queue_send", "queue_wait", "producer_budget", "watch_limit", "trial_limit", "main_caller", "receiver_limit", "receiver_entry", "statement_prefix", "admission_prefix", "query_prefix", "storage_journal", "storage_limit", "storage_entry", "storage_cycle",
                           "shot event", "shot loss", "shot query", "shot binding", "stop binding", "teardown receipt", "touch pause",
                           "capture JSONL", "thermal calibration", "queue and retry schedule",
                           "initial mount", "mount retry", "database retry", "staging", "resource history",
                           "catalog", "journal", "NVS setup", "update worker",
                           "io_cap", "fat", "storage_nvs", "sha", "adc", "bus_teardown", "sql_config", "sql_error", "brew_cap", "radio"):
                with self.subTest(change=change):
                    report = json.loads(receipt.read_text())
                    rust = report["rust"]
                    address, node = next(iter(rust["functions"].items()))
                    if change == "image":
                        report["elf_sha256"] = "0" * 64
                    elif change == "cycle":
                        node["callees"].append(address)
                    elif change == "peak":
                        node["peak_bytes"] += 16
                    elif change == "callback":
                        rust["retained_at_callback_bytes"].popitem()
                    elif change == "import":
                        caller = next(node for node in rust["functions"].values()
                                      if node["platform_callees"])
                        caller["platform_callees"].popitem()
                    elif change == "display_observation":
                        # Matching the shot costs less than updating the
                        # model. Losing that edge leaves every peak intact.
                        functions = rust["functions"]
                        observe = next(fn for fn in functions.values()
                                       if fn["name"] == "coffee::display::observe::observe")
                        match = next(pc for pc in observe["callees"]
                                     if functions.get(pc, {}).get("name") ==
                                     "coffee::display::model::coffee_display_shot_observation")
                        observe["callees"].remove(match)
                    elif change == "mixer_budget":
                        from tools.check_panel_stack import MIXER
                        rust["selected_task_paths"]["Platform " + MIXER]["available_bytes"] += 16
                    elif change == "task_budget":
                        rust["selected_task_paths"]["Platform coffee_brew_task"]["available_bytes"] += 16
                    elif change == "brew_cap":
                        rust["platform"]["complete_task_caps"]["coffee_brew_task"] += 16
                    elif change == "creation":
                        rust["platform"]["task_creations"]["coffee_telemetry_task"]["bytes"] -= 16
                    elif change == "storage_owner":
                        rust["storage"]["owner_bytes"] -= 16
                    elif change == "storage_reserve":
                        rust["storage"]["reserve_bytes"] -= 16
                    elif change == "io_cap":
                        rust["storage"]["io_cap_bytes"] -= 16
                    elif change == "producer_budget":
                        key = "Platform coffee_data_plane_usb_ota_poc_http_receive_begin"
                        rust["selected_task_paths"][key]["available_bytes"] += 16
                    elif change == "trial_limit":
                        rust["required_trial_subtree_limits_bytes"]["vprintf"] += 16
                    elif change == "main_caller":
                        rust["platform"]["main_prefix"]["main_task"] -= 16
                    elif change == "watch_limit":
                        rust["required_watch_subtree_limits_bytes"]["esp_restart"] = (
                            rust["required_external_subtree_limits_bytes"]["esp_restart"])
                    elif change == "receiver_limit":
                        rust["required_receiver_subtree_limits_bytes"]["lwip_select"] += 16
                    elif change == "receiver_entry":
                        rust["platform"]["receiver_boundaries"].popitem()
                    elif change == "statement_prefix":
                        rust["storage"]["statement_prefix_bytes"]["coffee_db_fit_next"] -= 16
                    elif change == "admission_prefix":
                        rust["storage"]["statement_prefix_bytes"]["coffee_db_apply"] -= 16
                    elif change == "query_prefix":
                        rust["storage"]["statement_prefix_bytes"]["coffee_db_query"] -= 16
                    elif change == "storage_limit":
                        rust["required_external_subtree_limits_bytes"]["sqlite3_step"] += 16
                    elif change == "storage_entry":
                        rust["platform"]["storage_boundaries"].popitem()
                    elif change == "storage_cycle":
                        # Delete just the retry edge. Startup reaches the
                        # same initializer, so a root inventory still passes.
                        from tools import check_storage_drivers as io
                        functions = rust["platform"]["functions"]
                        cycle = next(n for n in functions.values() if n["name"] == io.CYCLE)
                        retry = next(pc for pc, fn in functions.items() if fn["name"] == io.WORKSPACE + "mount")
                        cycle["callees"].remove(retry)
                    elif change == "touch pause":
                        caller = next(node for node in rust["platform"]["functions"].values()
                                      if node["name"] == "coffee_touch_service")
                        poll = next(pc for pc, fn in rust["functions"].items()
                                    if fn["name"] == "coffee_rotation_poll_locked")
                        caller["callees"].remove(poll)
                    elif change == "teardown receipt":
                        # The driver install path dominates the total. Removing
                        # a smaller cancellation edge must still be detected.
                        caller = next(node for node in rust["platform"]["functions"].values()
                                      if node["name"] == "uart_port_io")
                        cancel = next(pc for pc, fn in rust["functions"].items()
                                      if fn["name"] == "coffee_command_cancel")
                        caller["callees"].remove(cancel)
                    elif change == "stop binding":
                        # A consistent but smaller claim omits part of
                        # the stop-input snapshot retained by the binding.
                        rust["platform"]["uart_binding_frames"]["coffee_uart_stop_input_snapshot"] -= 16
                        rust["selected_task_paths"]["Workspace stop input"]["depth_bytes"] -= 16
                    elif change == "shot binding":
                        # Change the helper retained by the deepest caller
                        # and the reported sum together. Only the linked
                        # ENTRY can distinguish these consistent numbers.
                        rust["platform"]["shot_binding_frames"]["submit_shot_request"] -= 16
                        rust["selected_task_paths"]["Workspace shot submission"]["depth_bytes"] -= 16
                    elif change in ("capture JSONL", "thermal calibration", "queue and retry schedule"):
                        rust["selected_task_paths"]["Storage " + change]["available_bytes"] += 2048
                    elif change in rust["storage"]["native_depths"]:
                        # Both totals used to agree after the same subtraction.
                        # Rebuilding from the linked frames exposes the deficit.
                        rust["storage"]["native_depths"][change] -= 16
                        rust["selected_task_paths"]["Storage " + change]["depth_bytes"] -= 16
                    elif change == "storage_journal":
                        rust["storage"]["native_depths"].pop("journal")
                    elif change == "telemetry":
                        rust["platform"]["roots"]["coffee_telemetry_task"]["prefix_bytes"] = 16
                    elif change in ("detached_recorder", "detached_receiver"):
                        graph = rust["platform"]["functions"]
                        name = ("coffee_receive_execute" if change == "detached_receiver"
                                else "coffee_cycle_live")
                        address = next(a for a, n in rust["functions"].items()
                                       if n["name"] == name)
                        for caller in graph.values():
                            if address in caller["callees"]:
                                caller["callees"].remove(address)
                    elif change in ("fat", "storage_nvs", "sha", "mixer", "panel", "speaker", "network",
                                    "ring_method", "controller", "yield", "touch_device", "adc",
                                    "bus_teardown", "sql_config", "sql_error", "radio", "gatt", "radio_start", "coexistence", "cleanup", "destructor", "readback", "journal_write", "journal_sync", "boot_mark", "mount_reader", "queue_send", "queue_wait"):
                        from tools.check_touch_stack import TOUCH_READ
                        graph = rust["platform"]["functions"]
                        name = {
                            "ring_method": "prvGetItemByteBuf",
                            "controller": "API_vhci_host_send_packet",
                            "gatt": "gatt_exchange_mtu",
                            "radio_start": "nimble_port_init",
                            "coexistence": "coffee_wifi_logv",
                            "cleanup": "_xt_coproc_release",
                            "destructor": "sys_thread_sem_free",
                            "readback": "coffee_stage_read",
                            "journal_write": "coffee_journal_write",
                            "journal_sync": "coffee_journal_sync",
                            "boot_mark": "coffee_slot_mark_valid",
                            "mount_reader": "nvs_get_u64",
                            "queue_send": "coffee_queue_send",
                            "queue_wait": "coffee_queue_pause",
                            "radio": "ble_hs_hci_cmd_tx",
                            "yield": "vTaskSwitchContext",
                            "touch_device": TOUCH_READ,
                            "panel": "spi_bus_lock_acquire_end",
                            "speaker": "i2s_new_channel",
                            "mixer": "i2s_channel_enable",
                            "fat": "vfs_fat_fsync",
                            "storage_nvs": "nvs_commit",
                            "sha": "esp_sha_dma",
                            "network": "esp_wifi_sta_get_ap_info",
                            "adc": "pump_pressure_read_conversion",
                            "bus_teardown": "coffee_bus_destroy",
                            "sql_config": "sqlite3_config",
                            "sql_error": "sqlite3_extended_errcode",
                        }[change]
                        method = next(a for a, n in graph.items() if n["name"] == name)
                        for caller in graph.values():
                            if method in caller["callees"]:
                                caller["callees"].remove(method)
                    elif change == "driver":
                        rust["platform"]["roots"].popitem()
                    elif change == "prefix":
                        # Keep the driver's reported sum consistent. The boot
                        # entry must still account for every retained caller.
                        rust["platform"]["roots"]["coffee_uart_claim"]["prefix_bytes"] -= 16
                        rust["selected_task_paths"]["Platform coffee_uart_claim"]["depth_bytes"] -= 16
                    elif change == "allocation":
                        driver = next(n for n in rust["platform"]["functions"].values()
                                      if n["dynamic_bytes"])
                        driver["dynamic_bytes"] = 0
                    else:
                        task = next(iter(rust["selected_task_paths"].values()))
                        task["depth_bytes"] = task["available_bytes"] + 16
                    path.write_text(json.dumps(report))
                    with self.assertRaises(ValueError):
                        verify_receipt(elf, path)


class FirmwareStackTests(unittest.TestCase):
    def setUp(self):
        objcopy = shutil.which("xtensa-esp32s3-elf-objcopy")
        if objcopy is None:
            self.skipTest("requires the pinned Xtensa toolchain on PATH")
        self.objcopy = Path(objcopy)
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)
        self.original = self.root / "original.elf"
        self.analysis = self.root / "analysis.elf"
        # Generate real Xtensa code, properties and unwind metadata together.
        compiler = self.objcopy.with_name("xtensa-esp32s3-elf-gcc")
        subprocess.run([compiler, "-g", "-nostdlib", "-Wl,-e,main", "-x", "c",
                        "-", "-o", self.original], check=True,
                       input=b"int main(void) { return 42; }\n")
        self.copy("--remove-section=.xt.prop", self.original, self.analysis)

    def copy(self, *args):
        subprocess.run([str(self.objcopy), *map(str, args)], check=True,
                       capture_output=True)

    def test_analysis_copy_preserves_real_xtensa_code_and_unwind_evidence(self):
        protected = verify_analysis_copy(self.original, self.analysis)
        self.assertIn(".text", protected)
        self.assertIn(".debug_frame", protected)

    def test_certificate_rejects_changed_code_and_unwind_evidence(self):
        for section in (".text", ".debug_frame"):
            with self.subTest(section=section):
                payload = self.root / "changed-section"
                self.copy("--dump-section", section + "=" + str(payload), self.analysis)
                raw = bytearray(payload.read_bytes())
                raw[0] ^= 1
                payload.write_bytes(raw)
                damaged = self.root / "damaged.elf"
                self.copy("--update-section", section + "=" + str(payload),
                          self.analysis, damaged)
                with self.assertRaisesRegex(ValueError, "changed allocated sections"):
                    verify_analysis_copy(self.original, damaged)

    def test_failed_real_stack_gate_removes_previous_pass_receipt(self):
        output = self.root / "checks"
        output.mkdir()
        receipt = output / "result.json"
        receipt.write_text('{"result": "PASS"}')
        # This small program lacks the firmware telemetry owners. The gate must
        # reject it and cannot leave an earlier PASS for this output directory.
        with self.assertRaisesRegex(RuntimeError, "check_telemetry_stack failed"):
            check(self.original, self.objcopy.parent, output)
        self.assertFalse(receipt.exists())
        self.assertTrue((output / "check_telemetry_stack.log").read_text())

    def assemble(self, source, *linker_flags):
        from tools.check_storage_startup_stack import _parse_symbols
        prefix = str(self.objcopy).removesuffix("objcopy")
        subprocess.run([prefix+"gcc", "-nostdlib", "-Wl,-e,main", *linker_flags, "-x",
                        "assembler", "-", "-o", self.original], check=True,
                       input=source, text=True)
        symbols = _parse_symbols(subprocess.check_output(
            [prefix+"nm", "-S", self.original], text=True))
        address, size, name = next(s for s in symbols if s[2] == "main")
        assembly = subprocess.check_output(
            [prefix+"objdump", "-d", "--start-address=%#x" % address,
             self.original], text=True)
        return assembly, address, size, name

    def test_speaker_stack_in_both_create_branches(self):
        # The old 2304 B allocation was 80 B short on the I2S shutdown
        # path once the interrupt and Xtensa reserves were included.
        from tools import check_panel_stack as panel, check_rust_stack as xt
        from tools.check_platform_stack import Frame
        for alternative in (3072, 2304):
            asm, address, size, _ = self.assemble(f"""
                .text
                .literal .Ltask, 0x42004000
                .literal .Lcreate, 0x42005000
                .literal .Lstack, 3072
                .literal .Lother, {alternative}
                .global main
                .type main, @function
                .align 4
                main:
                    entry a1, 32
                    l32r a10, .Ltask
                    l32r a12, .Lstack
                    l32r a8, .Lcreate
                    beqz a3, 1f
                    l32r a12, .Lother
                1:  callx8 a8
                    retw.n
                .size main, . - main
            """, "-Wl,-Ttext=0x42000000")
            frame = Frame(panel.BEGIN, set(), {("panel", "mixer"): {0x42004000},
                                               ("panel", "create"): {0x42005000}})
            def check_create():
                return xt.calls(asm, address, size, 32, panel.BEGIN, platform=frame)
            if alternative == 3072:
                self.assertEqual(check_create(), {0x42005000})
            else:
                with self.assertRaisesRegex(ValueError, "speaker task allocation"):
                    check_create()

    def test_literal_call_after_unreachable_alignment_bytes(self):
        from tools.check_storage_startup_stack import _parse_symbols
        from tools.check_telemetry_stack import (
            _disassemble_blocks, _require_direct_or_adjacent_literal_call)
        # Reproduce the timer handoff in the diagnostic build. A linear
        # sweep consumes the first byte of l32r with the two padding bytes.
        source = """
                .text
                .literal .Lpool, handler
                .global main
                .type main, @function
                .align 4
                main:
                .begin no-transform
                    entry a1, 32
                    _bnez a2, .Ltake
                    j .Ldone
                    .byte 0, 0
                .Ltake:
                    l32r a8, .Lpool
                    callx8 a8
                .Ldone:
                    retw.n
                .end no-transform
                .size main, . - main
                .align 4
                .global handler
                .type handler, @function
                handler:
                    entry a1, 32
                    retw.n
                .size handler, . - handler
        """
        for replacement in ("callx8 a8", "callx8 a9", "nop.n\ncallx8 a8"):
            with self.subTest(replacement=replacement):
                _, *caller = self.assemble(source.replace("callx8 a8", replacement),
                                           "-Wl,-Ttext=0x42000000")
                self.copy("--remove-section=.xt.prop", self.original, self.analysis)
                prefix = str(self.objcopy).removesuffix("objcopy")
                symbols = _parse_symbols(subprocess.check_output(
                    [prefix+"nm", "-S", self.analysis], text=True))
                handler = next(s for s in symbols if s[2] == "handler")
                code = _disassemble_blocks(prefix+"objdump", self.analysis, caller)
                if replacement == "callx8 a8":
                    self.assertEqual(_require_direct_or_adjacent_literal_call(
                        [], code, caller, handler), 1)
                else:
                    with self.assertRaisesRegex(RuntimeError, "call edge missing"):
                        _require_direct_or_adjacent_literal_call([], code, caller, handler)

    def test_phy_jump_table_requires_a_guard_on_every_path_and_visits_last_case(self):
        from tools.check_platform_stack import Frame, Platform
        from tools.check_rust_stack import calls
        # Like set_pbus_mem, the linked table is in initialized RAM.
        # The only nested call is in the last of ten entries.
        source = """
            .section .rodata
            .align 4
            cases:
                .word 2f,2f,2f,2f,2f,2f,2f,2f,2f,3f
            .text
            .literal .Lpool, cases
            .global main
            .type main, @function
            .align 4
            main:
            .begin no-transform
                entry a1, 32
                beqz a5, 2f
                movi.n a3, 9
                bltu a3, a2, 2f
            1:  l32r a3, .Lpool
                addx4 a2, a2, a3
                l32i.n a2, a2, 0
                jx a2
            2:  retw.n
            3:  call8 handler
                retw.n
            .end no-transform
            .size main, . - main
            .align 4
            handler:
                entry a1, 32
                retw.n
        """
        def verify(text):
            _, start, size, _ = self.assemble(text, "-Wl,-Ttext=0x42000000",
                                            "-Wl,--section-start=.rodata=0x3fca9000")
            self.copy("--remove-section=.xt.prop", self.original, self.analysis)
            reader = Platform.__new__(Platform)
            reader.objdump = self.objcopy.with_name("xtensa-esp32s3-elf-objdump")
            info = Frame("set_pbus_mem", set(), {})
            info.read_words = lambda a, n: reader.words(self.analysis, a, n)
            block = lambda pc: reader.read(self.analysis, pc, start + size)
            return calls(block(start), start, size, 32, info.name,
                         disassemble_at=block, platform=info)

        self.assertEqual(len(verify(source)), 1)
        for before, after in (("a5, 2f", "a5, 1f"), ("a3, 9", "a3, 10"),
                              ("bltu", "blt"), ("a2, a2, 0", "a2, a2, 4"),
                              ("jx a2", "jx a4"), ("2f,3f", "2f,handler")):
            with self.subTest(change=after), self.assertRaises(ValueError):
                verify(source.replace(before, after))

    def test_stack_checker_rejects_recursion_indirection_and_stack_adjustment(self):
        from tools.check_rust_stack import calls, peaks
        # Assemble actual windowed ABI instructions. These stand-alone ELFs
        # are negative controls for the checker, never executable firmware.
        for instruction, error in [
                ("call8 main", "recursive"),
                ("callx8 a2", "unresolved call"),
                ("s32i a2, a1, 16", "invalid stack store"),
                ("s32i a2, a1, 32", "invalid stack store"),
                ("movsp a1, a2", "unsupported instruction"),
                ("j main", "into ENTRY")]:
            with self.subTest(instruction=instruction):
                source = f"""
                .text
                .global main
                .type main, @function
                .align 4
                main:
                    entry a1, 32
                    {instruction}
                    retw.n
                .size main, . - main
                """
                assembly, address, size, name = self.assemble(source)
                with self.assertRaisesRegex(ValueError, error):
                    edges = calls(assembly, address, size, 32, name)
                    peaks({address: edges}, {address: 32}, {})

    def test_aligned_address_buffers_require_a_bound_on_both_branches(self):
        from tools.check_rust_stack import calls
        from tools.check_platform_stack import Frame
        # A change in one branch can grow both buffers even though
        # ENTRY and the complete nominal call graph remain identical.
        for alternate in ("movi.n a5, 0", "movi.n a5, 2", "movi.n a5, 17", "mov.n a5, a4"):
            source = f"""
                .text
                .global main
                .type main, @function
                .align 4
                main:
                    entry a1, 96
                    beqz a3, 1f
                    movi.n a5, 1
                    j 2f
                1:  {alternate}
                2:  addi.n a9, a5, 15
                    srli a9, a9, 4
                    slli a9, a9, 4
                    sub a8, a1, a9
                    movsp a1, a8
                    sub a8, a1, a9
                    movsp a1, a8
                    retw.n
                .size main, . - main
            """
            assembly, address, size, name = self.assemble(source)
            info = Frame("s_i2c_start_end_command", set(), {})
            if alternate.endswith((", 0", ", 2")):
                calls(assembly, address, size, 96, name, platform=info)
                self.assertEqual(info.dynamic_bytes, 32)
            else:
                with self.assertRaisesRegex(ValueError, "unbounded address allocation"):
                    calls(assembly, address, size, 96, name, platform=info)

    def test_display_row_rejects_repeated_allocation_or_unbounded_width(self):
        from tools.check_panel_stack import ALPHA
        from tools.check_platform_stack import Frame
        from tools.check_rust_stack import calls

        for edit in ("nop.n", "mov.n a5, a4", "addi.n a5, a5, 6", "bnez a4, 2f"):
            for repeat in ("retw.n", "bnez a4, 1b; retw.n"):
                source = f"""
                    .text
                    .global main
                    .type main, @function
                    .align 4
                    main:
                        entry a1, 224
                        mov.n a7, a1
                    1:  {edit}
                        addx2 a8, a5, a5
                        addi.n a8, a8, 15
                        srli a8, a8, 4
                        slli a8, a8, 4
                    2:  sub a8, a1, a8
                        movsp a1, a8
                        {repeat}
                    .size main, . - main
                """
                with self.subTest(edit=edit, repeat=repeat):
                    assembly, address, size, name = self.assemble(source)
                    info = Frame(ALPHA, set(), {})
                    if edit == "nop.n" and repeat == "retw.n":
                        calls(assembly, address, size, 224, name, platform=info)
                        self.assertEqual(info.dynamic_bytes, 16)
                    else:
                        with self.assertRaisesRegex(ValueError, "graphics"):
                            calls(assembly, address, size, 224, name, platform=info)

    def test_only_a_proven_nonnull_pointer_excludes_the_error_logger(self):
        from tools.check_rust_stack import calls
        from tools.check_platform_stack import Frame
        # IDF checks the output argument of esp_cache_get_alignment.
        # The logger on the null arm has an unconstrained function pointer.
        for alternate in ("mov.n a3, a1", "mov.n a3, a4"):
            source = f"""
                .text
                .global main
                .type main, @function
                .align 4
                main:
                    entry a1, 48
                    beqz a2, 1f
                    mov.n a3, a1
                    j 2f
                1:  {alternate}
                2:  bnez a3, 3f
                    callx8 a8
                3:  retw.n
                .size main, . - main
            """
            assembly, address, size, name = self.assemble(source)
            info = Frame(name, set(), {})
            if alternate.endswith("a1"):
                self.assertEqual(calls(assembly, address, size, 48, name, platform=info), set())
            else:
                with self.assertRaisesRegex(ValueError, "unresolved call"):
                    calls(assembly, address, size, 48, name, platform=info)

    def test_shared_call_must_account_for_every_incoming_target(self):
        # Xtensa Rust shares one callx8 among the service request handlers.
        # An unknown alternative must fail even if another branch is known.
        from tools.check_rust_stack import calls
        for alternate in ("l32r a8, .Lsecond", "mov.n a8, a3"):
            source = f"""
                .text
                .literal .Lfirst, 0x400011f4
                .literal .Lsecond, 0x400011e8
                .global main
                .type main, @function
                .align 4
                main:
                    entry a1, 32
                    _beqz a2, .Lelse
                    l32r a8, .Lfirst
                    j .Lcall
                .Lelse:
                    {alternate}
                .Lcall:
                    callx8 a8
                    retw.n
                .size main, . - main
            """
            assembly, address, size, name = self.assemble(source)
            if alternate.startswith("l32r"):
                self.assertEqual(calls(assembly, address, size, 32, name),
                                 {0x400011f4, 0x400011e8})
            else:
                with self.assertRaisesRegex(ValueError, "unresolved call"):
                    calls(assembly, address, size, 32, name)

    def test_hardware_loop_with_clobbered_second_call_target_fails(self):
        # The first call is known. A second trip around the hardware loop
        # would instead dispatch a3, which is not an allowed callback.
        from tools.check_rust_stack import calls
        source = """
            .text
            .literal .Ltarget, 0x400011f4
            .global main
            .type main, @function
            .align 4
            main:
                entry a1, 32
                l32r a8, .Ltarget
                loop a2, .Lend
                callx8 a8
                mov.n a8, a3
            .Lend:
                retw.n
            .size main, . - main
        """
        assembly, address, size, name = self.assemble(source)
        with self.assertRaisesRegex(ValueError, "unresolved call"):
            calls(assembly, address, size, 32, name)

    def test_static_depth_uses_the_deepest_nested_path(self):
        from tools.check_rust_stack import callback_depths, peaks
        # At runtime these siblings return to the same frame between calls.
        graph = {1: {2, 3}, 2: {4}, 3: {4, 5}}
        frames = {1: 64, 2: 96, 3: 32}
        depths = peaks(graph, frames, {4: 16, 5: 32})
        self.assertEqual(depths[1], 176)
        # Like the pressure reader, 3 calls both internal helpers and
        # an external driver. Neither helper remains live at dispatch.
        self.assertEqual(callback_depths(graph, frames, depths, {3}), {1: 96, 3: 32})

    def test_conditional_rom_loop_cannot_hide_unknown_target_on_zero_iterations(self):
        # A nonempty copy loop sets a4. A zero length skips the loop
        # completely and would dispatch the caller-provided value.
        from tools.check_rust_stack import calls
        assembly, address, size, name = self.assemble("""
            .text
            .literal .Ltarget, 0x400011f4
            .global main
            .type main, @function
            .align 4
            main:
                entry a1, 32
                loopnez a2, .Lend
                l32r a4, .Ltarget
                nop.n
            .Lend:
                callx8 a4
                retw.n
            .size main, . - main
        """)
        with self.assertRaisesRegex(ValueError, "unresolved call"):
            calls(assembly, address, size, 32, name)


if __name__ == "__main__":
    unittest.main()
