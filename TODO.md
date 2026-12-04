# Runtime optimization TODO

Created 2026-10-18. These are planned investigations and cleanup packages;
creating this list does not implement or deploy them. Update each item with its
decision, relevant commit and verification evidence before marking it complete.

- [x] OPT-01: Stack allocation optimizations and cleanup
- [x] OPT-02: Decoder unification and telemetry task cleanup
- [x] OPT-03: Configuration task cleanup
- [x] OPT-04: UART task simplification, retaining one forwarding task per direction
- [x] OPT-05: Minimal per-task CPU profiling

Start profiling before UART changes so comparisons have a baseline. Stack and
configuration cleanup can proceed independently. Decoder changes require an
explicit decision about which layer owns each remaining telemetry responsibility.

Acceptance checkpoint (2026-10-19): all five source packages are committed and
parent-reviewed. Firmware `20261019003930` (tag/source `38ef91d`) installed through
USB OTA and confirmed its exact release without a requested reset. Bundle
hashes, RTC layout and expanded exact-ELF stack guards pass. The cumulative
host suite passed 401 tests, with 109 focused tests and three browser gates
independently repeated by the parent. Production driver wiring is fixed in
`9877834` and `1b21868`. Disabled baseline `20261018133726` and corrected enabled
baseline `20261018221510` both confirmed through USB OTA and passed equivalent
65-second idle UART workloads with matching RX/TX counts and zero counted losses.
Five complete CPU snapshots, public recipe/shot-list queries and native target
acknowledgements succeeded on the enabled baseline. The final image passed a
70-second equivalent idle workload: 1,275 contiguous records, matching RX/TX
bytes, zero counted errors or losses, six complete CPU snapshots, public queries
and a same-target mirror acknowledgement. Forwarding p99 was 233 microseconds
in both directions, versus 216/220 on the enabled baseline; maxima were 410/438
versus 237/228. These single trials show a small latency increase, accepted with
the memory improvement; they do not establish worst-case bounds. The earlier
SPI cleanup fix and focused bulk-buffer change `df65a1f` are included. The latter
reclaims 58,160 bytes of static internal RAM; free heap after all checks is
70,563 bytes, with a historical minimum of 61,247 bytes. Machine power was
restored off; custom control stayed disabled and no extraction was performed.

## OPT-01: Stack allocation optimizations and cleanup

The storage startup repair already moved its 1,536-byte I/O scratch and large
telemetry history off-stack. Keep the storage stack at 8,192 bytes and its
2,048-byte minimum reserve until a new exact release ELF and live minima prove
a smaller reservation safe. The following are the compiled frames from the
installed 20261018120448 ELF (source 8ade4d9), measured before the OPT-01 edits:

| Function | Individual frame, bytes | Reason to inspect |
| --- | ---: | --- |
| `storage_task` | 32 | Entry wrapper around initialization and the long-running loop. |
| `storage_task_loop` | 64 | The earlier 2,432-byte figure predates the queue-helper split. |
| `storage_task_capture_batch` | 352 | Capture batch scratch is isolated from the outer loop. |
| `storage_task_shot_batch` | 2,032 | Event, loss-recovery and query work still share one compiled frame. |
| `storage_task_log_batch` | 288 | Log request scratch is isolated from the outer loop. |
| `coffee_uart_control_poll` | 1,648 | Fixed batch of 16 observations in a Python-facing binding. |
| `refresh_catalog` | 1,136 | Temporary log-file catalog. |
| `load_ota_record` (detailed) | 400 | Journal selection scratch; the wrapper is 64 bytes. |
| `coffee_uart_recipe_selected` | 1,088 | Recipe structure and 768-byte JSON buffer. |
| `coffee_uart_log_files` | 928 | Another temporary log-file catalog. |

These frames exclude nested calls. They are investigation targets, not proven
overflows. The baseline live storage minimum-free was 2,488 bytes; the transport
minimum-free was 3,024 bytes. See the OPT-01 progress log and evidence summary
for the exact ELF and frame extraction.

