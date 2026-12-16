# Machine runtime ownership

The CoreS3 starts nine distinct Rust task entries on FreeRTOS. Both UART
directions share one entry and take separate leases. The controller
workspace can detach while the workers continue running. Rust is built
as an allocation-free `no_std` static library. The platform allocates
queues, task stacks, PSRAM workspaces and driver objects.

## Where to follow a request

| Area and Rust entry | What that task decides | What crosses the platform boundary |
| --- | --- | --- |
| [UART supervisor](../firmware/rust/transport/lifecycle/supervisor.rs) and [workers](../firmware/rust/transport/worker.rs) | Session lifecycle, worker leases, forwarding, capture, command selection and cancellation | FIFO, pin routing, driver installation, task notifications and queue operations |
| [Brew](../firmware/rust/brew/runtime.rs) | Command order, cycle, thermal prediction, recipes, duty, stop and [pump decisions](../firmware/rust/pump/state/decision.rs) | Snapshot transfer, clock, shared machine state, publication and wakeups |
| [Pump](../firmware/rust/pump/port.rs) | Bus and device lifetime, startup, interface choice, calibration, retries, pressure and dimmer transfers | [IDF operations](../firmware/native_transport/pump_port_idf.hpp), UART handoff, preferences and status |
| [Scale](../firmware/rust/scale/manager.rs) | Request and callback batches, [GATT](../firmware/rust/scale/gatt.rs), sampling, timer, tare and deadlines | NimBLE host and callbacks, handoff ring, notifications and shared snapshots |
| [Telemetry](../firmware/rust/workers.rs) | [Frame assembly](../firmware/rust/ingress.rs), temperature, [heater history](../firmware/rust/meter.rs), loss handling, [shot records](../firmware/rust/recorder.rs) and summaries | Queue and clock operations, shared observations, snapshot publication and durable event handoff |
| [Storage](../firmware/rust/storage.rs) | Media and database scheduling, bounded batches, [write admission](../firmware/rust/storage/admission.rs), receipts, retries and deferred flush | SQLite statements, schema, query and JSON handling, file I/O, network upload and OTA operations |
| [Display](../firmware/rust/display/worker.rs) and [touch](../firmware/rust/display/touch.rs) | Wake, gestures, frame admission, layout, bindings, [drawing commands](../firmware/rust/display/canvas.rs), graphs, OTA overlay and shot sound | Mailbox, PSRAM buffers, M5 canvas primitives, metrics, panel, touch and audio hardware |

[OTA](../firmware/rust/ota.rs) runs on the storage path. Rust handles
record validation, selection and updates, release identity scanning, USB
activation and transaction decisions. The [recovery state machine](../firmware/rust/ota/recovery.rs)
chooses the next boot action from the last result. A corrupt USB authority
blocks fallback to the SD journal. The [C executor](../firmware/recovery/main/recovery_main.c)
performs the action and returns its result. Main-image request processing,
flash writes, partition operations, image verification and restart still
involve C or C++.

## Lifetime rules

- The device header exposes an incomplete [control type](../firmware/rust/control/runtime.rs).
  Rust pairs a program with its payload and handles interpreter detachment.
  Detachment preserves a live session and in-flight injection. Closing
  a session preserves partially received stock frames. Workers return their
  lease and park between sessions.
- Brew services at most one command before the next cycle. The pump
  candidate borrows one exclusive workspace. Preparation and publication
  hold separate short locks. Calculation runs between them. Publication
  checks shot identity, request, observations, generations, revisions and
  override state again, preserving concurrent edits and acknowledgments.
- Only a ready Port A can transfer. Teardown exits that state first, then
  releases the ADC, dimmer, bus and pins in order. A successful release
  consumes the corresponding token. A failed operation retains the remaining
  work for retry. A reopened ADC starts a fresh conversion.
- The telemetry consumer owns the 1,024-sample heater ring. Other tasks
  receive a projection. A frame uses the timestamp of its final chunk.
  Storage takes its context once and drains up to four capture records and
  four shot events per pass. It checks database readiness after each write.
  Event and loss receipts can reuse the same aligned scratch because the
  previous borrow has ended.
- The display retains an acknowledged signature and overlay until the
  replacement is accepted. A failed mailbox read cannot wake a blank panel.
  The panel and mixer execute on separate stacks.

## What still depends on native code

The controller workspace and browser workspace retain their interfaces.
The MicroPython bindings, task creation, shared data plane, SQLite and OTA
services, network receiver, pending-image watchdog and asynchronous SDK
workers still contain native logic. The types protect Rust-side lifetimes.
The adapters must supply initialized, aligned storage and valid handles,
preserve exclusivity, and avoid reentry or retaining a borrowed pointer
after return. A bounded command count alone gives no latency guarantee.

| Measure | Reviewed `ba305956` | This revision |
| --- | ---: | ---: |
| Rust source lines | 11,863 | 32,251 |
| C/C++ source and header lines | 61,201 | 49,119 |
| Data-plane `portENTER_CRITICAL(&s_lock)` sites | 278 | 256 |
| Linked Rust entries, standard / diagnostic | 193 / 203 | 175 / 182 |

Line counts cover tracked `.rs`, `.c`, `.cpp`, `.h` and `.hpp` files in
`firmware/rust`, `firmware/native_transport` and `firmware/recovery`,
excluding the embedded shot sound. The lock count covers `data_plane*`.
These counts show how much native integration remains. They say nothing
about lock contention or execution time.

## Verification

Run the [host and differential checks](firmware-build.md) and
[linked stack checks](rust-stack.md). The host Port A tests inject failures
at driver boundaries and reject transfers after partial teardown. The panic
from `20261212170300` involved a null bus base in the I²C interrupt handler.
The writer remains unidentified. No hardware run has established that the
panic is fixed.

Before release, exercise repeated Port A release and reacquisition, timeouts,
VM restarts, live forwarding, display and database activity during shots,
and OTA interruption and rollback. Record firmware identity, task high-water
marks, internal heap and largest block. Use `tools/profile_runtime.py` with
matched idle and active workloads for whole-cycle and tail latency comparisons.
