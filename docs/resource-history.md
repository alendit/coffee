# Persistent resource history

The existing storage task records a bounded resource history independently of
UART capture rotation. It writes JSONL to
`resource-history.jsonl` and `resource-history-previous.jsonl` in
`/sd/coffee-logs`. The two-file ring has an 8 MiB combined budget, separate
from the capture ring's 100 MiB budget. It retains at most 16 capture entries
plus the two resource files in the shared log catalog.

The controller admits a sample after storage becomes ready, after the first
completed BLE initialization or later stable BLE state changes, and every
300 seconds. BLE changes coalesce for at least 30 seconds. Admission copies a
bounded JSONL row into two PSRAM buffers of 2,050 bytes each (4,100 bytes
total); only the queue handles and control blocks use internal heap. The storage
task owns all file rotation, tail recovery, flush, and sync work. A full
mailbox or storage error increments visible drop/error counters. A reset-truncated final row is closed
with a newline before appending; an offline reader reports and skips it if its
JSON was incomplete.

Rows include firmware version, release ID, profile revision, the existing
runtime ID, and a separate 128-bit random boot nonce. The HTTP runtime ID
protocol is unchanged. If the random source is unavailable, `boot_id` is null
and the offline analyzer isolates each such row rather than combining CPU
counters across sessions. Rows also include monotonic uptime and UTC validity;
internal heap and native PSRAM free/minimum/largest blocks; MicroPython GC
reported free/allocated bytes; machine/BLE/Wi-Fi workload; control iteration
timing/overruns and its
configured worker stack; and raw FreeRTOS task counters plus stack high-water
marks for control, workspace, display UI, and the native `coffee_storage` task
when available. Xtensa `StackType_t` is one byte, so stack high-water values
are bytes. Unknown values remain `null` or are marked unavailable. The native
heap and MicroPython GC counters overlap. In the pinned MicroPython build,
automatic split-heap support makes `gc.mem_free()` include both unused space
in existing GC pools and the largest native heap block available for a new
pool. Do not add this value to native PSRAM free bytes or interpret
`gc.mem_alloc() + gc.mem_free()` as the currently reserved GC arena. Allocated
Python objects and existing GC pools occupy part of native PSRAM; GC metadata
also consumes space outside the object pools. See the
machine-on memory snapshot
for a measured example and its limits. PSRAM scans use a
resource-only native accessor; ordinary `data_status()` polls do not perform
them. CPU counters are raw per-task totals. The offline report computes CPU
usage only between adjacent, globally sequence-ordered samples with matching
firmware, boot, workload, task IDs, task-list generation, and counter format.
It rejects workload transitions, sequence gaps, missing tasks, resets, and
format changes instead of bridging them. Valid CPU totals are normalized by
their actual valid interval duration and reported as one-core and all-core
shares. `comparable` is false if any interval in that workload group was
rejected, while valid sub-window totals remain separately identified. Samples
are low-frequency; no unobserved transient workload between samples can be
ruled out. Stack high-water marks are cumulative since task start, not
workload-specific stack use.

`producer.collector_only_us` measures provider collection. The next admitted
row records the previous complete producer/admission duration and its maximum,
including serialization and bounded native queue admission. SD append/sync
duration is a separate `logging` measurement. The report groups prior-cycle
producer durations by firmware and boot because a cycle may straddle a workload
transition.

Fetch the two retained files with the controller config and its private token:

```sh
python tools/resource_history.py fetch \
  --config .local/workspace.json \
  --output .local/resource-history
```

Compare exported files offline:

```sh
python tools/resource_history.py analyze \
  .local/resource-history/resource-history.jsonl \
  .local/resource-history/resource-history-previous.jsonl
```

The report groups samples by firmware, boot, and workload; lists internal,
PSRAM, GC, and control-stack minima; and reports comparable task CPU-counter
deltas. It also reports serialized row sizes and estimates retention from the
observed byte rate. That estimate changes with transition frequency and
workload. The production row builder emits 1,703 bytes for the representative
host sample and 1,996 bytes with the 128-bit boot nonce, producer duration
fields, maximum-width counters, and longest current BLE stage, using compact
JSON. At a 300-second steady
cadence, the representative row size is about 479 KiB/day, or about 17 days
per 8 MiB before transition samples; these are estimates, not retention
guarantees. The device's `ujson` output is compact. The 2,048-byte row limit is
enforced at both Python and native admission. The first machine-off device
export on firmware `20261025101855` has 1,692–1,719-byte rows. Its longest
observed SD write is 263,134 microseconds, reported separately from producer
admission and control execution. Four rows span two boot identities and
preserve the measured 9,724-byte minimum control-stack reserve across the
reset. See the device evidence
for workload limits and reproducible stack probes; rotation and matched
active-machine performance remain unverified.

The control worker is configured with a 10 KiB stack. Its startup constant also
supplies the resource row's configured size, so the log does not keep a separate
stack-size literal. The earlier 16 KiB run observed a 6,660-byte peak under a
policy callback compiling eight steps and all manual command paths. That peak
left 3,580 bytes when repeated on the smaller allocation in Wi-Fi-deployed
firmware `20261025110810`, including MicroPython's 1,024-byte guard. The periodic
resource row independently persisted that reserve and the 10,240-byte
configuration; see the 10 KiB device evidence.
Arbitrary callbacks and active-machine traffic require their own validation;
a cumulative high-water mark describes the exercised workload.
