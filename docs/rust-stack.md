# Rust firmware stack bounds

The Rust code runs synchronously on the existing FreeRTOS owners. A bound on
the Rust code answers how much space a caller must have left at entry. A
whole-task guarantee also requires bounds on all callers, other branches,
external callbacks, system code, and interrupt context.

## Reproduce the result

Run the [firmware build](firmware-build.md). The build fails if the set of
linked Coffee Rust exports differs from the checked set. The normal
`artifact/stack-checks/check_telemetry_stack.log` records each function's
frame, peak and callees, and the task path arithmetic. `result.json` binds
the checks to the SHA-256 of the original main ELF. The `rust` object records
the graph by instruction address, frame and internal peak sizes, ROM leaves,
the archive hash when supplied, and the required external subtree limits.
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
```

This assumes an authentic report. To verify the graph against actual
instructions, use the matching source checkout and SDK. Set `work` to
the absolute build workspace path and run the following in Bash.

```sh
export IDF_TOOLS_PATH="$work/idf-tools"
source "$work/esp-idf/export.sh"
export COFFEE_RUST_ARCHIVE="$work/coffee_uart/libcoffee.a"
python tools/check_firmware_stacks.py "$work/build-coffee-atomic/micropython.elf" \
    --toolchain-dir "$(dirname "$(command -v xtensa-esp32s3-elf-objdump)")" \
    --output-dir "$work/recheck"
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
   Pressure calls through the start/read fields and typed UART and BLE dispatch
   through the first ABI argument are external boundaries. The checker
   rejects any other unresolved dispatch. The compiler can fold equivalent
   dispatch functions together, including install, join and write.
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
   chains. For transport calls it restarts decoding at branch targets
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

## Scope of the evidence

Both builds use the ESP-IDF 5.5.5 pin and the pressure diagnostics from
upstream commit `b992e86366c965ee872e5d42815d8cfc11236341`.

For main image `20261215132300` (commit `65b9c0857e47aa2941995a00a2b5962b4e9cbc94`),
the ELF SHA-256 is `97c1ec6de284cadac6fb0dbd3d0c0ff7ba67bad9a683e81794172afb36a51eb3`.
The SHA-256 of `result.json` is
`dda48c66052a2c0fe175c358c4432c8f05fd0266e289e32f8627d664d73ed76b`.
The gate covers 61 task paths in this image. The smallest margin after
reserves is 640 bytes on UART capture. The following table lists a subset.
The PID step uses 96 bytes plus a 16-byte division helper. Including
the 48-byte task and 368-byte cycle gives 528 bytes against 3,552 available.
The output-stop prediction uses 624 bytes through the cycle and 592
through command processing. Other branches need separate checks.

The pressure acquisition entry uses 176 bytes. Its internal peak is
272 bytes including nested helpers. During synchronous I/O the pump task,
pressure wrapper and acquisition entry retain 624 + 240 + 176 bytes.
The start and read adapters add 48 and 32 bytes respectively. With a
3,072-byte pump task and the same reserves, the entire transmit subtree
must fit in 1,440 bytes and the receive subtree in 1,456.
These are **requirements on ESP-IDF**. The driver subtrees remain unproven.
The callbacks must not reenter acquisition. The checker verifies the driver
entry frames fit and reports the remaining proof obligations explicitly.

The gate covers 193 linked Rust entry points, 315 functions including
core and newlib math helpers, and 29 ROM veneers. Of these entries, 178
have no path to a callback. For those 178, **880 available bytes at
entry suffice** under the assumptions above. The other 15 need an
additional callback bound. The build rejects any entry that exceeds
880 bytes internally. The deepest path is the cleaning handoff, which
holds 592 bytes and invokes service claim (128), prime release (32),
the off queue (32), a bounded copy (64) and iterator setup (32).
These sum to 880 bytes before task and interrupt reserves.

