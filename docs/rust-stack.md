# Rust firmware stack bounds

The [brew, pump and telemetry task entries](rust-ownership.md) run in Rust.
They call native adapters synchronously and some adapters reenter Rust. A
bound at a Rust entry states how much stack its caller must have available.
A whole-task guarantee also requires bounds on all callers, other branches,
external callbacks, system code and interrupt context.

## Reproduce the result

Run the [firmware build](firmware-build.md). The build fails if the set of
linked Coffee Rust exports differs from the checked set. The normal
`artifact/stack-checks/check_telemetry_stack.log` records each function's
frame, peak and callees, and the task path arithmetic. `result.json` binds
the checks to the SHA-256 of the original main ELF. The corresponding
`recovery/result.json` binds a separate analysis to the recovery ELF.
Each `rust` object records the graph by instruction address, frame and
internal peak sizes, ROM leaves and the archive hash when supplied.
The main report also lists required external subtree limits.
`entry_peaks_bytes` gives the internal peak for each linked entry.
`retained_at_callback_bytes` lists only entries that can reach external
code, including the bytes retained by intermediate dispatch functions.
`selected_task_paths` gives the depth and budget after reserves for each
checked Rust caller path. No unlisted caller inherits these bounds.

To check a local build with Python alone, set `bundle` to its artifact
directory. This checks the ELF hash, every graph equation, callback
classification, root peak, reserve minimum and reported task margin.

```sh
python tools/check_firmware_stacks.py "$bundle/micropython.elf" \
    --verify-receipt "$bundle/stack-checks/result.json"
python tools/check_firmware_stacks.py --recovery "$bundle/recovery.elf" \
    --verify-receipt "$bundle/stack-checks/recovery/result.json"
```

This assumes an authentic report. To verify the graph against actual
instructions, use the matching source checkout and SDK. Set `work` to
the absolute build workspace path and run the following in Bash.

```sh
export IDF_TOOLS_PATH="$work/idf-tools"
source "$work/esp-idf/export.sh"
export COFFEE_RUST_ARCHIVE="$work/coffee_uart/libcoffee.a"
python tools/check_firmware_stacks.py "$bundle/micropython.elf" \
    --toolchain-dir "$(dirname "$(command -v xtensa-esp32s3-elf-objdump)")" \
    --output-dir "$work/recheck"
python tools/check_firmware_stacks.py --recovery "$bundle/recovery.elf" \
    --toolchain-dir "$(dirname "$(command -v xtensa-esp32s3-elf-objdump)")" \
    --output-dir "$work/recheck-recovery"
COFFEE_BUILD_WORKSPACE="$work" COFFEE_DIAG_BUILD_PATH="$work/build-coffee-atomic" \
    python -m unittest tools.test_firmware_stacks
```

With a standalone ELF the checker uses the recorded root set. Supply the
matching Rust archive for the independent export coverage check. Changing
the compiler, ROM, linked objects or flags requires repeating the check.

To check the Bluetooth diagnostic variant, reuse the SDK from the standard
build with a fresh output directory. Each build stamps a new commit and
tag, so expect new image hashes. Keep each bundle's own report with its ELF.

```sh
COFFEE_BLE_ATT_RX_DIAG=1 COFFEE_BUILD_NAME=build-coffee-rust-diag \
    COFFEE_BUILD_OUTPUT="$work/artifact-diagnostic" \
    bash tools/build-firmware.sh --reuse "$work"
```

## Why the bound holds

1. [The build gate](../tools/check_firmware_stacks.py) checks that the
   disassembly copy preserves allocated bytes, addresses and unwind data.
   [The Rust checker](../tools/check_rust_stack.py) compares each function's
   Xtensa `entry a1, N` with its compiled unwind frame. It requires contiguous
   decoding and a fixed stack pointer until a windowed return. For newlib
   math functions that contain alignment gaps, decoding restarts at each
   reachable block after a gap. Overlapping instructions fail the check.
   The assembly implementation of `__ieee754_sqrtf` lacks unwind metadata.
   It must decode as a 98-byte leaf with a single 16-byte entry.
   At the end of a hardware loop both repetition and fallthrough are
   possible. The checker invalidates any target not preserved on repetition.