**Implementation status (2026-10-19):** source acceptance, exact-ELF stack
checks, USB OTA confirmation and the idle/query workload pass. The
implementation splits serialized shot event, loss and query batches, reuses
the existing PSRAM shot-query result for archive selection, and moves the three
large Python-facing binding buffers to per-call PSRAM scratch with an internal
heap fallback and exception-safe cleanup. The 8,192-byte storage reservation
is unchanged. The stack checker now guards selected frames and compiled owner
edges for catalog, shot queries, OTA and the 5 KiB Python bindings. The final
release ELF verifies binding frames of 128/128/192 bytes for log files, recipe
selection and control polling. The expanded guarded OTA paths retain at least 2,432 bytes
of the unchanged storage reservation. Final live storage minimum-free is 2,492
bytes; the transport worker minimum is 1,360 bytes. Retry/error branches have
host fault-injection coverage; live checks cover boot confirmation, catalog/log
reads and public queries. No stack reservation was reduced. The final RAM
comparison and its attribution limits are recorded in the linked evidence.

- Review large arrays, structures, copies and compiler inlining across native
  task entry points and Python bindings. Include storage retry, query, OTA and
  error paths, and bindings reachable from 5 KiB Python worker stacks.
- Prefer reusable scratch with a clear owner where operations are serialized.
  Use per-call allocation or synchronization where callers can overlap; do not
  replace thread-local scratch with an unsafe shared global.
- Extend compiled stack-budget checks beyond the known SQLite startup path.
  Compare complete relevant call chains and observed stack minimum-free values.
  Reduce stack reservations only when evidence supports the margin.

Done when: selected allocations have justified ownership/lifetimes, affected
call chains have verified budgets, and before/after internal-RAM costs and stack
margins are recorded. Moving a buffer off-stack alone does not reclaim the
task's reserved stack allocation.

## OPT-02: Decoder unification and telemetry task cleanup

The former Python/native duplication of built-in frame and bit-signal metadata
is removed by the generated schema views. Native telemetry still owns ADC-to-
temperature conversion, ordered machine transitions, snapshots, graphs and shot
recording; Python subscriptions decode ordered ring records for control and UI.

Decision: `firmware/protocol_schema.json` is the immutable authority for the
built-in frame layouts and shared button/light/heater/pump signals. The checked-in
Python rows and native descriptor table are generated by
`tools/generate_protocol_schema.py`; `--check` detects stale views. Runtime
Python custom registrations remain additive and cannot replace built-in names
or alter native control semantics. Native telemetry remains the ordered owner of
brew/steam/pump transitions, gaps, snapshots, graphs and shot recording; its
task stays because those operations still share one sequence and queue-loss
boundary.

Implementation status: source-side schema sharing and recorded-fixture checks
are implemented in the OPT-02 decoder-unification commit. `tools/test_protocol_schema.py`
compares Python and C decodes for 640 recorded Gicar/LCC frames and rejects
stale generated Python/native views; native control/parser/shot-recorder tests
preserve execution, transitions, gaps and output-frame behavior. The focused
127-test suite passed, and the combined firmware build passed. USB OTA and the
final idle workload now pass, including forwarding during the Python workload.

- Inventory duplicated framing, checksum, signal-decoding and state-transition
  logic. Assign one authoritative definition for each signal and transition.
- Keep deterministic forwarding and bounded frame execution native. Decide
  whether remaining consumers use Python-decoded values or native execution
  derived from the same definitions, without introducing Python calls into the
  forwarding path.
- Remove redundant decoding and then remove or narrow the telemetry task as its
  remaining responsibilities permit. Preserve ordered events, explicit gaps,
  original/output views, temperature offsets, shot timing and steam state.

Done when: recorded packet fixtures produce consistent signals and transitions
for control, browser, display and recordings, and each retained native/Python
responsibility is documented. Python pauses must not stall UART forwarding.

## OPT-03: Configuration task cleanup

Python owns durable target settings. The former `coffee_config` task only read a
legacy NVS fallback and completed a queue receipt after the caller had already
updated the native target mirror.

