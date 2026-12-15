# Machine runtime ownership

The CoreS3 runs one FreeRTOS application with a Rust static library. The
controller workspace can detach while the native workers continue running.
This guide identifies the mutation authority on each path and the boundaries
that still depend on C and C++.

| Path | Rust owns | Native code still owns |
| --- | --- | --- |
| [UART control](../firmware/rust/control/runtime.rs) | Private control state, typed programs, session authority, injection transitions and detach | Allocation, locking, FIFO access, command queues and MicroPython bindings |
| [Brew](../firmware/rust/brew/owner.rs) | FreeRTOS entry, command and cycle order, sole loan of pump scratch, validation and publication order | Snapshot copying, machine observation predicates, cycle body, candidate calculation around the Rust algorithms, field updates and notifications |
| [Port A](../firmware/rust/pump/port.rs) | FreeRTOS entry, bus and device lifetimes, pressure conversions and release order | Worker loop, interface selection, UART migration and [synchronous IDF operations](../firmware/native_transport/pump_port_idf.hpp) |
| [Telemetry](../firmware/rust/workers.rs) | FreeRTOS entry, loss acknowledgements, qualification deadline, dispatch and reconciliation order | PSRAM allocation, queue operations, state updates and publication |
| [Shot recording](../firmware/rust/transport/capture/recording.rs) | Selection and validation of enqueued heater commands, partial frames, loss and resynchronization | Sample attribution, persistence events, scale routing and thermal history |
| [Storage](../firmware/rust/workers.rs) | Batch order, retry and flush deadlines, activity and idle decisions | Storage task, queue payloads, optional work deferral, SQLite and filesystem transactions |
| [Display](../firmware/rust/display.rs) | Manual wake deadlines, redraw and overlay restoration policy, acknowledged layout generation | Local calendar, mailbox, signature comparison, rendering and panel I/O |
| [Scale timer](../firmware/rust/scale/timer.rs) | Bounded queue, cancellation priority, link validation, submission and receipts | NimBLE integration, manager task, shared snapshots and callback synchronization |
| [OTA and recovery](../firmware/rust/ota.rs) | Confirmation and recovery plans of at most eight operations | Validation of durable records, journal, flash, boot slot selection and restart |

## Invariants to preserve

- The device header exposes an incomplete control type. Startup allocates
  the byte count exported by Rust. Only the host witnesses use fixed opaque
  backing storage. Rust matches the program variant and its payload together.
  Detach refuses to clear the ledger over a live session or an in-flight
  injection. Closing a session preserves partially received stock frames.
- The brew task services at most one command before each control pass.
  A short critical section prepares the pump candidate. The lock guard drops
  before calculation. Publishing consumes a calculated candidate under a
  second guard and requires current observations, shot identity, request time,
  generations, revisions and override state. A stale read-only result can
  return status without publishing. The native adapters must still obey the
  same critical section and lifetime rules.
- Only a ready Port A may transfer. Its device tokens cannot be copied.
  Teardown first exits the ready state, then removes the ADC, removes the
  dimmer, deletes the bus and resets the pins. Each successful operation
  consumes one token. A failed operation retains the remaining work, including
  cleanup after a failed attachment. Reopening starts a new conversion.
- A telemetry turn consumes at most one queued input. It qualifies a cleaning
  chord only after the queue drains. Heater observations use the timestamp
  of the chunk containing the last byte. Each 64-byte chunk emits at most
  64 observations, including loss markers. A partial transmission discards
  any partial command.
- Storage retries a deferred flush without advancing its deadline. The display
  retains an OTA overlay until a replacement is acknowledged. Recovery
  replans from the durable phase after an interrupted operation.

## Verification and remaining risks

Run the [host and differential checks](firmware-build.md) and the
[linked stack checks](rust-stack.md). The host Port A tests inject failures
at driver boundaries and reject transfers after partial teardown. They do
not execute an ESP32-S3 interrupt. The retained panic from `20261212170300`
showed a null bus base in the I²C interrupt handler. Its writer remains
unknown. This change cannot establish that the panic is fixed.

Compared with the reviewed revision `ba305956`, the linked
Rust entry count grew from 193 to 204 in the standard build and from
203 to 214 with Bluetooth diagnostics. The new task and adapter entry
points outweigh the reductions in the device API. The counts come from
the per-image `entry_peaks_bytes` maps. The data plane still has 276
uses of `portENTER_CRITICAL(&s_lock)`, down from 278. These counts
describe source locations. Contention requires a device measurement.

The Rust guarantees depend on correctly initialized, aligned storage, valid
callback tables, exclusive mutable loans, synchronous driver completion and
no reentry or retained pointers beyond the agreed lifetime. Rust cannot
enforce those conditions inside C, C++, FreeRTOS or ESP-IDF.
Further conversion should move the remaining
long-lived brew and recorder state behind task-owned commands before
retiring their shared mutation paths. On hardware, compare repeated Port A
release and reacquisition, timeouts and active traffic under the same
workload while retaining the firmware identity and panic evidence.
