# Linked stack bounds for CoreS3

**Scope.** The standard and Bluetooth diagnostic images have linked
bounds for eight Rust task entries, the M5 speaker task and the recovery
path from `app_main`. The two UART directions run separate instances of
the same task entry. Bounds apply to synchronous execution under the
[assumptions below](#assumptions-and-exclusions).

**Three of the eleven Rust tasks have conditional bounds.** Storage
still depends on eight SQLite entries and `vprintf`. The receiver depends
on `lwip_recv` and `lwip_select`. The watchdog and its startup caller also
depend on `vprintf`, directly and through the Wi-Fi shutdown hook.
Trial inspection has only a direct logging dependency. The checker retains `esp_restart` as a separate budget so it can
charge the most restrictive caller. Its only remaining library dependency
is the same formatter. There are 11 distinct library entries left to bound.

## Task budgets in bytes

| Fully traced entry | Allocation | Available | Standard peak | Diagnostic peak | Margin |
| --- | ---: | ---: | ---: | ---: | ---: |
| UART worker, each direction | 5,120 | 4,560 | 2,080 | 2,080 | 2,480 |
| UART supervisor | 4,096 | 3,536 | 1,488 | 1,488 | 2,048 |
| Brew | 4,096 | 3,536 | 1,840 | 1,840 | 1,696 |
| Pump | 3,584 | 3,024 | 2,432 | 2,432 | 592 |
| Telemetry | 4,096 | 3,536 | 2,320 | 2,320 | 1,216 |
| Scale manager | 4,096 | 3,536 | 2,768 | 2,784 | 752 |
| Touch | 3,072 | 2,512 | 1,520 | 1,520 | 992 |
| Display | 4,096 | 3,536 | 3,040 | 3,040 | 496 |
| M5 speaker mixer | 3,072 | 2,512 | 1,824 | 1,824 | 688 |
| Recovery `app_main` | 8,704 | 6,016 | 3,536 | 3,536 | 2,480 |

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
The pump allocation also increased by 512 bytes. The pump task now
reaches 752 bytes in Rust and 2,432 with drivers, leaving 592 bytes
after reserves. The verifier follows the call to the 32-byte priming
predicate and requires both publication lock operations on the caller's
path.

## Conditional task budgets in bytes

| Entry | Allocation | Available | Peak through checked frames | Limits still needed |
| --- | ---: | ---: | ---: | --- |
| Storage | 8,192 | 5,584 | 3,216 | [Eight SQLite entries and formatting](#storage-obligations) |
| Upload receiver | 5,120 | 4,560 | 656 | `lwip_recv` at most 4,432 and `lwip_select` at most 4,400 |
| Pending-image watchdog | 4,096 | 3,536 | 1,248 | `vprintf` at most 3,200 and `esp_restart` at most 3,488 |

Both variants have these limits. A limit includes the callee and its entire
subtree. For example, 336 bytes are live before the watchdog enters
`vprintf`. The formatter and all its callees must fit in `3536 - 336`
bytes even though the storage caller has more room. The verifier derives
these costs separately from the receiver, watchdog and storage task
creation sites. The direct `vprintf` limits apply before entering
`esp_restart`. The [shutdown logging path](#shutdown-logging) has a
separate, tighter limit. The verifier rejects socket calls from storage
and conditional entries reached from a fully traced task.

## Boot and update callers

The ESP-IDF main task allocates 4,096 bytes. The two calls below are
siblings. Their peaks include both retained caller frames. The verifier
checks the task creation arguments and the calls into each Rust entry.
The workspace initiates transfers inside the VM. The native producer
contract requires 3,072 free bytes at entry, in addition to the live
interpreter and binding frames. The verifier traces all 15 producers.
The largest uses 1,216 bytes including queue and job operations. The storage worker
checks the running partition and allocates the transfer buffer after
delivery. The USB open and next operations use 832 and 592 bytes inside
Rust, respectively. Including the queue operations gives 1,216 and 976 bytes.
These peaks exclude the binding's subsequent USB I/O.
The native status query uses 784 of its 880-byte budget.

| Call | Available | Peak through checked frames | `vprintf` limit | Restart limit |
| --- | ---: | ---: | ---: | ---: |
| Start watchdog | 3,536 | 1,344 | 3,104 | 3,392 |
| Inspect trial | 3,536 | 2,368 | 3,104 | No restart |

The [watchdog](../firmware/rust/ota/watch.rs) calls distinct platform
operations for creation, delay and deletion. On startup failure or a
missed deadline it finishes logging before calling `esp_restart`.
The [verifier](../tools/check_storage_drivers.py) requires a restart
edge from both owners and rejects one from trial inspection. The trial
hold logs once and waits for the independent deadline. These checks
exclude unrelated IDF startup and interpreter work.

## Workspace storage submission

The [checker](../tools/check_telemetry_stack.py) follows 21 bindings into the
[Rust submitter](../firmware/rust/storage/request.rs). At the deepest
call, the review binding retains 832 bytes and the common helper
retains 32 bytes. The Rust entry reaches 224 bytes internally and
592 bytes including queue, clock, locking and deallocation. The
combined submission path uses 1,456 bytes against a 3,072-byte native
budget. The offline check reads each retained frame from the ELF.
This accounts only for the path while the binding submits the request.
The live interpreter frames, argument conversion, exceptions and result
construction require separate bounds.

## Starting and restoring the database

The [startup checker](../tools/check_storage_startup_stack.py) follows
the opening and restore branches separately. It checks statement
preparation, stepping and finalization for the selected recipe, its
program, the stop correction and the temperature model. The program read
must also reach the blob accessor. Its SQL calls cannot satisfy the
check for the recipe that selected it.

The [database entry](../firmware/rust/storage/restore.rs) uses
704 bytes in Rust. Including known platform frames from that entry gives
2,656 bytes. The selected SQL compilation paths reach
2,480 bytes at startup, 2,544 on remount and 2,464 on database retry.
These paths still need the whole-call bounds below.

## Storage obligations

The storage path now uses bounded Rust [decimal conversion](../firmware/rust/display/number.rs)
and [JSON formatting](../firmware/rust/storage/json.rs) for workspace
responses. Large query pages stay in the storage workspace. The
database call returns a borrowed result before encoding begins.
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
retained when the driver is called. The Rust admission entry retains up
to 672 bytes across driver calls. It keeps both the correction reader
and its update statement within a single loan.

The [SQLite configuration check](../tools/check_sqlite_stack.py) bounds
`sqlite3_config` at 224 bytes and `sqlite3_extended_errcode` at 176 bytes.
The pinned amalgamation changes the private logging callback only via
`SQLITE_CONFIG_LOG`. The checker reads the initial slot and the linked
logger test, checks calls and function address literals across the ELF,
and verifies the operands of the four application and two internal
configuration calls. The checker scans all byte offsets for branches,
direct calls and loads of the configuration pointer. This covers calls
after padding that a linear disassembly can miss.

In build `20261219104734` the second byte of a UART store and the next
instruction looked like a load of that pointer. The [boundary check](../tools/check_radio_stack.py)
requires a unique function, matching entry and unwind sizes, and consistent
instruction boundaries along all branches. It discards this candidate
only because a decoded instruction crosses its first byte. The
[linked test](../tools/test_firmware_stacks.py) redirects a real load
in the same function to the SQLite pointer and checks that verification
fails. Only the six verified configuration calls enter the switch analysis.
A nonzero logger, an unknown caller or an unverified option fails the
check. This argument assumes the pinned SQLite implementation, no
corruption of its private state and no code outside the linked image
registering a logger.

The walker also bounds `sqlite3_initialize` at 416 bytes, `sqlite3_shutdown`
at 304 and `sqlite3_db_config` at 480. It checks the linked allocator and
page cache method tables, the configuration sites that install them,
and both default and configured dispatch. The benign allocation hooks
must start null and stay unregistered. A modified allocator, cache
callback or registration path invalidates the argument.
Rust steps and finalizes each statement in a script, including rows
returned by pragmas. Integer and optional values use the same small
set of typed operations throughout storage.

Ten additional SQLite subtrees are closed in each linked image.

| Database operation | Peak bytes including descendants |
| --- | ---: |
| `sqlite3_column_int64` | 224 |
| `sqlite3_column_type` | 224 |
| `sqlite3_column_bytes` | 224 |
| `sqlite3_column_double` | 624 |
| `sqlite3_bind_int64` | 176 |
| `sqlite3_bind_double` | 400 |
| `sqlite3_clear_bindings` | 368 |
| `sqlite3_bind_text` | 784 |
| `sqlite3_bind_blob` | 784 |
| `sqlite3_errmsg` | 816 |

The [statement checks](../tools/check_sqlite_stack.py) require a direct
Rust caller for each entry above. They reject a specialized memory
operation reachable outside those loans. The [adapter](../firmware/rust/storage/sqlite_adapter/statements/connection/cache.rs)
holds a single statement on the storage task. During a scalar read,
preparation or step has already returned and restored the parser slot.
An allocation failure can set the error flag but cannot enter a nested
parser. The checker follows the range and allocation errors, verifies
the misuse result even for an invalid statement state, and checks the
mask that separates them from I/O errors.

A byte count can require conversion for a numeric result. In these
images every Rust call to `sqlite3_column_bytes` follows a non-null
text or blob read on the same statement and column. The checker
compares the arguments across the register window, verifies the
pointer test and rejects branches that bypass either step. The cursor
slot is stable for the loan. The [pinned engine](../tools/stage_sqlite.py)
returns a UTF-8 string or sets the blob flag on that cell, even when
the original value needed conversion. The checker follows the linked
column wrappers and the UTF-8 and blob tests, including both blob size
cases. No second conversion is needed. The first conversion remains
open, as do calls internal to other SQLite operations.

The pinned engine copies or owns its private error message. Statement
parameters contain numbers, nulls or copies of text and blobs. The
[Rust walker](../tools/check_rust_stack.py) requires the fifth argument
of every text and blob bind to be SQLite's copy sentinel, including at
control-flow joins. The platform walk checks the error cell and parameter
array offsets, the 40-byte stride and the tests for aggregate or external
destructor flags. It still charges the path that frees the copied buffer.
The check follows the copy sentinel from the API register to the outgoing
stack word, through the 48-byte `bindText` frame and into both conversion
functions. It checks the unsigned test that skips an external destructor
on an invalid index or oversize value, the `MEM_Dyn` check during resize,
and the status register at every reachable conversion return. The walk
includes reallocation, encoding conversion and their error paths.

The [diagnostic reader](../firmware/rust/storage/sqlite_adapter/statements/connection.rs)
holds a connection loan, even after a failed open. Its private error
cell holds text or null. The checker verifies the exact callers of each
text conversion, the offset of the error cell and the branch that
excludes null before relying on the text flag. A join with an unchecked
path loses that fact. These facts depend on the pinned engine, exclusive statement access and
no extensions that install new bindings or reenter the connection.
The bounds do not extend to an arbitrary result cell or to SQLite calls
inside the open entries below.

The storage task has 8,192 bytes. After the same 560 bytes and an extra
2,048 bytes of headroom, 5,584 bytes remain. Three checks answer different
questions.

1. The [storage driver walk](../tools/check_storage_drivers.py) traces 35
   synchronous operations on the supported FAT, SD, SPI, SHA, partition
   and NVS paths. Each must fit a 3,072-byte ceiling. The largest is
   `stat` at 2,288 bytes. Reads and writes through `fread` and `fwrite`
   need 2,064 and 2,032 bytes respectively. These peaks include descendants.
   The SD check verifies the read-only 10 MHz host descriptor and follows
   its address through argument setup to the linked mount call.
2. The [startup and OTA checks](../tools/check_storage_startup_stack.py)
   retain the 128-byte Rust entry, add 64 bytes for recurring work in
   the cycle and include each selected caller frame. The checks trace
   startup and remount independently and charge the full ceiling for I/O.
   The verifier follows the call from the Rust storage cycle to the update
   worker and through its queue receive operation.
   The guarded update path uses 4,400 bytes and journal loading at mount
   uses 3,808. Resource history reaches 3,840 bytes, including tail recovery,
   file rotation, sync and catalog refresh. The log paths use at most
   4,000 bytes with the same I/O ceiling. This check covers the writer,
   directory scan, active read barrier and file reopening. Encoding one
   JSONL record uses 688 bytes from task entry. The selected SQL
   chains include parser, preparation, event, loss and cleanup frames.
   The offline verifier reads the selected SQLite ENTRY instructions
   from the original ELF. It reconstructs all fifteen storage depths,
   including cold startup, SQL staging, remount and database retry.
   Subtracting the same 16 bytes from the owner depth and the reported
   total used to pass for those four paths. The linked frames now
   expose the discrepancy. Capture, thermal calibration and scheduling
   now keep the same 2,048-byte reserve as the other storage paths.
   These paths cover specific operations. Recursive
   SQLite execution still needs a separate bound.
3. The joined graph follows Rust update commands and shot
   admission through statement reset, rollback and teardown. It reaches 3,216 bytes when open calls
   stop at their first frame. For every open entry `e`, compute the largest
   sum `L(e)` of live frames **before** entering it over every incoming
   path. The entire invocation, including its own frame, all descendants,
   callbacks and reentry, must use at most `5584 - L(e)` bytes. The verifier
   rejects a missing boundary, an oversized first frame or a boundary that
   leaks into any fully traced root.

| Budgeted entry | Live before call | Required upper limit for whole invocation |
| --- | ---: | ---: |
| `vprintf` | 1,456 | 4,128 |
| `sqlite3_close`, `sqlite3_finalize` | 1,072 | 4,512 |
| `sqlite3_prepare_v2`, `sqlite3_step` | 976 | 4,608 |
| `sqlite3_reset` | 960 | 4,624 |
| `sqlite3_column_text` | 944 | 4,640 |
| `sqlite3_column_blob` | 912 | 4,672 |
| `sqlite3_open_v2` | 512 | 5,072 |
| `esp_restart` | 320 | 5,264 |

The receipt separates storage, receiver and watchdog limits in
`rust.required_external_subtree_limits_bytes`,
`rust.required_receiver_subtree_limits_bytes` and
`rust.required_watch_subtree_limits_bytes`. The nested formatter limit
is in `rust.required_shutdown_subtree_limits_bytes`.
The eight SQLite calls need bounds for reachable queries, schema limits,
callbacks and nested VFS calls. The socket paths still need bounds for
dispatch and packet-buffer cleanup. Both direct and nested formatter
limits must cover every output, lock and conversion path.

Deleting the receiver can run pthread destructors even with empty static
thread-local data. The [linked check](../tools/check_radio_stack.py)
scans executable bytes for candidate calls, jumps and literal loads
to the key and slot writers, then checks instruction boundaries using
reachable control flow. It checks literal references separately and
follows the callback installed in the task control block. The VM uses
the other slot without installing a destructor. The scan checks every
byte offset. A match inside the lwIP constant table is excluded only
after checking the 64 loads in order, the table contents and separation
from sized code symbols. In build `20261219111155` an apparent load of
`pthread_key_create` spanned two SDIO interrupt masks. The verifier
checks both mask values outside sized code, decodes the interrupt wait
routine from its entry and checks both loads and their uses. Redirecting
either load while leaving the masks intact defeats that classification.
An unaligned match for the null log sink in
Wi-Fi power management must span the verified pair of loads. These
checks rely on the pinned library layout and ordinary control flow
through the linked entries. The walk includes both
empty and populated slots. It charges every linked pthread key, covering the lwIP and Wi-Fi
semaphores and the C++ exception cleanup path. This assumes the pinned
registration sites are the only writers and the tables remain intact.
The checked peak for `vTaskDeleteWithCaps` reaches 800 bytes through
the log tag check on the self-deletion error path. Normal deletion uses
560 bytes, including 512 for `prvTaskDeleteWithCaps`, 432 for `vPortTCBPreDeleteHook`
and 384 for the pthread cleanup callback. These peaks include descendants.
The storage limit above also covers the self-deletion log call.

The [restart check](../tools/check_radio_stack.py) verifies the two linked
registration sites, their arguments and the writers of the five
shutdown slots. At some link addresses, bytes inside SQLite's time
format pointers decode as direct calls to the registration functions.
The [literal check](../tools/check_sqlite_stack.py) requires a gap between
sized functions after a return, decodes the formatter's 50 switch cases
and verifies the loads and strings in flash. This relies on the pinned
compiler layout and ordinary control flow into function entries. It gives
no bound for SQLite statement execution.

The restart check follows the loop that calls each populated slot
and the transfer to the hardware reset routine. The timekeeping hook
and scheduler suspension run sequentially. Their respective paths
use 864 and 144 bytes, including the 32-byte `esp_restart` frame.
Both fit within the smallest caller limit of 3,392 bytes.

The [terminal reset walk](../tools/check_platform_stack.py) reaches
496 bytes including the restart frame. It follows watchdog setup,
CPU stall and reset, cache shutdown, module reset and clock restoration
through the pinned ROM. The ROM rejects ports greater than two before its
only call from this path to `uart_tx_flush`. The checker rejects other
callers of that flush routine in the reset graph.

This bound applies to the specific main, storage and watchdog task
stacks. All three are created through `xTaskCreatePinnedToCore`. The
verifier checks that the linked allocator requests internal byte-addressable
RAM (mask `0x804`) and hands the allocation to task initialization. It
checks the external-memory range tests and the branch that skips the
stack switch for an internal stack pointer. This relies on the IDF
allocator honoring the mask, the PSRAM context describing the actual
mapped ranges and FreeRTOS running the tasks on their allocated stacks.
It gives no reset bound for a caller on an external stack.

The [logger check](../tools/check_radio_stack.py) verifies the initial
`vprintf` pointer and every linked reference to its slot and setter.

In build `20261219115051`, bytes inside a branch in newlib's
`_vfprintf_r` looked like a log reference. To find the actual instruction
boundaries, the checker follows all 91 cases of the
format-character switch. It checks that every path to the unsigned
comparison sets the maximum index to 90 and that no branch bypasses
the guard or the table load. A candidate inside a decoded instruction
can then be excluded. The bound for `vprintf` and its descendants
remains conditional.

The raw REPL can atomically exchange the log sink for `vprintf_null` and restore
the previous value. The verifier checks the argument registers, the
saved value across the call and all branches into that sequence. It
assumes the pinned atomic exchange and windowed ABI work as specified.
The graph includes both sinks even if the REPL exits early. The tag
check uses 656 bytes and the silent sink uses 48. The logger adds
96 bytes to either path. For the libc sink the check stops at the
48-byte entry frame. On the watchdog's deepest incoming path, the
partition-state query calls `read_otadata`, which can log an error.
This path retains 336 bytes before `vprintf`.

The [firmware gate](../tools/check_firmware_stacks.py) reserves space
for unbuffered output through the formatter. When stdout opens for
writing, a failed buffer allocation in `__smakebuf_r` can set the
unbuffered flag. With a nonnegative descriptor and write-only,
unbuffered flags, `_vfprintf_r` calls `__sbprintf`. That helper clears
the unbuffered flag on its temporary stream before calling
`_vfprintf_r` a second time.

The [linked check](../tools/check_radio_stack.py) now verifies the
direct recursion guard. On entry to the helper, the stream has a
nonnegative descriptor and its flags satisfy `flags & 26 == 10`.
The helper copies the flags with bit 1 cleared and supplies a non-null
buffer. The nested formatter skips `__swsetup_r` and fails the mask
test. The check verifies the branch destinations, switch targets and
temporary stream passed to the nested call. It assumes ABI-conforming
locale and locking routines and a valid stack. This rules out a third
activation through this direct cycle. Re-entry through other routines
or drivers remains open.

The four linked frames use `48 + 800 + 288 + 800 = 1,936` bytes.
The second formatter can acquire the stream lock. The entry frames
of `__retarget_lock_acquire_recursive`, `lock_acquire_generic`,
`xQueueTakeMutexRecursive` and `xQueueSemaphoreTake` add
`48 + 64 + 32 + 64 = 208` bytes. Together these exceed the former
watchdog limit of 2,096 bytes by 48. This is a conditional calculation.
It does not establish that the device took the path or overflowed.

The gate charges the complete 656-byte stream lock subtree. It also
checks a larger reserve for a flush to USB. It reads the linked entry
sizes for the stream and both VFS write calls, the console forwarder,
the USB driver and its recursive lock. It adds the linked 608-byte
`lock_acquire_generic` subtree. This gives 976 bytes after the two
formatter activations, for a total of 2,912. The watchdog keeps its
4,096-byte stack. These reserves cover two specific paths. A complete
bound still requires proof of file descriptor routing, indirect
formatter re-entry and every reachable conversion and output path.

### Upload receiver logging

The [receiver](../firmware/native_transport/network_stream.cpp) uses
5,120 bytes of PSRAM for its stack. A concurrent close can leave the last
socket reference with the receiver. Draining a listening socket can require
a request to the TCP thread to abort a pending connection. Failure to
allocate the per-thread semaphore can then log an error.

The [linked check](../tools/check_storage_drivers.py) follows two selected
chains through `done_socket`, `netconn_delete`, `netconn_free`,
`netconn_drain`, `tcpip_api_call`, `sys_thread_sem_get`,
`sys_thread_sem_init` and `esp_log`. The table charges the retained
frames before `vprintf` plus the 2,912-byte console reserve. The
[offline check](../tools/check_firmware_stacks.py) reads the frames from
the ELF independently.

| Socket entry | Held before logging | Including reserve | Limit | Remaining |
| --- | ---: | ---: | ---: | ---: |
| `lwip_select` via `lwip_selscan` | 672 | 3,584 | 4,400 | 816 |
| `lwip_recv` via `lwip_recvfrom` and `tryget_socket` | 576 | 3,488 | 4,432 | 944 |

The receiver waits on one TCP socket. Both adapters now call lwIP
directly. The checker verifies the linked calls to `lwip_select` and
`lwip_recv`, eliminating the assumed VFS dispatch and its 128-byte
frame. With the former 4,096-byte allocation, the two reserves would
still exceed their limits by 208 and 80 bytes respectively.

The [socket walk](../tools/check_platform_stack.py) checks 151 functions
separately from the application graph. It retains the recursive edge of
`netconn_drain` separately and charges one extra 64-byte activation with
every descendant. This relies on the bundled lwIP implementation in
`src/api/api_msg.c`. The accept callback queues a newly allocated child
whose accept mailbox starts invalid. Only a listening socket acquires
an accept mailbox. A child still waiting in the queue has never been
returned to the application to become a listener. The two calls that
drain the child run sequentially. A port that permits a nested listener
would invalidate this argument.

The walk follows the receive event with both receive routines live.
The callback can release the last socket reference through
`tryget_socket`. It retains 896 bytes before logging, or 960 with the
additional drain. The console reserve brings the total to 3,872 of
4,432 bytes, leaving 560 bytes. Select leaves 752 bytes. The offline
verifier checks each dispatch address and its CALLX8 register against
the linked image. It also recomputes the budgets and rejects a limit
that would cover only the outer drain.

The following values come from `rust.platform.socket_costs`. Peaks
include the known callback paths and the first frame of `vprintf`.
The formatter limit includes that frame.

| Socket | Peak through checked frames | Formatter limit |
| --- | ---: | ---: |
| `lwip_select` | 1,392 | 3,664 |
| `lwip_recv` | 1,616 | 3,472 |

The [socket check](../tools/check_radio_stack.py) scans all executable
byte offsets for references to the lwIP constructor and allocator. It
checks that all three socket creation paths load `event_callback` into
the callback argument register.
The TCP accept path copies the callback from the listener at offset 48.
The allocator must store that argument at offset 48 on every non-null
return. The check rejects a change to the store even if all frames and
calls are unchanged. This assumes a valid listener, normal lwIP object
lifetime and no later writes to the field. Under those assumptions both
receive callbacks are covered by the walk through `event_callback`.

The walk follows `esp_pbuf_free` as a possible packet release target.
Other packet release targets remain open.
Each value below is the maximum allowed size of the full callee
subtree after charging the caller, including a second drain where
reachable. The report stores these obligations under
`required_callback_limits_bytes`.

| Indirect call in | From select | From receive |
| --- | ---: | ---: |
| `pbuf_free$part$0` | 3,776 | 3,584 |
| `esp_netif_free_rx_buffer` | 3,712 | 3,520 |

One possible target at the last site is `wifi_free`. The
[linked check](../tools/check_firmware_stacks.py) reserves the Wi-Fi
error log even when a null block and the longest drain chain might be
mutually exclusive. The pinned ROM recycler dispatches through the
driver table. The verifier checks both slot initializers and
both linked paths to `wifi_log`.

| Frames above the formatter after entering the driver | Bytes |
| --- | ---: |
| `wifi_free`, `esp_wifi_internal_free_rx_buffer`, ROM `ppRecycleRxPkt` | 96 |
| `wDev_AppendRxBlocks` and `wifi_log` | 176 |
| `coffee_wifi_log`, `esp_log_writev` and `esp_log_va` | 192 |
| **Total** | **464** |

The ROM calls slot `0x130` after the optional call through `0x1b8`.
The fallback in `esf_buf_recycle` and its default handler each retain
32 bytes before entering `wifi_log`. They replace the 64-byte
`wDev_AppendRxBlocks` frame in the table. The verifier takes the larger
of these sequential paths. Both require 3,376 bytes with the 2,912-byte
console reserve.
The former 4,608-byte receiver left only 3,008 bytes for this path.
Increasing the PSRAM allocation by 512 bytes leaves **144 bytes**
for receive and **336 bytes** for select beyond that reserve.
The [platform walk](../tools/check_platform_stack.py) now checks the
ten packet-kind switch entries in `esf_buf_recycle`, including the index
guard, plus its fallback. It follows the mutex, free and memset calls.
The offline check binds the linked mutex and free addresses to OS table
offsets 84, 88 and 176. The recycler peaks at 1,024 bytes through the
first formatter frame, 1,120 including the incoming driver and ROM frames.
Other driver targets, nonlogging paths in `wDev_AppendRxBlocks` and the
full formatter still need bounds.

### Shutdown logging

The Wi-Fi shutdown hook can log while posting a stop request. Its
[separate walk](../tools/check_platform_stack.py) follows both Wi-Fi
logging callbacks without the scale or display guards. For vendor
routines without unwind data, the checker pins each symbol extent and
entry allocation and follows the linked instructions. The graph reaches
1,120 bytes including the restart frame when the walk stops at the
first frame of `vprintf`. The largest live prefix into the formatter
is calculated across all incoming edges.

| Frames before `vprintf` | Bytes |
| --- | ---: |
| `esp_restart`, `esp_wifi_stop` | 32 + 48 |
| `ieee80211_ioctl`, `pp_post` | 32 + 48 |
| `wifi_log`, `coffee_wifi_log` | 112 + 96 |
| `esp_log_writev`, `esp_log_va` | 48 + 48 |

These 464 bytes leave 2,928 for `vprintf` on the tightest restart
path. With the USB output reserve, the minimum restart budget is
3,376 bytes. The earlier startup budget of 3,328 fell short by 48.
Removing the shared dispatcher leaves 16 bytes beyond the reserve
without increasing any task allocation. This is a conservative budget
for a specific path. Whether the old image ever took that path is unknown.

The [SQLite check](../tools/check_sqlite_stack.py) distinguishes
format strings from apparent calls in the instruction stream. It checks
14 string loads and all six loads of the milliseconds-per-day constant
whether the linker pools that constant locally or shares an earlier
copy. The day constant and the ROM division address can each be local
or shared independently. Two different layouts have the same 68-byte
pool. The checker verifies both divider loads and calls before using
the pool boundary. The [shutdown scan](../tools/check_radio_stack.py) also checks a
possible registration inside a load in `sqlite3Insert`. It decodes
the function from its entry and verifies the final trap and its return
continuation. This establishes instruction boundaries only.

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
   The [logger check](../tools/check_radio_stack.py) scans every byte
   for references. In build `20261219070948` an apparent call to
   `vprintf_null` started inside a branch in `ieee80211_encap_esfbuf`.
   For that vendor routine the checker requires a unique 1,104-byte
   function, a 96-byte entry and a consistent decode across all reachable
   branches. It rejects a real call at the same branch boundary. This
   determines instruction boundaries only. The Wi-Fi task remains outside
   the task stack proof.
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
   no external subtree allowance. The 7 Rust entries reach a maximum
   of 784 bytes in 54 Rust functions. The recovery graph has 1,414 functions.
   For each entry with platform calls, the verifier checks the complete
   set of drivers, their linked addresses and retained Rust frames. The
   Rust boot entry uses 3,504 bytes including drivers. Below that entry,
   board setup and SD mount reach 3,008 bytes, dual-slot recovery
   3,232 and the SD journal transaction 3,440. These are alternative
   peaks. The SD branch must reach the image checker, journal sync,
   partition verification, abort and finalization. Both transfer branches
   must reach their file, hash, boot, diagnostic and delay operations.

| Main image | Rust entries | Rust graph functions | Closed entries | With callbacks | Platform graph functions | Checked paths |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Standard | 305 | 1,081 | 195 | 110 | 3,428 | 133 |
| Bluetooth diagnostics | 345 | 1,126 | 235 | 110 | 3,435 | 133 |

The additional walks contain 135 Wi-Fi functions and 73
hardware reset functions. They share code with the platform graph.

The reusable Rust entry limit is 880 bytes.
The [rotation entries](../firmware/rust/display/rotation_adapter.rs)
use at most 64 bytes each in both variants. The driver runs outside
the state lock, between the request and its completion. The task walk
charges the caller across both operations.

The [display task](../firmware/rust/display/worker/orientation.rs) checks
the dimensions returned by the panel and selects the allocation or
rollback operation. Its Rust peak is 848 bytes. The task borrows a
292-byte update record from its private PSRAM workspace. An earlier
build with separate input and output buffers for wrapped text reached
896 bytes. The [overlay](../firmware/rust/display/canvas/update.rs)
now measures and draws prefixes in one 80-byte buffer.
The linked check charges the retained task frame across calls to the
panel, including canvas
replacement and restoration. The [constructor check](../tools/check_panel_stack.py)
follows the PSRAM allocation and the inlined constructor at sprite
offset `0x7b68`. It checks that all three references used by failure
cleanup start empty.
The [composition entry](../firmware/rust/display/compose_adapter.rs)
uses the entire 880-byte Rust allowance. The first diagnostic build of
the loop reached 1,040 bytes. Reusing the label buffer, separating
formatting from hashing and writing the thermal view in caller storage
brought the next-command path to 800 bytes. The sound snapshot uses
48 bytes. The worker samples wake, UART and UI inputs together
under the data-plane lock and checks staleness just before rendering.
Recording the BLE peer MTU uses 32 bytes. The Rust manager reads
the evidence directly while checking the live connection.

The linked display task retains 496 bytes of margin after
the platform reserves.

The display walk includes retained frame comparison (112 bytes),
saving a frame (48 bytes) and the failed open path. The Rust worker
passes the diagnostic to the platform, which can only delete the
current task on this path.

The worker records the cycle, power reason, skipped frames and presentation
times directly. After moving this accounting into Rust, build
`20261219191156` exceeded the 880-byte Rust budget by 32 bytes. Separating
schedule evaluation from the update read and inlining its forwarding
call brought the peak down to 848 bytes. The linked bound including drivers
increased by 16 bytes compared with `20261219185540` because the task
retains more stack across the panel call.
[Presentation accounting](../firmware/rust/display/presentation.rs) keeps
the cumulative histogram outside the worker stack. The workspace copies
the profile directly to its caller's buffer.

The [display model](../firmware/rust/display/projection.rs) lives in
the task's PSRAM block. The check follows the actual display task into
model initialization, recipe selection, observation, page selection and
publication. The check includes the two internal functions that match
the shot and update the model. Rust reads the
six detached inputs before taking the recipe lock. The combined
refresh entry uses 800 Rust bytes and samples UTC only
when observation detects a new shot. Wi-Fi sampling precedes publication.
The UI wake follows lock release. The two locked calls that copy the model out to the
client or accept its navigation context use at most
48 Rust bytes. This excludes the VM caller.

The [UI mailbox](../firmware/rust/display/mailbox.rs) lives in PSRAM.
The parser and the display task work on separate buffers. The gate
checks the allocator and the calls that publish storage availability,
enter and leave the UI mutex, sample geometry and publish the frame
metadata. Each bound starts at the native entry and excludes the caller.
The display task's bound includes copying the retained layout into
the renderer and invalidating it on rotation. The Rust snapshot entry
uses 64 bytes before driver calls.

| Layout operation | Rust peak | With platform calls | Remaining of 3,072 |
| --- | ---: | ---: | ---: |
| UI storage startup | 32 | 352 | 2,720 |
| Record UI failure | 32 | 144 | 2,928 |
| Validate | 256 | 320 | 2,752 |
| Submit | 304 | 640 | 2,432 |

The [screenshot owner](../firmware/rust/display/capture.rs) lends its
RGB buffer to the panel only during a copy. The display task's bound
includes the service entry, PSRAM allocation, the canvas read and
publication. The checker traces the private canvas through Rust to the
RGB adapter and resolves the palette method on the linked sprite.
The service uses 176 bytes in Rust. The task calls the
Rust capture owner directly after transfer and after rotation. The
rotation path waits up to 20 milliseconds for the capture mutex.
The task also signals UI wake after the blank frame transfer. Each
[workspace call](../firmware/rust/display/capture_adapter.rs) has a separate
3,072-byte native allowance. These figures exclude the calling binding
and interpreter frames.

| Screenshot operation | Rust peak | With platform calls | Remaining |
| --- | ---: | ---: | ---: |
| Request | 208 | 656 | 2,416 |
| Status | 208 | 656 | 2,416 |
| Read | 208 | 656 | 2,416 |
| Release | 208 | 656 | 2,416 |

The storage task now calls
the Rust workers directly. Its internal limit combines the former 224-byte
dispatcher and one 880-byte operation. The task reaches 1,088 of 1,104
bytes. Each reusable operation still has its own 880-byte limit. The
joined check also caps known storage depth at the previous 4,224 bytes
and checks the open calls separately.

In diagnostic build `20261219062254`, the scale manager held its
driver state on the stack through discovery. Its internal peak reached
992 bytes. The [task adapter](../firmware/rust/scale/manager_adapter.rs) now
keeps that state beside the notification batch in one static slot.
The single-consumer guard protects the slot. The [manager](../firmware/rust/scale/manager.rs)
uses 784 Rust bytes in the standard build and 800 in the diagnostic build.
Both fit the unchanged 880-byte limit.
After moving host resets and write receipts into Rust, diagnostic
build `20261219194235` needed 1,024 bytes along the failure path.
Separating sample and reset reporting reduced that to 896 in build
`20261219194704`. Placing the filter history in the same exclusive
slot removed the remaining excess. The linked slot grew from 624 to
712 bytes of static RAM. The full manager path including drivers fell
from 3,040 to 2,736 bytes in build `20261219195956`. The manager
now owns discovery, connection attempts, subscription and recovery.
Diagnostic build `20261219213723` reached 912 Rust bytes on a GATT
retry. Keeping candidate parsing and disconnect cancellation in separate
calls reduced the manager peak to 768 Rust bytes in build `20261219214049`.
The manager now receives a single callback record directly into its
704-byte static slot. Including drivers, it uses 2,768 bytes in the standard image
and 2,784 in the diagnostic image.
GATT negotiation and command receipts release their temporary storage before recovery starts.
The linked walk follows startup through the lifecycle lock, NimBLE initialization
and host task creation. Each separate [lifecycle entry](../firmware/rust/scale/lifecycle_adapter.rs)
uses at most 208 Rust bytes. The [discovery entries](../firmware/rust/scale/lifecycle_adapter/discovery.rs)
use at most 128 Rust bytes. The manager handles scan completion directly.
Copying the attached peer takes 64 bytes. The manager now detaches the
matching link and cancels its timer and diagnostic probe directly.
The [notification ring](../firmware/rust/scale/handoff.rs) uses static
storage. Its push entry uses 128 Rust bytes. The manager detaches the
batch directly, releasing the pipeline lock before taking the lifecycle lock.
Recording a dropped callback and reading the totals each use 32 bytes.
The manager detaches loss intervals directly under the lifecycle lock.
Notification routing uses 32 bytes and
copying all notification counters takes 48 bytes. The diagnostic
image also includes the ATT ingress and pending-attempt probes.
The four diagnostic probe entries use at most 64 Rust bytes each.

The diagnostic image links 18 [ATT trace entries](../firmware/rust/scale/trace_adapter.rs).
The largest uses 112 bytes. Reserving packet storage uses
112 bytes and reading a page uses
48 bytes. The Rust check covers each entry and
its descendants. Static initialization reduced the largest trace entry
from 224 to 112 bytes compared with diagnostic build 20261219184702.
The 13 [receive and link entries](../firmware/rust/scale/diagnostics_adapter.rs)
include 32 bytes for dispatch, 48 for the status copy and 112 for sorting.
The manager now records disconnect and termination failure under the radio lock.
The offline check rejects a partial set of the 40 Bluetooth diagnostic
entries or a platform callback reachable from any of them. NimBLE callbacks on asynchronous SDK stacks and the
interpreter stack at a page request are outside these bounds.
Starting and completing a subscription readback use 32 bytes each.
Copying its detached result uses 48 bytes.
The manager's peak includes the calls it
makes to those entries. Callback
stacks on the NimBLE host and timer tasks remain outside that bound.

Diagnostic build `20261219043916` failed the internal limit at 1,120
bytes. Its shot trace formatter moved a ten-byte array into an
iterator, adding a 32-byte helper frame at the peak. The
[formatter](../firmware/rust/display/text.rs) now borrows the digits.
Both images below pass with the original limit.

The native [log catalog](../firmware/rust/storage/logs.rs) listing and
range submission calls reach 144 and 768 bytes including platform
calls. The verifier checks that neither client accesses the filesystem.
The storage task owns the writer and builds the catalog in PSRAM.

Reading the [first failure records](../firmware/rust/storage/failures.rs)
uses 144 bytes at the native entry including the lock. The verifier
checks that the reader takes no other platform action. It follows
each writer separately through both queue snapshots and the SD
capacity probe. The database path also has to reach SQLite's extended
error code and the VFS diagnostic copy.

Initial [machine binding](../firmware/rust/boot.rs) uses 112 bytes in
Rust. [Control admission](../firmware/rust/control/admission.rs) uses
256 bytes, including replacement of the request ledger.

[Workspace attachment](../firmware/rust/client/workspace.rs)
uses 400 bytes in Rust and 2,624 including platform calls.
Detach uses 656 and 1,056 bytes respectively. The verifier follows
startup, failed installation cleanup, control revocation and receipt
drain. The [startup transaction](../firmware/rust/boot.rs) alone uses
352 Rust bytes. The [task check](../tools/check_telemetry_stack.py)
verifies the worker address, stack size and priority for each of the
five launchers separately. It also checks that the storage task receives
the descriptor with the verified buffer sizes.

If brew task creation fails, the binding logs the diagnostic
after the native entry returns. The logging call and its formatter
are outside these bounds.

The following handoffs each require 3,072 available bytes on entering
the binding, in addition to the interpreter's live frames. Both images
have the same peaks. The check follows the actual call instruction and
adds the retained fixed-size binding frame to the native path. The
offline verifier checks the frame against the linked unwind information.

| Workspace operation | Binding | Native with drivers | Total bytes | Remaining |
| --- | ---: | ---: | ---: | ---: |
| Workspace attachment | 320 | 2,624 | 2,944 | 128 |
| Workspace detachment | 32 | 1,056 | 1,088 | 1,984 |
| Workspace command submission | 96 | 800 | 896 | 2,176 |
| Workspace UART stop | 32 | 1,088 | 1,120 | 1,952 |
| Workspace stop input | 672 | 192 | 864 | 2,208 |

The stop-input frame includes its result buffer. A smaller claimed
frame and a correspondingly smaller total must fail verification.
Python argument decoding, result allocation, exception handling and
logging outside these handoffs still need separate bounds.

The [identity owner](../firmware/rust/identity.rs) uses 176 bytes in Rust to
bind the client and 48 to copy its metadata under the data-plane lock.
The [sleep and sound setters](../firmware/rust/display/settings.rs) each use
32 bytes. These figures exclude the calling workspace and its VM stack.

The [sensor queue](../firmware/rust/inbox.rs) uses 112 bytes in Rust
for scale and 48 for pressure. With platform calls they
reach 976 and 944 bytes respectively. The checker follows both
tasks to the queue and verifies the wake call on the scale path.
[Scale quality events](../firmware/rust/scale/quality.rs) use the same
classification in the recorder and the Bluetooth callbacks. The callback
submission path uses 224 bytes in Rust and 1,088 including the queue and wake.
[Live publication](../firmware/rust/scale/publication.rs) reaches 752 bytes
including the second wake after a changed snapshot.
The manager path includes [brew timer writes](../firmware/rust/scale/timer.rs),
tare submission and deadline selection. The separate manual tare admission
entry uses 96 bytes in Rust. Including the zero-wait queue send, it reaches
640 bytes in both images.
The manager releases the lock before writing to the radio or recording
the outcome. The 3,072-byte native entry allowance excludes the VM caller.

The [wake latch](../firmware/rust/wake.rs) reaches 576 bytes
when signaling a control, UI or scale event. The scale bound
includes the shot phase read. Waiting reaches 336 bytes
including the semaphore call. These bounds exclude the interpreter
and its binding frames.

The [UART supervisor](../firmware/rust/transport/lifecycle/port.rs) uses
368 bytes in Rust and 1,488 including platform calls.
The check reads the task creation arguments from the linked
[worker adapter](../firmware/native_transport/coffee_uart_lease.inc.h).
A parked worker reuses its original stack on every grant.

Each [UART worker](../firmware/rust/transport/worker.rs) uses
832 bytes in Rust and 2,080 bytes including the linked driver calls.
The check requires paths through command execution, route publication,
input processing, service, completion and the platform locks. Route
publication uses 64 Rust bytes.

Diagnostic build `20261219080114` failed the internal limit. The worker
kept its transfer, raw bytes and control event on the stack, reaching
1,568 bytes before platform calls. Each direction now has its own
[static buffers](../firmware/rust/transport/worker_adapter.rs),
using 1,184 bytes of static RAM in total. The worker claims them once
on entry. Build `20261219080549` still used 912 stack bytes. The
worker now calls the clock, frame, injection and shutdown handlers in
separate stack frames. Their temporary variables no longer contribute
to the parser's peak. The 880-byte internal limit, task allocations
and reserves are unchanged.

Diagnostic build `20261219082241` used 1,216 bytes in Rust. A write
could reach the full steam activation path while revoking a request.
[Revocation](../firmware/rust/transport/worker/transmit.rs) now checks the current
generation and withdraws steam without building an activation plan.
The worker releases route scratch space before parsing the next frame.

[Command submission](../firmware/rust/transport/submit.rs) uses
368 bytes in Rust and 800 including platform calls.
The linked check includes startup preemption, route publication,
pump notification and queue submission. The VM caller's live frames
are outside this bound.

The [run counters](../firmware/rust/transport/traffic.rs) use
32 bytes for a driver event, 48 for a run reset and
48 for a snapshot under the UART state lock. These are Rust
entry bounds. Worker paths include the FIFO and latency updates.
The snapshot bound excludes the binding and interpreter stack.

[Committing the run](../firmware/rust/client/workspace.rs) uses
64 bytes in Rust. The supervisor walk follows the stop-input
publication and invalidation on a cancelled start. Worker shutdown
uses 688 bytes in Rust and 1,088 including platform calls.
The check requires control revocation and wakeup. That path is
also charged within each worker and the supervisor. The workspace
table above includes the binding frame for both submission and stop.

The stop-input read uses 48 Rust bytes and reaches 192 with the state lock
and data-plane copy. The verifier checks the native entry against 880 bytes
and the entire handoff, including the caller's result buffer, against 3,072.

The [UART port owner](../firmware/rust/transport/lifecycle/port.rs)
runs within the supervisor's bound. The driver adapter reserves eight
event records in static storage for startup replay. One supervisor
uses this area and completes one port before configuring the next.
The verifier requires queue cancellation, drain checks and both
driver installation and deletion on the supervisor path.

The [UART history](../firmware/rust/transport/capture/history.rs) producer
and the telemetry handoff run on the same worker stack. The verifier
traces both record types through the capture lock and the queue send.

| Capture operation | Rust peak | Peak including platform calls |
| --- | ---: | ---: |
| Raw UART record | 448 | 1,312 |
| Control record | 464 | 1,328 |

The shared telemetry handoff contributes up to 912 bytes within those
paths. Reading the activity time uses 32 bytes under the data-plane
lock. The storage worker drains the diagnostic ring on its own stack.
The dequeue operation reaches 160 bytes including the capture lock.
Restoring or changing the capture setting uses 128 bytes in Rust.
The check includes PSRAM allocation, cleanup and NVS. Each
restore, read or write reaches 2,272 bytes at the native entry. These
operations have a 3,072-byte limit for the full native call. The
workspace must supply that space in addition to its live VM frames.
Reading the raw history counters alone reaches 192 bytes.

On cold boot the verifier checks the 16 KiB task allocation. The
`mp_task` and `coffee_machine_boot` frames retain 80 bytes when
[UART startup](../firmware/rust/transport/lifecycle/startup.rs) takes
the profile result. The Rust entry uses 160 bytes internally.
The complete call from that point, including both callers, uses
2,384 of 15,824 bytes. This includes allocation, capture
restore, the port reservation and supervisor creation. The new
supervisor has its own stack. Earlier LittleFS reads and hashing
are outside this bound. The profile decoder has a separate check.

| Boot operation | Peak including callers |
| --- | ---: |
| Restore capture preference | 2,384 |
| Claim UARTs | 272 |
| Create supervisor | 512 |
| Release UARTs on creation failure | 256 |

The verifier requires direct calls to all seven [platform operations](../firmware/native_transport/coffee_uart_boot.inc.h)
and to the capture restore entry. Each row includes the 32-byte
Rust boot frame. Reducing the recorded caller cost and the claim
total together fails the check even if the longest path is unchanged.

The [combined status reader](../firmware/rust/storage/status_adapter.rs)
uses 96 bytes internally and 192 bytes including queue and
clock drivers. The check requires the capture and data-plane locks
and rejects file access on this path.

The [storage health owner](../firmware/rust/storage/health.rs) copies the
current operation, errors and minimum free stack into the existing
status snapshot. Its error setter uses 144 bytes including lock
acquisition. The attachment path also charges the caller that formats
the startup failure. The verifier follows the worker separately through
status changes, UI notification and the low-stack warning.

The [resource pool](../firmware/rust/storage/resources.rs) can allocate
and release rows during boot. Including platform calls, preparation
uses 320 bytes and rollback uses 224. Sample submission reaches 144
bytes. Its only platform operation beyond memory copies is the
data-plane lock.
These bounds start at the native entries and exclude the VM.

The [recording consumer](../firmware/rust/recorder/cycle/events.rs) keeps
the deferred stop and recovered request in 168 bytes of task-owned PSRAM.
The following peaks include the entry itself. The right column also
includes the synchronous clock, queue and lock operations.

| Recording operation | Rust peak | Peak including platform calls |
| --- | ---: | ---: |
| Process a queued event | 784 | 1,264 |
| Drain a deferred stop | 768 | 1,248 |
| Recover a request | 816 | 1,296 |

The [queue producer](../firmware/rust/recorder/queue.rs) captures pump
state and loss information before releasing the data-plane lock. The
recorder passes scale invalidation flags directly and borrows pending
thermal samples until the queue copies them. These choices keep the
recovery and sensor paths within the same 880-byte budget.

The [storage worker](../firmware/rust/storage/delivery.rs) takes an
event and a separate loss snapshot from its existing PSRAM buffer.
The linked checks follow both the event and idle recovery paths to
SQLite admission and error reporting. The selected paths reach
3,712 bytes for a shot event and 2,640 bytes for loss recovery.

The [query worker](../firmware/rust/storage/query.rs) uses 800 bytes in Rust.
The platform walk reaches 1,440 bytes from this entry, including result
publication, PSRAM delivery and UI notification. The selected storage
path through query compilation reaches 2,656 bytes. All three paths
still require the [external limits](#storage-obligations).

The storage task's update worker uses 752 bytes internally and its
mount entry uses 432 bytes.
The checker verifies that activation and boot health
both reach the decision for missing boot metadata. It follows candidate
readback through the scanner and hash, and checks that confirmation
reaches journal persistence and boot marking independently of image copying.
The complete brew task has a separate
1,952-byte limit checked both internally and after the platform join.
Its peak is 1,840 bytes. The standalone cycle frame has its own 1,024-byte
ceiling.

[Flow debug settings](../firmware/rust/pump/state/capture.rs) have
a separate 3,072-byte native client limit for operations that can
access NVS. A restore uses 160 bytes internally and 2,272 with drivers.
A write uses 176 and 2,288 bytes, including the rollback path.
Reading just the live status uses 160 of the ordinary 880 bytes.
These limits exclude the caller's live VM and binding frames.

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
diagnostic variant. The tests below use the selected bundle for both
receipts. That keeps the evidence paired with its ELF after the workspace
has been reused for another variant.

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
COFFEE_BUILD_WORKSPACE="$bundle" COFFEE_BUILD_OUTPUT="$bundle" \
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

Firmware `20261219220845` was built from `94bc58d31d7e928886a3a48b7625f3bdb339612b`.

| File | SHA-256 |
| --- | --- |
| `micropython.elf` | `cbb18fa9786b60221f73aa4485806311c8775755afc4ee30fcc4b87466b15dd2` |
| `stack-checks/result.json` | `708dbdf8f09639688c6babfae0f18e5c16a26d55f136690a21abe4f9f3ced3d8` |
| `recovery.elf` | `c1f011b126c7f3eca8b4daa4ecd9f14a74da9a954211be6a729ed38d0df47ced` |
| `stack-checks/recovery/result.json` | `a590731bcaf1e2ba951ffd742c1df480863c0303e3c3f502a834878c782f168b` |

### Bluetooth diagnostics

Firmware `20261219220245` was built from `ee7184b42995b2a443055a5c7e81d6df5da7403a`.

| File | SHA-256 |
| --- | --- |
| `micropython.elf` | `851d1f00e76858b596207bb797ac62c6b9c1acbd962374f425bf88fc4f476c12` |
| `stack-checks/result.json` | `52e78f5433612467680fb4dba30e9d278fc5547be1d1a893d48e4e1c6a482538` |
| `recovery.elf` | `b2d13d00a4d60fed873944e4e68c673343a197b8b285b3928e9ee418b7e11d2c` |
| `stack-checks/recovery/result.json` | `f1088d7892ee475c96fc8651740ebceb2a98900bf81fc509945899d8f0770cd6` |