Decision: Python installs an available settings target before starting the native
data plane. If no Python profile was installed, the first data-plane start may
perform one synchronous read-only legacy NVS fallback before native workers are
created; it rechecks the profile flag after NVS I/O before applying the value.
Target updates now publish the mirror and a completed native kind-1 receipt
atomically in the caller. The Python settings-save worker and its durable config
job remain separate from this mirror acknowledgement.

Implementation status: the native mirror task, queue and their failure paths are
removed. Size-derived reclaimed costs are a 3,072-byte requested task stack and
64 bytes of queue item storage (depth 8 × 8-byte `TargetRequest` layout); the
FreeRTOS task-control-block and queue-control overhead are also gone. The
accounting-disabled ELF has a 348-byte TCB and an 84-byte queue control block,
giving 3,568 bytes of removed requested allocations before allocator overhead;
a live heap delta has not been measured. `tools/test_target_mirror.py`
checks target-profile precedence, read-only fallback/corrupt/missing/racing NVS,
pre-start rejection, repeated IDs, and concurrent receipt/value consistency;
Python tests cover absent/corrupt settings and distinguish durable save failure
from native mirror acknowledgement.
Combined firmware acceptance now passes, including startup and a completed
same-target mirror receipt at 94 degrees C. Failure and race semantics retain
their host-test coverage; no live settings corruption was injected.

- Remove the dedicated worker and queue; complete mirror-update receipts in the
  caller while preserving the public operation/receipt contract.
- Resolve the legacy NVS fallback and startup ordering explicitly. Ensure it
  cannot overwrite a target loaded from Python-owned settings.
- Update task/status/startup diagnostics and remove obsolete queue, readiness
  and failure handling. Keep durable-save acknowledgements distinct from mirror
  acknowledgements.

Done when: startup, target changes, persistence failures and existing clients
retain correct semantics, and reclaimed stack/task/queue memory is recorded.

## OPT-04: UART task simplification

Keep **one native forwarding task per direction**. The previous implementation
also had a command-injection worker and a lifecycle owner; the latter normally
blocks waiting for shutdown or faults.

- Each directional worker is the sole transmitter for its destination.
  Generated raw commands wake that worker through a per-direction queue and
  queue set, without requiring receive traffic. Raw enqueue still checks only
  direction and the 1..64-byte length bound.
- Preserve full-duplex independence, frame-boundary injection, ordering, control
  leases/authorization, cancellation, bounded waits and fault cleanup. Keep
  same-direction command FIFO; opposite directions may transmit concurrently
  and do not promise one global command order.
- Keep the lifecycle supervisor as the startup, stop and fault-cleanup owner.
  The per-direction workers continue servicing lease deadlines and discard
  queued receipts safely before they exit.
- Compare forwarding latency distributions and worst cases, lock waits, FIFO
  stalls, byte mismatches and overruns under concurrent UI/network/storage load.
  Treat affinity and priority changes as measured experiments.

Accepted implementation checkpoint (2026-10-19):
the lifecycle owner creates one depth-8 generated queue and one queue set per
direction; each existing forwarding task selects its UART-event or command
queue, so commands wake without RX and each direction keeps FIFO while both
directions can transmit concurrently. Startup/teardown mask all UART event
producers around bounded queue-set membership changes and restore the pinned
driver's default receive/error mask after successful startup. Admission remains
globally capped at eight queued commands, with eight available to one direction.
Queued/in-flight receipts stay pinned in the 16-slot ring and include bounded
`queue_to_tx_fifo_us` samples; status reports queued counts per direction.
Frame-boundary control injection, TX locks, lease checks, cancellation and
supervisor-owned cleanup remain in place. The requested 3,072-byte command
worker stack and its task are removed; two directional command queues and two
queue sets add allocations. Exact compiled layouts give a net reduction of
1,884 bytes in requested task/queue storage plus the static UART owner state,
before allocator overhead. The directional worker's individual compiled frame
remains 1,328 bytes. The final live transport minimum-free is 1,360 bytes and
storage minimum-free is 2,492 bytes. Host transport/control stress checks cover
FIFO, cancellation, cleanup and ISR membership races. Final USB startup,
quiescence during upload and idle power cycles passed. The live latency increase
and zero-error/loss results are recorded above; no generated command was injected
into the powered machine for this acceptance.