2. Starting immediately after `entry`, follow both sides of each conditional
   branch, including back edges. A branch into the prologue would repeat the
   allocation and is rejected. For a register loaded with literal addresses
   on all incoming paths, take the union of possible destinations. If even
   one path has an unknown value the destination is unknown. Other facts
   survive only when all paths agree. A `call8` or `callx8` invalidates the outgoing register
   window. Unknown instructions, unresolved call targets and escaping jumps
   fail the check. The checker tracks word spills in the private part of a
   frame. It excludes the 16-byte register save area and slots at or beyond
   a materialized local address. Partial writes invalidate the whole word.
   Pressure calls through the start/read fields and the named UART, BLE,
   brew, pump and telemetry dispatch functions are external boundaries.
   Typed dispatch must call the pointer received in the first ABI argument.
   The checker rejects other unresolved targets. The compiler can fold
   equivalent dispatch functions into one symbol.
3. For each leaf, the peak is its frame. For every other function, it is
   its frame plus the largest callee peak. Sibling calls return before the
   next call starts. Removing resolved leaves proves the recurrence by
   induction. A cycle or an unknown callee leaves nodes unresolved and fails
   the build. Loop trip counts and the number of input samples cannot add
   live frames.
4. Compute the maximum depth retained on paths to external dispatch in
   increasing order of internal peak. Each callee has a strictly smaller
   peak than its caller. Start with the dispatcher's frame and add only
   frames of its ancestors. If the internal peak is `P`, the retained
   depth is `R` and every complete callback uses at most `C` bytes,
   `max(P, R + C)` bounds the whole invocation. For entries without
   callbacks, `P` alone suffices.
5. The telemetry checker adds the resulting peaks to the selected caller
   chains. It checks selected callback addresses in the task adapter tables
   and charges both the Rust task prefix and the callee peak when an adapter
   calls back into Rust. For selected native paths it restarts decoding at branch targets
   obscured by alignment padding. A literal call requires a matching
   target address and register, with the call immediately after the load.
   The checker subtracts 336 bytes for port state and alignment and 208 bytes
   for interrupt admission and spill before comparing with the configured
   task reservation. The bounds assume the pinned windowed ABI, valid C
   arguments and stack slots, no asynchronous reentry on that task stack,
   and that the stated port and interrupt reserves suffice.

The ROM summary is specific to the SHA-256 checked against the installed
ESP32-S3 rev0 ROM ELF. Each veneer loads an address and jumps without another
frame. The gate checks every veneer destination and entry size in
[`ROM_LEAVES`](../tools/check_rust_stack.py), including the arithmetic
and conversion helpers. Starting at the body, the gate follows all reachable
branches including auxiliary blocks before the entry. It rejects nested
calls, additional frames, stack pointer changes and jumps outside the
checked window. To inspect the division routine,
run `xtensa-esp32s3-elf-objdump -d --start-address=0x40056124 --stop-address=0x4005617d "$ESP_ROM_ELF_DIR/esp32s3_rev0_rom.elf"`.
For memcpy also inspect the unaligned helper starting at 0x40056f05, reached
by branch within the same frame.

| Routine | Veneer | Body | Frame |
| --- | --- | --- | ---: |
| memset | 0x400011e8 | 0x400570c8 | 16 B |
| memcpy | 0x400011f4 | 0x40056f44 | 16 B |
| memmove | 0x40001200 | 0x4005703c | 32 B |
| memcmp | 0x4000120c | 0x40056eb0 | 32 B |
| __divsf3 | 0x40002274 | 0x40056124 | 16 B |
| __udivdi3 | 0x40002544 | 0x400568fc | 32 B |
| __umoddi3 | 0x40002574 | 0x40056b6c | 32 B |

