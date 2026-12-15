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
`selected_task_paths` gives the depth and budget after reserves for each
checked Rust caller path. No unlisted caller inherits these bounds.
These limits are assumptions for the listed paths. To repeat with the
original build workspace and its source checkout, set `work` to the absolute
workspace path and run the following in Bash.

```sh
export IDF_TOOLS_PATH="$work/idf-tools"
source "$work/esp-idf/export.sh"
export COFFEE_RUST_ARCHIVE="$work/coffee_uart/libcoffee.a"
python tools/check_firmware_stacks.py "$work/build-coffee-atomic/micropython.elf" \
    --toolchain-dir "$(dirname "$(command -v xtensa-esp32s3-elf-objdump)")" \
    --output-dir "$work/recheck"
python -m unittest tools.test_firmware_stacks
```

With a standalone ELF the checker uses the recorded root set. Supply the
matching Rust archive for the independent export coverage check. Changing
the compiler, ROM, linked objects or flags requires repeating the check.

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
4. The telemetry checker adds the resulting peaks to the selected caller
   chains. It subtracts 336 bytes for port state and alignment and 208 bytes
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

In main image `20261215121849` the PID step used 96 bytes plus a 16-byte
division helper. Including the 48-byte task and 320-byte cycle gives
480 bytes against 3,552 available. The output-stop prediction uses
592 bytes through the cycle and 608 through command processing. Those
are bounds for the specified paths. Other branches need separate checks.

The pressure acquisition entry uses 224 bytes. Its internal peak is
288 bytes including nested helpers. During synchronous I/O the caller
retains 592 + 208 + 224 bytes and the start or read adapter adds 48 or 32
bytes. With a 3,072-byte pump task and the same reserves, the entire
transmit subtree must fit in 1,456 bytes and the receive subtree in 1,472.
These are **requirements on ESP-IDF**. The driver subtrees remain unproven.
The callbacks must not reenter acquisition. The checker verifies the driver
entry frames fit and reports the remaining proof obligations explicitly.

The gate covers 164 linked Rust entry points and 268 functions including
the iterator helpers pulled in from core and reachable newlib math helpers.
The largest internal peak is
880 bytes in the cleaning handoff. Thus 880
available bytes at the Rust boundary suffice for the Rust frames and
listed ROM helpers, conditional on the assumptions above. This number
excludes the stack used by external callbacks and the task reserves.

| Checked path | Upper bound | Available after reserves |
| --- | ---: | ---: |
| UART worker, control byte processing and injection | 1,888 B | 4,576 B |
| UART worker, control service and completion | 2,400 B | 4,576 B |
| UART worker, forwarding including queued service and final flush before callbacks | 3,136 B | 4,576 B |
| Same paths through transmit reauthorization | 3,632 B | 4,576 B |
| Same paths through finish, capture and ring push | 3,936 B | 4,576 B |
| UART supervisor, startup and cleanup before callbacks | 320 B | 3,552 B |
| Storage task through batch capture and JSONL encoding | 1,200 B | 7,648 B |
| Storage through thermal fit, including libm error handling | 688 B | 7,648 B |
| Brew task through cleaning handoff | 1,360 B | 3,552 B |
| Brew task through pump tracking and pressure limit | 2,000 B | 3,552 B |
| Brew task through the 21-delay QR update | 1,920 B | 3,552 B |
| Brew task through a timed stage transition | 1,536 B | 3,552 B |
| BLE manager through discovery before GATT callbacks | 992 B | 3,552 B |
| BLE manager through sample processing | 960 B | 3,552 B |
| BLE manager through timer transitions | 1,152 B | 3,552 B |
| BLE manager through timer write decisions | 960 B | 3,552 B |
| Telemetry through timer phase observation and queue handoff | 2,224 B | 3,552 B |

For those paths a complete synchronous transmit callback, including any
nested calls back into Rust, must fit in 1,440 bytes. A supervisor callback
must fit in 3,232 bytes. The capture row covers one such nested path.
Other driver calls, telemetry branches, and alternative callers require
their own bounds. The table deliberately charges each transmit callback
the maximum internal forwarding depth even if it runs higher in the chain.

For discovery the checker verifies the linked GATT operations table and
the manager reference to it. Each complete synchronous callback, including
NimBLE and any reentry, must fit in 2,560 bytes. A later GAP or discovery
event on the host task needs its own caller bound.

The check cannot certify arbitrary workspace programs, FreeRTOS or SDK
internals, other native paths, recovery firmware, or hardware behavior.
No blanket claim of stack safety follows from passing host tests or from
a device stack watermark.