| Checked path | Upper bound | Available after reserves |
| --- | ---: | ---: |
| Cold boot through hardware profile decoding | 544 B | 15,840 B |
| Cold boot through UART ownership admission | 272 B | 15,840 B |
| UART worker, control byte processing and injection | 1,888 B | 4,576 B |
| UART worker, control service and completion | 2,400 B | 4,576 B |
| UART worker, forwarding including queued service and final flush before callbacks | 3,136 B | 4,576 B |
| Same paths through transmit reauthorization | 3,632 B | 4,576 B |
| Same paths through finish, capture and ring push | 3,936 B | 4,576 B |
| UART supervisor, startup and cleanup before callbacks | 320 B | 3,552 B |
| Storage task through batch capture and JSONL encoding | 1,200 B | 7,648 B |
| Storage through thermal fit, including libm error handling | 688 B | 7,648 B |
| Brew task through cleaning handoff | 1,408 B | 3,552 B |
| Brew task through thermal update or projection | 896 B | 3,552 B |
| Brew task through steam PID | 496 B | 3,552 B |
| Brew task through preheat PID | 544 B | 3,552 B |
| Brew task through preinfusion | 1,264 B | 3,552 B |
| Brew task through pump tracking and pressure limit | 2,000 B | 3,552 B |
| Brew task through the 21-delay QR update | 1,920 B | 3,552 B |
| Brew task through a timed stage transition | 1,776 B | 3,552 B |
| Brew task through pressure forecasting | 1,296 B | 3,552 B |
| Brew task through the shadow pressure calculation | 1,568 B | 3,552 B |
| BLE manager through discovery before GATT callbacks | 992 B | 3,552 B |
| BLE manager through sample processing | 960 B | 3,552 B |
| BLE manager through timer transitions | 1,152 B | 3,552 B |
| BLE manager through timer write decisions | 960 B | 3,552 B |
| Telemetry through timer phase observation and queue handoff | 2,240 B | 3,552 B |
| Telemetry through machine input checks | 592 B | 3,552 B |
| Pump through startup safety checks | 1,136 B | 2,528 B |
| Pump through pressure calculation before external I/O | 1,136 B | 2,528 B |

For boot the gate verifies the task entry and 16,384-byte reservation
in the compiled call from `app_main` to `xTaskCreatePinnedToCore`. Decoding
the hardware file has a fixed call depth even on invalid input. The reader
uses at most 384 bytes, with another 160 bytes in its callers. LittleFS
reads and hashing are separate paths. Complete reservation callbacks on
this task must fit in 15,680 bytes.

On the UART worker a complete synchronous transmit callback, including any
nested calls back into Rust, must fit in 1,440 bytes. A supervisor callback
must fit in 3,232 bytes. The capture row covers one such nested path.
Other driver calls, telemetry branches, and alternative callers require
their own bounds. The table deliberately charges each transmit callback
the maximum internal forwarding depth even if it runs higher in the chain.

For discovery the checker verifies the linked GATT operations table and
the manager reference to it. Each complete synchronous callback, including
NimBLE and any reentry, must fit in 2,560 bytes. A later GAP or discovery
event on the host task needs its own caller bound.

## Bluetooth diagnostic build

The same checker ran on `20261215132022` (commit
`a2d96e42258dd2f7d4dcac0e6d258d2ec614f639`, main ELF SHA-256
`1ca6de6c938f5f5920cbcd4d7d624bc75370d1f9cdb4a41c9d199ac165669cbf`).
With `COFFEE_BLE_ATT_RX_DIAG=1`, 203 Rust entries and 325 functions
were linked. Of the 203 entries, 186 have no path to a callback and
17 require a bound on external code. The internal peak remained 880
bytes. The diagnostic BLE manager uses 1,008 bytes before discovery
callbacks, leaving 2,544 bytes per complete GATT callback. The command
probe uses at most 928 bytes before callbacks. The build checks 63
task paths, including both Bluetooth probe paths. The SHA-256 of
`result.json` is
`eb5a61aa6b5dab0ffb631d1044e0105625417afaee32816a2c070c7ca4d82fd6`.
Both builds had a minimum reported margin of 640 bytes through UART capture.

## What remains unproved

The check cannot certify arbitrary workspace programs, FreeRTOS or SDK
internals, other native paths, recovery firmware, or hardware behavior.
No blanket claim of stack safety follows from passing host tests or from
a device stack watermark.