## Linked images

These builds use the ESP-IDF 5.5.5 pin and include upstream through
`b992e86366c965ee872e5d42815d8cfc11236341`. They share the ownership
rules in [Machine runtime ownership](rust-ownership.md).

| Main image | Linked entries | Functions | Closed entries | Entries reaching callbacks | Selected task paths |
| --- | ---: | ---: | ---: | ---: | ---: |
| Standard | 204 | 350 | 181 | 23 | 64 |
| Bluetooth diagnostics | 214 | 360 | 189 | 25 | 66 |

Both main images have an internal peak of **880 bytes**. This suffices at
a closed Rust entry under the assumptions above. The deepest path is the
cleaning handoff. Its 592-byte frame is live across service claim (128),
prime release (32), the off queue (32), a bounded copy (64) and iterator
setup (32). The build fails if any linked Rust entry exceeds 880 bytes
internally. The smallest margin on the selected caller paths after reserves
is **640 bytes**, through UART capture.

Each recovery image links only the shared Rust OTA planner. Its maximum
is **208 bytes** with no external callback. A separate receipt checks this
graph against each recovery ELF. The bootloader, recovery entry, C executor,
flash operations and retry paths require their own caller and driver bounds.

### Standard

Firmware `20261215165844` uses commit `da1e3a6805bee7d1fd4704d54d3170fd76b31bcd`.

| File | SHA-256 |
| --- | --- |
| `micropython.elf` | `c3720fa74b03c9fc5a0adce3dbd93b8a07567301447d421309b63a639e139d98` |
| `stack-checks/result.json` | `0b8c256a1d2622e5d5e11254be55324067a0fd0add3de1aa5c0f7bbe8836bede` |
| `recovery.elf` | `239f6d8315c659b168385570e05d482d47c59c42097abb8f3ebf876cc1b59167` |
| `stack-checks/recovery/result.json` | `a57faa67577448c8d0a3a8ab44e8694a5a8291166d8e2fd4f995cd768d68809f` |

### Bluetooth diagnostics

Firmware `20261215165620` uses commit `5d156ce55d30f110ca0dc9128eac761c2928d869`.

| File | SHA-256 |
| --- | --- |
| `micropython.elf` | `204ac9c4d5dfb943d9afd52caf465fe9265f7389125daa0976ab9271707035e1` |
| `stack-checks/result.json` | `5cc2081cb6d7f53996dc9a0c9a662ed7711ed0ddb38ae4fe1c5288b86b87417c` |
| `recovery.elf` | `a3ebb8633c36ffe478db79f33732fb10a164d6d8db03702620160fa511ca5406` |
| `stack-checks/recovery/result.json` | `f6c7f612fc3e6d45e98aaf095059ba8b12423f3aedbb8664b751836a5e690e88` |

## Selected main task paths

Each number includes the Rust entry peak for the listed call chain. When a
Rust task calls back into native code, the checker charges the task prefix
while bounding the nested path. For example, the brew PID path uses a
112-byte task prefix, 368-byte cycle and 112-byte PID subtree.

