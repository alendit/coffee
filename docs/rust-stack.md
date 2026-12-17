# Linked stack bounds for CoreS3

**Scope.** The standard and Bluetooth diagnostic images have the same
bounds for eight Rust task entries, the M5 speaker task and the recovery
path from `app_main`. The two UART directions run separate instances of
the same task entry. Bounds apply to synchronous execution under the
[assumptions below](#assumptions-and-exclusions).

**Three tasks have conditional bounds.** Storage reaches 31 open library
entries. The receiver reaches two socket entries. The watchdog shares
two of the storage entries, with different limits. The checker verifies
each incoming path and entry frame. The descendants still need upper
bounds before these paths can establish freedom from stack overflow.

## Task budgets in bytes

| Fully traced entry | Allocation | Available | Standard peak | Diagnostic peak | Margin |
| --- | ---: | ---: | ---: | ---: | ---: |
| UART worker, each direction | 5,120 | 4,560 | 2,960 | 2,960 | 1,600 |
| UART supervisor | 4,096 | 3,536 | 1,392 | 1,392 | 2,144 |
| Brew | 4,096 | 3,536 | 1,872 | 1,872 | 1,664 |
| Pump | 3,584 | 3,024 | 2,416 | 2,416 | 608 |
| Telemetry | 4,096 | 3,536 | 2,720 | 2,720 | 816 |
| Scale manager | 4,096 | 3,536 | 3,088 | 3,088 | 448 |
| Touch | 3,072 | 2,512 | 1,552 | 1,552 | 960 |
| Display | 4,096 | 3,536 | 2,928 | 2,928 | 608 |
| M5 speaker mixer | 3,072 | 2,512 | 1,824 | 1,824 | 688 |
| Recovery `app_main` | 8,704 | 6,016 | 4,544 | 4,544 | 1,472 |

The [port check](../tools/check_telemetry_stack.py) reserves 352 bytes
for the 316-byte coprocessor save area rounded to 320, up to 16 for
alignment and 16 for the four canary words. Interrupt admission has a
separate 192-byte frame and 16-byte spill. The linked main image enters
tasks directly and has empty static thread-local data and BSS. Recovery
also charges 32 bytes for `vPortTaskWrapper`, 48 for `main_task` and an
extra 2,048 bytes of headroom. These are static upper bounds on modeled
paths, independent of any observed high-water mark.

The previous 2,304-byte mixer allocation left 1,744 usable bytes, 80 too
few for the traced path. The [M5 patch](../firmware/native_transport/m5unified-cores3.patch)
fixes the audio buffer length at 256, rejects incompatible configuration
before hardware startup and uses 3,072 bytes in both task creation paths.
The pump allocation also increased by 512 bytes.

## Conditional task budgets in bytes

| Entry | Allocation | Available | Peak through checked frames | Limits still needed |
| --- | ---: | ---: | ---: | --- |
| Storage | 8,192 | 5,584 | 4,432 | [31 library calls](#storage-obligations) |
| Upload receiver | 4,096 | 3,536 | 656 | `lwip_recv` and `select` each at most 3,392 |
| Pending-image watchdog | 3,072 | 2,512 | 1,328 | `esp_log` at most 2,192 and `esp_restart` at most 2,384 |

Both variants have these limits. A limit includes the callee and its entire
subtree. For example, 320 bytes are live before the watchdog enters
`esp_log`. Its own budget requires the logger to fit in `2512 - 320`
bytes even though the storage caller has more room. The verifier derives
these costs separately from the receiver, watchdog and storage task
creation sites. It rejects a socket call on the storage stack or any
conditional entry reached from a fully traced task.

## Storage obligations

The storage path now uses bounded Rust [decimal conversion](../firmware/rust/display/number.rs)
and [capture JSON formatting](../firmware/rust/transport/capture/json.rs).
SQLite errors are copied directly from the connection before the next
operation. A busy close is retried with the connection still owned.
The application no longer calls `_svfprintf_r`, `strftime`, `sqlite3_free` or
`sqlite3_close_v2` on this path. The remaining SQLite calls can still
invoke internal formatters, allocators and VFS callbacks.

The storage owner explicitly initializes the engine before opening a file.
The [SQLite wrapper](../firmware/native_transport/coffee_sqlite3.c) omits
automatic initialization so registering the VFS inside `sqlite3_os_init`
cannot reenter initialization. The linked `sqlite3_vfs_register` subtree
is 64 bytes. The selected SQL checks follow statement preparation, step
and transaction execution across the Rust adapter and charge the frames
retained when the driver is called.

The storage task has 8,192 bytes. After the same 560 bytes and an extra
2,048 bytes of headroom, 5,584 bytes remain. Three checks answer different
questions.

1. The [storage driver walk](../tools/check_storage_drivers.py) traces 28
   synchronous operations on the supported FAT, SD, SPI, SHA, partition
   and NVS paths. Each must fit a 3,072-byte ceiling. The largest is
   `stat` at 2,288 bytes. Reads and writes through `fread` and `fwrite`
   need 2,064 and 2,032 bytes respectively. These peaks include descendants.
2. The [startup and OTA checks](../tools/check_storage_startup_stack.py)
   retain the 224-byte Rust owner, add the selected compiled caller frames
   and charge the full ceiling for the relevant I/O. The largest guarded
   path is activation backup verification at 5,104 bytes. The selected SQL
   chains include parser, preparation, event, loss and cleanup frames.
   They cannot bound every SQLite execution.
3. The joined task graph checks the two OTA operation tables and all 17
   admission switch destinations. It reaches 4,432 bytes when open calls
   stop at their first frame. For every open entry `e`, compute the largest
   sum `L(e)` of live frames **before** entering it over every incoming
   path. The entire invocation, including its own frame, all descendants,
   callbacks and reentry, must use at most `5584 - L(e)` bytes. The verifier
   rejects a missing boundary, an oversized first frame or a boundary that
   leaks into any fully traced root.

| Open entry | Live before call | Required upper limit for whole invocation |
| --- | ---: | ---: |
| `esp_log` | 2,064 | 3,520 |
| `sqlite3_errmsg` | 1,824 | 3,760 |
| `sqlite3_close`, `sqlite3_finalize`, `sqlite3_shutdown` | 1,792 | 3,792 |
| `sqlite3_prepare_v2` | 1,616 | 3,968 |
| `sqlite3_column_int64`, `sqlite3_column_text`, `sqlite3_step` | 1,568 | 4,016 |
| `sqlite3_exec` | 1,536 | 4,048 |
| `sqlite3_bind_text` | 1,440 | 4,144 |
| `sqlite3_bind_int`, `sqlite3_bind_int64` | 1,408 | 4,176 |
| `sqlite3_column_double`, `sqlite3_column_int` | 1,248 | 4,336 |
| `vTaskDeleteWithCaps` | 1,200 | 4,384 |
| `sqlite3_clear_bindings`, `sqlite3_column_bytes`, `sqlite3_reset` | 1,184 | 4,400 |
| `esp_restart`, `sqlite3_column_type` | 1,152 | 4,432 |
| `sqlite3_bind_blob` | 1,104 | 4,480 |
| `sqlite3_table_column_metadata` | 1,072 | 4,512 |
| `sqlite3_column_blob` | 1,040 | 4,544 |
| `sqlite3_bind_double`, `sqlite3_bind_null` | 992 | 4,592 |
| `sqlite3_config`, `sqlite3_db_config`, `sqlite3_initialize`, `sqlite3_open_v2` | 864 | 4,720 |
| `sqlite3_extended_errcode` | 448 | 5,136 |

The receipt gives the limits in `rust.required_external_subtree_limits_bytes`,
`rust.required_receiver_subtree_limits_bytes` and `rust.required_watch_subtree_limits_bytes`.
The 28 SQLite calls need bounds for reachable queries, schema limits,
callbacks and nested VFS calls. Other open paths include the active logger
and formatters, restart hooks, socket dispatch, packet-buffer cleanup and
deleting the receiver. An lwIP pthread semaphore destructor can run during
deletion even when the ELF has no static thread-local data.

Extending the walk into these library calls exposes unresolved transfers,
including the opcode dispatch in `sqlite3_step`. Establishing a bound
requires checking the possible targets and their descendants, including
any reentry. A successful replay gives no such bound.

## How to check the argument

1. [The build gate](../tools/check_firmware_stacks.py) removes `.xt.prop`
   only from a temporary copy. It compares all allocated sections and
   `.debug_frame` with the supplied ELF. The [Rust pass](../tools/check_rust_stack.py)
   compares the linked exports against the archive and required root set.
   It checks the pinned ROM digest and follows the veneers to their bodies.
2. The decoder compares Xtensa `entry` sizes with unwind data. Assembly and
   vendor routines without that data require separate recognition. It
   follows both sides of branches, loop back edges and fallthrough, tracks
   register windows and private spills, and rejects unresolved transfers.
   At a join, a register can describe a set of possible targets only if
   every incoming path supplies a known set. A jump back into a frame
   allocation is unsafe. Dynamic scratch requires an explicit bound,
   including the I²C command area and a row of up to 320 RGB565 pixels.
3. In a graph of positive frames, set `peak(f) = frame(f) + max(peak(g))`
   over every callee `g`, taking zero for the empty maximum. Induction
   from the leaves bounds the deepest live chain. Every edge strictly
   decreases the resulting peak. A recursive cycle cannot satisfy the
   equations. Repeated iterations and sibling calls reuse stack after
   return. A callback runs while its ancestors are still live.
4. The [platform pass](../tools/check_platform_stack.py) checks task
   creation arguments, joins dispatchers to their linked adapters and
   includes calls back into Rust. It checks addresses, frames and edges
   shared between the graphs. A closed Rust entry contributes its full
   verified peak. The separate Rust-only peak for an entry with callbacks
   excludes the external code. The receipt gives the live prefix in
   `retained_at_callback_bytes`. The joined walk charges the actual
   children on their respective paths.
5. The [recovery pass](../tools/check_recovery_stack.py) starts at
   `app_main` and includes the recovery executor, console, flash, FAT,
   SD, DMA, NVS and restart paths. It requires a reachable graph with
   no external subtree allowance. The 11 Rust entries have a 224-byte
   maximum in 23 functions. The full recovery graph has 1,356 functions.

| Main image | Rust entries | Rust graph functions | Closed entries | With callbacks | Platform graph functions | Checked paths |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Standard | 254 | 635 | 208 | 46 | 2,956 | 64 |
| Bluetooth diagnostics | 261 | 642 | 215 | 46 | 2,976 | 64 |

The graphs overlap. The reusable Rust entry limit is 880 bytes. The cleaning
handoff and display scheduler reach that limit. The complete brew task has a separate
1,952-byte limit checked both internally and after the platform join.
Its peak is 1,872 bytes. The standalone cycle frame has its own 1,024-byte
ceiling.

## Assumptions and exclusions

- The target is the pinned CoreS3 ESP32-S3 build, ESP-IDF 5.5.5, windowed
  ABI and matching rev0 ROM. The analysis assumes valid initialized
  objects, [exclusive borrows](rust-ownership.md), the configured task
  identities, intact callback tables, and no unmodeled asynchronous
  reentry on a task stack. It relies on the port's interrupt stack switch.
- The display uses the board's M5 panel, private sprite and built-in fonts.
  The radio startup and display Wi-Fi calls run outside the Wi-Fi task.
  The synchronous queue handoff ends where another task takes over.
  The modeled cleanup paths for the controller and display use standard
  streams and install no additional task-local destructors.
- Storage uses the mounted `/sd` FAT volume with the checked VFS and
  stream callbacks. No foreign streams participate in the modeled flush
  paths. The RTC setup restores the initial environment before workers
  run. The workspace must not install a different timezone, logger,
  driver or callback configuration on the traced paths.
- The [build configuration](../firmware/native_transport/micropython.cmake)
  limits formatted logging in selected driver translation units. Error
  returns still reach callers. Worker startup diagnostics are deferred to
  the startup writer. A reset before the write can lose a recent marker.
- The proof excludes bootloader and pre-entry execution, independent
  interrupt stacks, the MicroPython VM, user workspace code, the NimBLE
  host and asynchronous SDK workers. Only listed caller paths inherit a bound. It cannot rule
  out invalid pointers, memory corruption or the historical I²C panic.

## Reproduction

Run a [firmware build](firmware-build.md) from a clean task branch.
For the diagnostic variant set the following variables on a fresh build.
Each invocation commits and tags a new version. Save each bundle and
its matching Rust archive before reusing the workspace.

```sh
COFFEE_BLE_ATT_RX_DIAG=1 COFFEE_BUILD_NAME=build-coffee-rust-diag \
    COFFEE_BUILD_OUTPUT="$work/artifact-diagnostic" \
    bash tools/build-firmware.sh --reuse "$work"
```

Set `bundle` to an absolute artifact directory. With Python alone,
check each ELF hash, public Rust and storage entry addresses, linked
Xtensa frame sizes, graph equations, reachability, reserves, callback
classification and conditional limits. The checker reads the three bytes
of each linked windowed `ENTRY a1` instruction at its recorded address.
A consistent reduction in both a recorded frame and its peak still fails
when the instruction disagrees. ROM bodies and indirect targets require
the full disassembly pass.

```sh
python3 tools/check_firmware_stacks.py "$bundle/micropython.elf" \
    --verify-receipt "$bundle/stack-checks/result.json"
python3 tools/check_firmware_stacks.py --recovery "$bundle/recovery.elf" \
    --verify-receipt "$bundle/stack-checks/recovery/result.json"
```

Receipt verification assumes authentic inputs. To reconstruct the edges
from instructions, use the matching source checkout, archive and pinned
SDK. Set `work` to the absolute workspace path. Run in Bash before
reusing that workspace. Select `build-coffee-rust-diag` as `build` for the
diagnostic variant. The unit tests expect the current workspace receipt.

```sh
export IDF_TOOLS_PATH="${COFFEE_IDF_TOOLS_PATH:-$work/idf-tools}"
source "$work/esp-idf/export.sh"
export COFFEE_RUST_ARCHIVE="$work/coffee_uart/libcoffee.a"
toolchain=$(dirname "$(command -v xtensa-esp32s3-elf-objdump)")
python3 tools/check_firmware_stacks.py "$bundle/micropython.elf" \
    --toolchain-dir "$toolchain" --output-dir "$work/recheck"
python3 tools/check_firmware_stacks.py --recovery "$bundle/recovery.elf" \
    --toolchain-dir "$toolchain" --output-dir "$work/recheck-recovery"
cmp "$work/recheck/result.json" "$bundle/stack-checks/result.json"
cmp "$work/recheck-recovery/result.json" "$bundle/stack-checks/recovery/result.json"
COFFEE_BUILD_WORKSPACE="$work" COFFEE_BUILD_OUTPUT="$bundle" \
    COFFEE_DIAG_BUILD_PATH="$work/${build:-build-coffee-atomic}" \
    python3 -m unittest tools.test_firmware_stacks \
    tools.test_storage_startup_stack tools.test_telemetry_stack
```

## Verified image identities

Both builds include upstream through
`b992e86366c965ee872e5d42815d8cfc11236341`. They differ in version stamp
and diagnostic configuration. Changes to firmware sources, compiler
flags, toolchain or ROM require fresh evidence.

### Standard

Firmware `20261217212020` was built from `a2847032b7d1b05227b7653c2aff3b6088a3d826`.

| File | SHA-256 |
| --- | --- |
| `micropython.elf` | `829f8d6da31680c5fbfbbc5285c7476f246ba851eb10010ad10973d36819b18c` |
| `stack-checks/result.json` | `5a3103cf718fd1003419f89568630862826882d19393c91b6704ef4de31846ba` |
| `recovery.elf` | `cc306d131ca07a30bec140090c9370c4eab9036c5d29892dea9737dd5eeedadb` |
| `stack-checks/recovery/result.json` | `aa6871425d8aa52973a86afe3ec65213480862600dada4a8550bf15247947c29` |

### Bluetooth diagnostics

Firmware `20261217211709` was built from `0fcfda3278d0a35556b810cdd9eb048b0d782fee`.

| File | SHA-256 |
| --- | --- |
| `micropython.elf` | `17dc922a377c36bb38e958bf10596b31f733b43f52a3864a61693cb79b522791` |
| `stack-checks/result.json` | `f3ccc5be30ab257dd898f7c815a3c3e8f7167e2da98507b6e6c0e9404599dcf8` |
| `recovery.elf` | `28177896882579c9199a6f8e370a9af5a5a5f7f7bfa4745e68ef2d38bf0892b3` |
| `stack-checks/recovery/result.json` | `418906d73276111eb3d7f7253671a583c94191318df4a24c6f630cc121edb6bb` |