Done when: retained per-direction workers pass transport/control stress checks,
the simplification preserves lifecycle semantics, and measured transmission
stability and latency show no regression. Record task/memory changes and results.

## OPT-05: Minimal per-task CPU profiling

The inspected build disables FreeRTOS trace support and runtime statistics.
Existing operation-duration measurements include waits and cannot establish
per-task CPU share. The goal is execution-time accounting, without function
tracing or identifying what a task is doing at a particular moment.

- Enable the minimum runtime accounting needed and expose bounded, on-demand
  snapshots with task identity/name, accumulated execution time, interval length
  and CPU share. Distinguish the three Python workers despite their shared
  default `mp_thread` name.
- Calculate counter deltas over a stated interval. Include both idle tasks;
  define normalization across two cores and document interrupt-time accounting.
  Handle task creation/deletion, counter rollover and device resets explicitly.
- Keep collection infrequent, avoid formatting inside scheduler protection,
  and measure collection latency as well as counter-accounting overhead. Avoid
  unnecessary stack-watermark scans when only CPU counters are requested.
- Compare profiling disabled/enabled under representative load, recording added
  CPU cost and effects on worst-case UART latency and packet loss.

Done when: a reader can answer which tasks consumed what share of CPU over the
last measured interval, including idle capacity, with documented overhead and
no unbounded collection work in the forwarding path.

Accepted delivery includes the bounded kernel snapshot, on-demand health API,
worker role labels, and RX-read-to-TX-FIFO histogram. The linked evidence records
compiled accounting costs and the disabled/enabled comparison, including its
wall-time and attribution limits. Six complete final-image snapshots report
60–67 microseconds inside the kernel snapshot and 22.2–32.7 milliseconds for
native collection. The final interval contains 21 tasks, both idle tasks and all
three Python role labels. UART timing/loss was measured separately with profile
polling off. These measurements do not isolate accounting-only CPU overhead.

## Follow-up: runtime scheduling latency

- [x] Investigate idle workspace/main-thread CPU use and Python scheduling/GIL
  delay on firmware `20261019194610`. With the machine off, browser Save
  confirmations took 2.85/2.10 seconds, health GETs 1.42–2.48 seconds, and
  sampled async-loop lag 130–734 ms. A complete 31.19-second profile attributed
  26.68% of both-core CPU capacity to workspace and 2.67% to control; the
  interval includes probes and browser polling, so it does not establish a
  cause. A subsequent on-device probe found that 20 private, uncontended Python
  lock acquire/release pairs took 369–531 ms: this MicroPython port forces a
  scheduler yield on every unlock. Reduce repeated owner-local lock handoffs
  while retaining synchronization at cross-thread boundaries, then measure
  production subphases and actual lease-renewal gaps. See the
  lock scheduling diagnosis
  and the
  USB runtime acceptance.
  The committed owner/batch/UI optimizations are installed as `20261020042847`
  and boot-confirmed after USB OTA. All 494 host tests and compiled stack checks
  passed. The final armed-idle trace recorded 375 cycles: step median 64 ms,
  maximum 330 ms; cycle-gap median 166 ms, maximum 456 ms. See
  optimization acceptance.
- [ ] Finish runtime acceptance under an actual extraction: measure successful
  claim renewal gaps against the unchanged 500 ms lease. Idle arming/disarming
  and a no-op action probe do not validate shot-time actuation. Real renewal
  metrics remain null because no extraction was performed.
- [ ] Isolate remaining HTTP/state polling and serialization costs under UART
  traffic, including observation loss. Final armed health GETs still took
  2.91–4.48 seconds and the idle check accumulated 10 machine telemetry event
  gaps despite zero UART loss/error counters. Compare polling on/off and
  correlate gaps with control cycle timestamps before changing scheduling.