| Path | Standard | Bluetooth diagnostics | Available after reserves |
| --- | ---: | ---: | ---: |
| Hardware profile decoding | 560 B | 560 B | 15,840 B |
| UART ownership admission at boot | 272 B | 272 B | 15,840 B |
| UART control byte and injection | 1,936 B | 1,936 B | 4,576 B |
| UART control service and completion | 2,400 B | 2,400 B | 4,576 B |
| UART forwarding before callbacks | 3,136 B | 3,136 B | 4,576 B |
| UART transmit reauthorization | 3,664 B | 3,664 B | 4,576 B |
| UART forwarding through capture | 3,936 B | 3,936 B | 4,576 B |
| UART supervisor before callbacks | 320 B | 320 B | 3,552 B |
| Storage capture and JSONL encoding | 1,232 B | 1,232 B | 7,648 B |
| Storage queue and retry schedule | 160 B | 160 B | 7,648 B |
| Storage thermal fit through libm | 720 B | 720 B | 7,648 B |
| Brew cleaning handoff | 1,472 B | 1,472 B | 3,552 B |
| Brew thermal update | 960 B | 960 B | 3,552 B |
| Brew PID step | 592 B | 592 B | 3,552 B |
| Steam PID | 560 B | 560 B | 3,552 B |
| Preheat PID | 608 B | 608 B | 3,552 B |
| Brew output-stop prediction | 688 B | 688 B | 3,552 B |
| Output-stop command | 656 B | 656 B | 3,552 B |
| Brew preinfusion | 1,680 B | 1,680 B | 3,552 B |
| Brew candidate observation check | 1,216 B | 1,216 B | 3,552 B |
| Brew flow tracking and pressure limit | 2,416 B | 2,416 B | 3,552 B |
| Brew flow learning QR update | 2,272 B | 2,272 B | 3,552 B |
| Brew stage transition | 2,192 B | 2,192 B | 3,552 B |
| Brew pressure forecast | 1,712 B | 1,712 B | 3,552 B |
| Brew shadow pressure calculation | 1,984 B | 1,984 B | 3,552 B |
| BLE discovery before callbacks | 992 B | 1,008 B | 3,552 B |
| BLE command probe before callbacks | — | 928 B | 3,552 B |
| BLE sample processing | 896 B | 912 B | 3,552 B |
| BLE timer transitions | 1,312 B | 1,344 B | 3,552 B |
| BLE timer write decisions | 1,040 B | 1,056 B | 3,552 B |
| Telemetry heater observation | 880 B | 880 B | 3,552 B |
| Telemetry timer phase and queue handoff | 2,288 B | 2,288 B | 3,552 B |
| Telemetry machine input checks | 640 B | 640 B | 3,552 B |
| Display power and presentation decisions | 880 B | 880 B | 3,552 B |
| Pump startup safety checks | 1,280 B | 1,280 B | 2,528 B |
| Pump pressure before external I/O | 1,328 B | 1,328 B | 2,528 B |

## External call requirements

The checker verifies the compiled boot task reservation of 16,384 bytes.
LittleFS reads and hashing are separate paths. The following limits apply
to the **entire synchronous callback subtree**, including reentry. UART
transmit is charged at the maximum forwarding depth. The discovery check
verifies the linked GATT table and the manager's reference to it. Later
GAP or discovery events on the host task require their own caller bounds.

| Subtree | Standard limit | Bluetooth diagnostic limit |
| --- | ---: | ---: |
| Boot reservation | 15,680 B | 15,680 B |
| UART transmit | 1,440 B | 1,440 B |
| UART supervisor | 3,232 B | 3,232 B |
| BLE GATT | 2,560 B | 2,544 B |
| Pressure I²C transmit | 1,248 B | 1,248 B |
| Pressure I²C receive | 1,264 B | 1,264 B |

For pressure I/O, the 3,072-byte pump task has 2,528 bytes after reserves.
The checker charges 992 bytes for the Rust task prefix, native worker
and pressure wrapper. Sampling retains another 64 bytes and acquisition retains 176
bytes during the driver call. The transmit adapter uses 48 bytes and the
receive adapter 32. The gate checks both driver entry frames fit. The
complete driver subtrees remain unproved. Neither callback may reenter
acquisition.

## What remains unproved

The selected paths do not bound every callback of the brew, pump or
telemetry workers. A path through another native operation, a different
caller or asynchronous reentry needs separate analysis. The check cannot
certify arbitrary workspace programs, FreeRTOS and SDK internals, the
entire recovery image or physical machine behavior. Host tests and stack
watermarks alone cannot prove absence of overflows.
