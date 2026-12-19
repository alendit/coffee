# Machine runtime ownership

The CoreS3 starts eleven distinct Rust task entries on FreeRTOS. Both UART
directions share one entry and take separate leases. The controller
workspace can detach while the workers continue running. The `no_std` library has
no Rust allocator. The platform allocates queues, task stacks, PSRAM
workspaces and driver objects on request.

Before the interpreter starts, the [platform](../firmware/native_transport/coffee_uart_boot.inc.h)
reads the hardware profile and passes its result to [Rust](../firmware/rust/transport/lifecycle/startup.rs).
A missing or invalid profile stops UART startup. Rust requests the
control core, event group and locks, then restores capture settings.
It reserves both ports together and makes the pair available before
starting the supervisor. The supervisor may be running when the
creation call returns. Only a failed launch releases the native
reservation. Session cleanup returns the pair to the same supervisor,
so the workspace cannot take a port between retries.

[Data-plane startup](../firmware/rust/boot.rs) runs on the attaching
thread. Only one caller can enter at a time. Rust binds the queues before
the storage task can run and publishes them to producers only after a
successful launch. If the launch fails, Rust withdraws the history rows
and queue handles. The [startup adapter](../firmware/rust/boot_adapter.rs)
deletes each queue before freeing its backing array.

After storage starts, the next phase retains the brew and telemetry
buffers until their respective workers take ownership. A failed gate,
reader or display launch leaves the next attempt at that phase. A touch
failure leaves input unavailable. A failed pump launch is recorded by the
pump owner. Neither failure repeats the storage or telemetry launch.

Before storage publication, Rust installs the temperature targets and
initial recipe, marks readings unavailable until data arrives and sets
the queue capacity. A workspace reattach preserves those live values.

The [brew observations](../firmware/rust/brew/observations.rs) carry the
machine power timestamp alongside the sensor input. The preheat worker
reads both from a single locked projection. A cold start clears both.

[Pump startup](../firmware/rust/pump/state/startup.rs) initializes the drive
once and remembers an idle transition even if the worker has no handle yet.
When the handle arrives, a pending shot, reset or safe idle state requests
a wake. A failed task creation leaves the drive unavailable. The worker
takes the current shot, override and input snapshot under the publication
lock and reads the clock after releasing it to check freshness.

The [scale manager](../firmware/rust/scale/manager.rs) checks the startup
deadline between NimBLE initialization and host creation. If the timer
expires while a driver call runs, the late result cannot restart the
failed session. The [lifecycle owner](../firmware/rust/scale/lifecycle.rs)
keeps the stage, pending connection generation and retry deadline under
one lock. The [adapter](../firmware/rust/scale/lifecycle_adapter.rs)
copies the status for the workspace and releases the borrow before the
next platform operation.

The [lifecycle](../firmware/rust/scale/lifecycle.rs) stores the dialed
address separately from the remembered device. Only a successful completion
for the current generation can attach a peer. Disconnect clears that peer
while preserving the saved device for reconnects.

The [notification ring](../firmware/rust/scale/handoff.rs) is private
Rust storage. A full ring retains older samples. The manager detaches
the loss interval once under the pipeline lock. Separately, a missed
critical callback signals recovery and records a time interval under
the BLE owner lock. Consuming the recovery signal leaves the interval
available for the shot record. Advertisement drops do not trigger recovery.

The [callback handler](../firmware/rust/scale/manager/callback.rs)
checks the handle, generation and disconnect fence against a detached
snapshot before routing negotiation, discovery, subscription, timer
and tare completions. A peer MTU also needs matching ATT channel and
size evidence. Timer and tare writes recheck the link under the owner
lock before publishing a receipt. The [link replay](../tools/native_transport/test_scale_link.c)
delivers raw callbacks, including a reused handle and an old generation.

[Discovery](../firmware/rust/scale/lifecycle/discovery.rs) keeps up to
eight candidates and the saved device. The scan callback carries the
generation assigned when NimBLE started the scan. A late advertisement
or completion cannot update a later scan. An automatic scan connects
only after completion and requires both address type and bytes to match.
A manual scan leaves the list available for selection.

The workspace reserves one scan or selection under the owner lock.
A full queue releases that reservation and preserves the previous device.
A disconnect can resume a request waiting for termination, while a
request still in the queue stays there until the manager consumes it.
The [Rust manager](../firmware/rust/scale/manager/link.rs) handles host
synchronization, scan duration and generation, the local address type,
device selection and connection attempts. It distinguishes a rejected
dial from a later failure callback and ignores stale completions.
[Discovery](../firmware/rust/scale/gatt.rs) publishes each phase before
calling NimBLE. Once subscribed, the manager records stream readiness
before requesting diagnostic readback. Timer expiry cancels the command
and requests termination once for the matching connection. The manager
releases the lock before calling NimBLE or the recorder.

The [connection owner](../firmware/rust/scale/lifecycle/link.rs) keeps
the live reading, handle, generation, disconnect and termination flags,
GATT phase, characteristic handles and stream timestamp together. Handle
zero is valid. A matching disconnect fences publication before queue
delivery. A late callback for an earlier generation cannot detach a new
connection using the same handle. The owner chooses when to terminate,
wait or retry. It derives the timer's readiness from the same link under
the BLE lock. [Connection replay](../tools/native_transport/test_scale_discovery.c)
covers handle reuse, stale callbacks, cleared GATT state and capped retries.
The link keeps early ATT MTU evidence through a matching connection.
Duplicate events preserve the original timestamp. Disconnect fencing
clears the evidence before the handle can be reused.

The [probe owner](../firmware/rust/scale/probe.rs) keeps the last result,
MTU and descriptor snapshots. The binding holds the owner lock through
request validation and nonblocking queue submission. Only a successful
enqueue commits the new ID. A pending probe interrupted by disconnect
becomes unknown and requires another explicit request. Late completions
must match the pending request, handle and generation.

A subscription admits a single diagnostic descriptor read. The driver
copies at most two bytes and reports the full length. Rust keeps the
first matching value or failure and ignores the trailing empty callback.
A read in progress also blocks a conflicting tare or diagnostic probe.

The [timer adapter](../firmware/rust/scale/timer/adapter.rs) holds the
brew timer and its eight-event queue in Rust. The manager drains events
and prepares a write in one critical section. A queued end can cancel
an unsent start. Manual and automatic tare commands share the same
[admission rule](../firmware/rust/scale/tare.rs). A full queue preserves
the previous disposition. The manager releases the lock before reporting
submission and sending the six command bytes to NimBLE. It selects the
next wake from retry, verification, timer, MTU and diagnostic deadlines. The
[timer replay](../tools/test_bookoo_scale_timer.c) fills the queue before
machine end, rejects stale disconnects and checks that a timed-out write
cannot be completed by a late receipt.

The [ATT trace](../firmware/rust/scale/trace.rs) owns capture IDs,
deadlines, connection identity and the cursor for each detached page.
The binding allocates zeroed PSRAM once outside the radio lock. Rust
reserves a slot under the lock and lends only that packet's payload
to the NimBLE copy. A writer prevents rearming even after a stop.
The [packet replay](../tools/test_bookoo_att_trace.c) checks allocation
retry, truncation, expiry, full buffers, late completions and page
visibility before and after the write result arrives.

The [notification counters](../firmware/rust/scale/lifecycle/notification.rs)
survive reconnects. Rust checks the generation, handle, characteristic and
buffer before accepting data. It records copy and queue failures separately.
NimBLE copies the packet after dropping the owner lock.

[Brew startup](../firmware/rust/brew/runtime/mail.rs) admits one
launcher at a time. Rust acquires the event batch, management mutex
and worker in order. A failure releases only the resources acquired
on that attempt. FreeRTOS may run the worker before creation returns.
Completing startup preserves any status the worker already published.
The [workspace](../firmware/rust/client/workspace.rs) uses a static
reset command. A zero wait still probes the receipt once. A timeout
leaves the request with the worker until it completes.

[Brew commands](../firmware/rust/brew/runtime/mail.rs) carry a client epoch.
Revocation fences a delayed arm command. The [UART receipt ring](../firmware/rust/transport/receipts.rs)
reserves the ID before unlocking for submission and accepts only the first
terminal receipt, including a completion before the submitter returns.
The same owner tracks outstanding submissions, queued commands, the
active ticket on each port and overlapping control claims. A returning
submitter retains its slot across a client change until it acknowledges
the handoff. The next client cannot read the previous result.

The [UART supervisor](../firmware/rust/transport/lifecycle/port.rs) allocates
the start and completion semaphores before spawning each worker. If
creation fails, it frees the semaphores it allocated. A parked worker
waits for its next grant across session cleanup. A timed-out join keeps the grant
and both queues intact. Command admission reads the published worker
mask under the same lock as the queue handles.

The [control core](../firmware/rust/control/mod.rs) derives both UART
routes while it still holds the control lock. Rust publishes them together
under the shorter state lock. Startup priming can inspect the reply port
without claiming its output. Each [directional worker](../firmware/rust/transport/worker.rs)
checks ownership when it takes a ticket and again after priming cleanup.
During continuous input, it checks the queue after every forwarded chunk.
On shutdown it waits for submissions and cancels queued commands before
giving the driver back.

The [supervisor](../firmware/rust/transport/lifecycle/port.rs)
tracks command and event membership separately for each port. It
masks interrupts and retains up to eight events across nine attempts
to join the queue set. It replays them in order before enabling the
configured receive thresholds. A failed install never publishes the
event handle returned on the error path. Shutdown waits for submitters,
cancels queued commands and retries a raced removal up to four times
per cleanup pass. A retry preserves each successful removal and avoids
counting flushed input twice. The [driver](../firmware/native_transport/coffee_uart_port.inc.h)
holds the FreeRTOS handles and the temporary event records.

The [receive path](../firmware/rust/transport/worker/input.rs) forwards
stock bytes in order, flushes them before a control frame and rechecks
steam mode before authorizing an edit. A queued injection consumes the
completed frame's boundary ID. Its receipt uses the actual FIFO count.
The worker reuses the event buffer only after publishing completion.
Expiry and shutdown share the same service path. A partial pump-off
cancels the waiting command and leaves cleanup pending for retry.

[Submission](../firmware/rust/transport/submit.rs) preempts startup
priming under the control lock and wakes the pump after unlocking.
Rust reserves a ticket with the worker and queue snapshot under the
state lock. The queue copies the bytes after the lock is released.
[Transmission](../firmware/rust/transport/worker/transmit.rs) takes
the target lock before checking authority. Rust handles short writes
and records the number of bytes accepted before unlocking. A lock
timeout records zero accepted bytes. The driver reports FIFO progress
and supplies the clock. The [run counters](../firmware/rust/transport/traffic.rs)
track bytes, errors, loss, worker stack margins and receive-to-FIFO
latency. Both workers update them under the UART state lock. The
binding copies one snapshot before building the Python result.

The [UART run](../firmware/rust/transport/run.rs) owns the generation,
startup phase and first worker fault. A stop cancels a pending start.
Only the next supervisor attempt clears the fault and resets the counters.
The [handoff](../firmware/rust/client/workspace.rs) invalidates stop input
before revoking control. Rust copies the active session under the control
mutex, releases it while brew unwinds and checks the session again
before closing it. The worker wake follows receipt synchronization.

A workspace can attach while a UART retry is in progress. The supervisor
and workspace check one another under the state lock. Neither holds it
while publishing the clock and capture cutoff. The [observation cache](../firmware/rust/brew/observations.rs)
rejects an older handoff before it can erase a live snapshot. Serial
comparison assumes fewer than 2³¹ UART generations elapse during one
handoff. A new workspace on the same run gets a fresh epoch. Reads check
the run before and after the data-plane copy.

[Client admission and revocation](../firmware/rust/client/workspace.rs)
run on the calling thread. The binding supplies fixed-size workspace
and profile IDs. Rust reserves the client, restores capture, binds the
identity and checks the committed UART generation while publishing the
installed client. A failed data start withdraws the identity and cancels
stop input. A missing brew worker still allows a data-only workspace.
The binding logs a task creation failure once, after cleanup and
attachment.

Detach withdraws authority before revocation or any blocking reset.
A reset timeout leaves replacement disabled and preserves the request
ledger. After reset succeeds or brew reports that it is unavailable,
Rust releases pump control, waits for pending transmissions, clears
control under its mutex and retires receipts under the UART state lock.
The UART run and any partially forwarded stock frame survive detach.

Rust owns the current client and remembers the last control session ID
after the VM detaches. [Control admission](../firmware/rust/control/admission.rs)
checks the identity fields, generation and lease before replacing the
request ledger. The open and the ledger change share one lock. A rejected
open preserves the current session's receipts.

The [machine identity](../firmware/rust/identity.rs) stores fixed copies
of the runtime ID and three revisions. Replacing the runtime cancels its
queued display wake, invalidates the learning state and resets the pump
model under the same lock. The binding wakes the pump worker after
releasing it. Updating metadata for the same runtime preserves its wake
and model. The recorder pins identity and recipe together at shot start.
The log writer takes a separate copy before encoding each record.

## Where to follow a request

| Area and Rust entry | What that task decides | What crosses the platform boundary |
| --- | --- | --- |
| [UART supervisor](../firmware/rust/transport/lifecycle/supervisor.rs) and [workers](../firmware/rust/transport/worker.rs) | Session lifecycle, worker leases, forwarding, capture, command selection and cancellation | FIFO, pin routing, driver installation, task notifications and queue operations |
| [Brew](../firmware/rust/brew/runtime.rs) | Command order, cycle, thermal prediction, recipes, [heater and valve ownership](../firmware/rust/control/brew.rs), duty, stop and [pump decisions](../firmware/rust/pump/state/decision.rs) | Lock and clock operations, shared observations, queue delivery and wakeups |
| [Pump](../firmware/rust/pump/port.rs) | Bus and device lifetime, startup, interface choice, calibration, retries, pressure, dimmer transfers and [flow capture](../firmware/rust/pump/state/capture.rs) | [IDF operations](../firmware/native_transport/pump_port_idf.hpp), UART handoff, PSRAM allocation and NVS reads and writes |
| [Scale](../firmware/rust/scale/manager.rs) | [Startup and reconnects](../firmware/rust/scale/lifecycle.rs), [device selection](../firmware/rust/scale/lifecycle/discovery.rs), notification ring, loss accounting, request and callback batches, [GATT](../firmware/rust/scale/gatt.rs), sampling, timer, tare, deadlines and [live publication](../firmware/rust/scale/publication.rs) | NimBLE host and callbacks, diagnostic probes and event delivery |
| [Telemetry](../firmware/rust/workers.rs) | [Frame assembly](../firmware/rust/ingress.rs), [cleaning](../firmware/rust/recorder/cleaning.rs), [shot timer](../firmware/rust/recorder/cycle.rs), [sensor handoffs](../firmware/rust/recorder/handoff.rs), [snapshot generation](../firmware/rust/recorder/projection.rs), [heater history](../firmware/rust/meter.rs), [queue admission and loss tracking](../firmware/rust/recorder/queue.rs), [shot records](../firmware/rust/recorder.rs) and summaries | Queue operations, clock reads and snapshot publication |
| [Storage](../firmware/rust/storage/task.rs) | [SD card lifetime](../firmware/rust/storage/media.rs), [health](../firmware/rust/storage/health.rs), [capture logs](../firmware/rust/storage/logs.rs), [resource history](../firmware/rust/storage/resources.rs), database scheduling, [SQLite lifetime and transactions](../firmware/rust/storage/database.rs), [schema upgrades](../firmware/rust/storage/schema.rs), bounded batches, [delivery and recovery](../firmware/rust/storage/delivery.rs), [event admission](../firmware/rust/storage/admission.rs), [staged writes and finalization](../firmware/rust/storage/admission/execution.rs), [workspace queries](../firmware/rust/storage/query.rs), [job receipts](../firmware/rust/jobs.rs), retries and deferred flush | SQLite and VFS calls, file I/O, network upload and OTA operations |
| [Upload receiver](../firmware/rust/ota/stream.rs) | Queue and buffer lifetime, receiver start and join, block leases, prefix, byte count, deadline, cancellation and terminal receipt | Socket I/O, PSRAM, task and queue operations |
| [Boot watchdog](../firmware/rust/ota/watch.rs) | Trial latch, candidate state checks, elapsed time and timeout action | Partition state, clock, panic record and restart |
| [Display](../firmware/rust/display/worker.rs) and [touch](../firmware/rust/display/touch.rs) | Wake, rotation, touch history and gestures, panel counters, frame admission, [model and navigation](../firmware/rust/display/projection.rs), [UI publication](../firmware/rust/display/mailbox.rs), [screenshots](../firmware/rust/display/capture.rs), layout, bindings, [drawing commands](../firmware/rust/display/canvas.rs), graphs, OTA overlay and shot sound | PSRAM allocation, M5 canvas primitives, panel, touch and audio hardware |

The [wake latch](../firmware/rust/wake.rs) combines control, UI and
learning events until the client consumes them. Scale changes wake the
client during a machine shot or its tail. The [scale publisher](../firmware/rust/scale/publication.rs)
checks readiness, the disconnect fence and the connection generation under
the radio lock. It compares detached snapshots and signals after release.
The [tare state](../firmware/rust/scale/tare/adapter.rs) is private to
Rust. Admission, write receipts and verification use the same radio
lock. A newer zero-weight sample must match the receipt generation.
The platform supplies the timeout code and cannot retain a pointer
to the pending command. A completed fit records its
learning bit under the data-plane lock and signals after release. The
adapter only reads the phase, checks semaphore availability and performs
the wait or signal. The combined replay uses the same latch, including
an immediate client read when a query completes.

[OTA](../firmware/rust/ota.rs) runs on the storage task. Its
[consumer](../firmware/rust/ota/update_adapter/slot.rs) keeps the active
writer and command descriptor in a single 320-byte PSRAM slot. Each
turn takes at most one command. The writer owns the open file, hash
and release scanner across turns. No request or scratch borrow survives
a turn. On mount,
[the Rust owner](../firmware/rust/ota/usb/authority.rs) publishes the NVS
record and recovery diagnostics together. Only explicit absence permits
the [SD journal](../firmware/rust/ota/journal.rs) to take over.
The [record reader](../firmware/rust/ota/usb/nvs.rs) checks type, size
and checksum. Losing a record after its size was read counts as a failed
read. The [file protocol](../firmware/rust/ota/media.rs) checks both
journal copies, exact lengths and checksums, then verifies each new
generation by reopening the file after sync. Recovery uses the same code.
At startup, [trial admission](../firmware/rust/ota/usb/trial.rs) checks
the running release before attaching candidate identity to a crash.
The [watchdog](../firmware/rust/ota/watch.rs) starts a separate deadline
for a pending image. A failed launch or missed deadline initiates restart
after the diagnostic call returns, even if the timeout record could not
be saved. The deliberate trial hold can only announce and sleep.
The [dual-slot installer](../firmware/rust/ota/usb/install.rs) rechecks
the queued generation, digest and embedded release before boot selection.

The [recovery entry](../firmware/rust/ota/recovery.rs) confirms recovery
before writes. [Board setup](../firmware/rust/ota/board.rs) programs the
rails and verifies LCD release before mounting the SD card. A single
[diagnostic session](../firmware/rust/ota/report.rs) follows the boot
through both transfer paths. It preserves the failure phase and warns
once below 2,048 free stack bytes. Diagnostic storage is optional.
Only a missing update authority permits the SD path.

[Dual-slot rollback](../firmware/rust/ota/usb/recover.rs) commits intent
before erasing the main partition. The [transfer](../firmware/rust/ota/usb/flash.rs)
hashes only image bytes and pads the final flash write. A failed
candidate write or boot selection follows the same rollback path as a
reset while pending.

[SD recovery](../firmware/rust/ota/sd.rs) borrows the same 16 KiB block.
The [image verifier](../firmware/rust/ota/image.rs) checks segment bounds,
checksum, appended hash, journal digest and embedded release in one pass.
An unfinished OTA handle aborts on drop. Finalization consumes it even on
error. The transaction verifies the partition before selecting it for boot.

## Lifetime rules

- The device header exposes an incomplete [control type](../firmware/rust/control/runtime.rs).
  Rust pairs a program with its payload and handles interpreter detachment.
  Detachment preserves a live session and in-flight injection. Closing
  a session preserves partially received stock frames. Workers return their
  lease and park between sessions.
- [Brew control](../firmware/rust/control/brew.rs) acquires and renews
  the heater, pump, valve and button leases. A renewal must still match
  the claim token after a concurrent release and reacquisition by the
  same owner. The [program](../firmware/rust/control/program.rs) carries
  the active window and cleaning handoff.
- [Status reads](../firmware/rust/storage/status_adapter.rs) sample the UART
  history and shot queue before taking the data-plane lock. The recipe
  request, storage health, log catalog, resource and telemetry counters
  are copied during one critical section. The clock and telemetry queue
  depth are sampled afterwards. Display staleness follows availability,
  so an unchanged layout can remain visible across a client restart.
- [Diagnostic history](../firmware/rust/transport/capture/history.rs)
  assigns a sequence to every accepted UART record under the capture
  lock. The storage worker can drain the raw history across client and
  UART restarts. Enabling logging allocates one 9,736-byte PSRAM ring.
  Configuration is published after the NVS commit. Disabling discards
  queued records and retains the allocation, peak and loss count.
  A full ring drops only the diagnostic copy. The producer releases
  the capture lock before it updates activity or sends to telemetry.
- [UART capture](../firmware/rust/inbox.rs) records the observation time under
  the data-plane lock before trying the telemetry queue. A nonempty
  frame counts as activity even if the queue is full or absent. The
  display, status reader, update admission and activation all read that
  same time. Forwarding before subscription does not count as a dropped
  record. Once subscribed, a refused send counts once.
- [Event subscriptions](../firmware/rust/transport/capture/subscription.rs)
  retain the cursor, gaps and edge baseline. The binding converts a
  detached record into a VM object after the borrow ends.
- The [recipe owner](../firmware/rust/brew/recipes.rs) separates what the
  user selected from the program pinned at request time and the recording
  that is still live. [Brew delivery](../firmware/rust/brew/recipes/delivery.rs)
  reserves a stop and snapshots pump progress under the owner lock.
  It releases the lock before sending. A reserved stop survives a full
  queue. A duplicate cannot enqueue another one while it is pending.
  The [recorder](../firmware/rust/recorder/cycle/events.rs) checks the
  request ID and execution timestamp before taking the shot timer.
  Recovering an earlier stop leaves the next request intact. The recorder
  keeps detached events in its task's PSRAM while flushing scale readings.
  [Shot creation](../firmware/rust/recorder/start.rs) pins the recipe
  and metadata together, reads the clock outside the lock and leaves
  the UTC date unset when the clock is unavailable.
- Brew services at most one command before the next cycle. The
  [pump owner](../firmware/rust/pump/state/owner.rs) keeps the drive,
  model, learning history, fit and generation together. Its
  candidate borrows one exclusive workspace. Preparation and publication
  hold separate short locks. Calculation runs between them. Publication
  checks shot identity, request, observations, generations, revisions and
  override state again, preserving concurrent edits and acknowledgments.
  The same owner admits an [automatic stop](../firmware/rust/pump/state/stop.rs)
  against the current shot, run and epoch. It rejects manual changes while
  the stop is pending. A fresh stock frame after admission must show both
  pump and valve off before the stop can complete.
- The [observation owner](../firmware/rust/brew/observations.rs) records
  the first publication time for each scale sample. A stopped input run
  cannot publish over its replacement. Active decisions recheck pressure
  and scale data. Closing decisions still check shot identity, controls
  and stop authority but can tolerate newer sensor samples.
- Only a ready Port A can transfer. Teardown exits that state first, then
  releases the ADC, dimmer, bus and pins in order. A successful release
  consumes the corresponding token. A failed operation retains the remaining
  work for retry. A reopened ADC starts a fresh conversion.
- The [telemetry queue](../firmware/rust/inbox.rs) counts scale and pressure
  events independently. Each producer reserves a place before the
  nonblocking send. The receiver releases it on consumption, even if it
  preempts the producer. On rejection the sender releases the place and
  records the count and interval of lost observations. Capture drops and
  rejected shot admissions have separate counters. The brew lock adapter
  lends no counter pointers.
- The telemetry consumer owns the 1,024-sample heater ring. Other tasks
  receive a projection. A frame uses the timestamp of its final chunk.
- The [storage task](../firmware/rust/storage/task.rs) consumes its startup
  allocation once. Rust calls the selected operation directly and decides
  when to defer optional work. The [adapter](../firmware/rust/storage/worker_adapter.rs)
  gives a received event or request exclusive use of the shared buffer
  until delivery or execution. Each pass drains up to four capture records and
  four shot events. It checks database readiness after each write.
  The event and detached loss snapshot occupy separate slots in the
  same 2 KiB buffer. A thermal fit keeps its query arena between turns.
  The next close waits in the FIFO until that arena is free.
- [Mounting](../firmware/rust/storage/media.rs) transfers one SD card
  handle from the [driver adapter](../firmware/rust/storage/card_adapter.rs)
  to the storage task. A failed capacity probe saves its error before
  checking card status. Cleanup consumes the handle because IDF can free
  the card before reporting an unregister error. Only a probed volume
  permits database startup or retry. Update journal recovery, log pruning
  to 100 MiB, capture and database startup report failures independently.
  A remount restores the services without repeating cold boot checkpoints.
- The [queue producer](../firmware/rust/recorder/queue.rs) binds a pump
  sample to the active shot and reserves three places for the start,
  terminal and final scale update. A missing reading leaves a sequence
  gap. A lost boundary blocks new records until storage acknowledges
  the affected shots. A second shot can join the same generation and
  change its revision while a write is in flight.
- [Storage health](../firmware/rust/storage/health.rs) reports the media
  and SQLite states independently. A remount clears the current media error
  and retains its count. A change to database readiness wakes the UI after
  releasing the lock. Updates and recording run on the same storage
  task and share its operation name and minimum free stack reading. Zero is a valid minimum. The
  first reading below 2,048 bytes triggers one warning per boot.
- The [storage diagnostics](../firmware/rust/storage/failures.rs) retain
  the first capture and first database failure independently. Each takes
  a queue and volume snapshot before publishing under the data-plane lock.
  A failed capacity probe leaves the failure visible with its SD flag clear.
  Only I/O and open errors can include the VFS message. The health request
  copies both records without probing the card again.
- [Delivery](../firmware/rust/storage/delivery.rs) applies each loss
  outside the lock and clears it only when the generation and revision
  still match. A failed event saves diagnostics before recording the
  loss. An invalidated database retries after five seconds. History
  advances after a successful close or a matching recovery receipt.
  The UI wakes after the lock is released.
- [Capture routing](../firmware/rust/recorder/dispatch.rs) checks the UART
  run cutoff and timestamps before either parser consumes a capture.
  Only original commands qualify the cleaning lamps and flush counter.
  A gap invalidates the interval and pump baseline. The [cycle owner](../firmware/rust/recorder/cycle.rs)
  assembles forwarded replies, reconciles stock idle and holds the clock
  through a gap during native control. A matching [terminal event](../firmware/rust/recorder/cycle/events.rs)
  ends a native shot. A new stock edge requires a release first.
- The [telemetry stream](../firmware/rust/recorder/stream.rs) owns sensor
  readings, sequence numbers and powered intervals. [Thermal inputs](../firmware/rust/recorder/thermal_input.rs)
  update on sensor samples between durable records. The same run cutoff
  applies to forwarded frames and scale admission. During cleaning a
  previous shot can still receive its final scale observations. A loss
  marker follows the tail that is live at delivery.
- The [USB reader](../firmware/rust/usb.rs) tracks ring reads and timeouts.
  The [wire protocol](../firmware/rust/ota/usb/wire.rs) builds READY and ACK
  events, accounts for partial writes and advances after the storage receipt.
  The binding performs the requested operation after each Rust call returns.
  If queuing an abort fails, the next open retries that cancellation.
  A caller cannot take the block from an active writer.
- [Update admission](../firmware/rust/ota/update.rs) reserves the network
  prefix for one backend. The [dispatcher](../firmware/rust/ota/dispatch.rs) allocates
  the job and submits a detached descriptor. [USB](../firmware/rust/ota/usb/sender.rs)
  requests carry no buffer address. The storage worker checks the running
  image before allocating the block. Only a successful receipt grants the
  sender a loan. A timed-out writer retains the block until it settles.
  [Status](../firmware/rust/ota/usb/status.rs)
  takes the record and transfer progress under one lock before formatting.
  The storage worker can run before the queue
  sender resumes. Activation pins the selected image before delivery,
  and a failed send returns it to staged. A sent command cannot overwrite
  the worker's result. Reading an older journal to check a backup keeps
  the activation reservation intact. Status reports only the durable
  offset, including on an interrupted dual-slot HTTP upload. A pending
  health check and an SD upload exclude one another.
- [Staging](../firmware/rust/ota/staging.rs) checks the hash and release
  marker before publishing a candidate. [Readback](../firmware/rust/ota/readback.rs)
  shares one pass for both checks on restore. [Activation](../firmware/rust/ota/activation.rs)
  requires the machine off and 30 seconds of UART silence. It rechecks
  activity during backup and before selecting recovery. Retries reuse a
  backup only after checking the journal identities and the stored bytes.
  Confirmation writes the confirming generation before marking the boot
  valid. A retry can finish from that durable generation.
- A [dual-slot receipt](../firmware/rust/ota/usb/receive.rs) reserves a
  single upload, job and block. The [storage worker](../firmware/rust/ota/usb/worker.rs)
  holds the file, hash and storage lease until close or cancellation.
  The [adapter](../firmware/rust/ota/update_adapter/slot.rs) lends the
  storage scratch for one command. A failed trial promotion cannot mark
  the image valid. If marking fails after durable promotion, the next
  confirmation can retry from the good record.
- The [job directory](../firmware/rust/jobs.rs) holds eight receipts.
  The [payload adapter](../firmware/rust/job_adapter/payload.rs) allocates
  and copies a completed JSON response outside the lock. The directory
  accepts it only if the receipt is still live. Eviction during allocation
  returns the rejected block for release.
  A reader copies a bounded page under the lock. Replacement or eviction
  returns the displaced block for release outside the lock. The
  [target owner](../firmware/rust/jobs/targets.rs) publishes a new brew
  target and its receipt in the same critical section.
- The [SQLite adapter](../firmware/rust/storage/sqlite_adapter.rs) checks
  the calling task before borrowing its private session. Only Rust can
  access the [retained statements](../firmware/rust/storage/queries.rs).
  Each [query](../firmware/rust/storage/sqlite_adapter/statements/connection/cache.rs)
  holds a session borrow through binding, stepping, consuming results and
  resetting the cursor. One-shot statements stay borrowed from preparation
  through finalization. A failed bind prevents a partial write. A mutable
  cursor borrow keeps a blob valid until its last use. The next step,
  conversion or reset requires that borrow to end first.
  Rust commits pending readings before opening a durable write, preserves
  the initial error through rollback and invalidates on fatal errors or
  rollback failure. A busy close keeps the connection and heap for retry.
  A failed admission retains its scratch until the caller consumes the
  receipt. The [statement adapter](../firmware/rust/storage/sqlite_adapter/statements.rs)
  holds a session borrow for each driver call. A hook running on the same
  task cannot reenter step, commit or close.
- [Admission](../firmware/rust/storage/request.rs) validates the workspace
  request before handoff. The [queue adapter](../firmware/rust/storage/request_adapter/queue.rs)
  sends a descriptor by value. A recipe's profile allocation can also
  contain the original descriptor. The sender retains only the job ID
  on success, so the worker may free the block before the sender resumes.
  A queue refusal leaves cleanup with the sender. For a staged recipe, the
  [program](../firmware/rust/brew/profile.rs) supplies the initial pump
  setting from the start of a ramp or the value of a hold.
  Rust dispatches all 21 variants and encodes
  [bounded responses](../firmware/rust/storage/json.rs) after database
  calls return. The [worker](../firmware/rust/storage/query.rs) publishes a
  borrowed recipe, stop correction or temperature model before completing
  the job. A [selection](../firmware/rust/pump/state.rs) updates the editable
  recipe and idle pump target under one lock. A failed operation supplies
  a diagnostic and schedules a retry if the connection was invalidated.
  The worker records the job outcome before notifying the UI.
  A [thermal fit](../firmware/rust/storage/fit.rs) keeps its
  accumulator in the session across batches. A conflicting request cannot
  reuse the arena until the fit finishes or is cancelled.
- The [learning owner](../firmware/rust/storage/corrections.rs) counts
  outstanding stop writes and temperature resets, and publishes both
  snapshots under the data-plane lock. Only the matching job can resolve
  the latest reset. A reset observed after calculation cancels
  the write. A reset during commit can leave a newer record in SQLite.
  The publication check prevents the older fit from overwriting the live
  model and the reset error. Reopening the database cannot resolve the
  pending reset or clear its error.
- The [capture writer](../firmware/rust/storage/logs.rs) lives in its own
  96-byte slot in the storage allocation. The task borrows the 2 KiB
  workspace for either the record and identifiers or a directory scan.
  A separate JSON buffer holds the encoded line. The writer resumes
  the newest file if it is below 8 MiB. It prunes the oldest captures
  independently of the resource history limit. A range request must
  name a published entry.
  Reading the active file flushes and syncs it before refreshing the
  catalog. The caller receives a job receipt with at most 4 KiB of data.
  Activation borrows the same writer to close and reopen the log.
- [Resource history](../firmware/rust/storage/resources.rs) reserves two
  2,048-byte rows in PSRAM. Startup releases a partial allocation and
  returns both rows if the storage task fails to start. Submission can
  borrow a row only after startup publishes the pool. The producer
  copies the sample outside the lock and returns without waiting for SD.
  The storage task terminates a partial final line before appending,
  rotates before a row would exceed 4 MiB in the current file or
  8 MiB across both files, then
  flushes, syncs and closes the file. The row stays reserved through
  catalog refresh. A failed write counts as a drop and releases the row.
- [Database startup](../firmware/rust/storage/restore.rs) opens the store
  and restores the selected revision and validated program together. It
  publishes each learning record before reusing the same PSRAM slot. An
  optional read can fail while the connection remains usable. A fatal read
  revokes the connection, marks storage degraded and schedules a retry
  after five seconds. A missing selection closes the database without
  publishing a partial recipe. Retry skips the one-time boot checkpoints.
- [Recipe edits](../firmware/rust/storage/recipes/edits.rs) commit profile
  chunks, an immutable revision and its index in one transaction. A lookup
  joins the original revision for each [recorded shot](../firmware/rust/storage/history.rs).
  [Statistics](../firmware/rust/storage/history/statistics.rs) use a rowid
  snapshot and a timestamp and ID cursor. [Learning](../firmware/rust/storage/learning.rs)
  rejects duplicate training and publishes only committed updates.
- The [pump recorder](../firmware/rust/pump/state/capture.rs) keeps two
  PSRAM slots across client changes. Rust restores the flow debug setting
  once per boot, independently of raw UART capture. A failed allocation
  leaves NVS untouched. A failed save restores the prior live setting and
  reports the driver error. A pending command delays sealing
  until its receipt or cancellation. The [storage task](../firmware/rust/storage/debug.rs)
  takes the entire sealed slot out of the directory, writes ordered V1
  records outside the lock and returns the slot for retry on SQLite busy.
- The [upload task](../firmware/rust/ota/stream.rs) receives into two
  64 KiB PSRAM blocks. A queue transfers a block and its length together.
  Only the task that opened the transfer can return a block or finish.
  Setup failure releases every acquired handle. Cancellation returns the
  last lease and waits for the receiver before freeing either buffer.
- [On open](../firmware/rust/storage/schema/startup.rs), Rust checks the application ID and schema version before writing.
  An existing unversioned file must pass integrity and contain no user objects.
  [Migrations](../firmware/rust/storage/schema/migrations.rs) commit one version
  at a time. The optional pressure columns preserve compatibility with the
  previous image. [Schema detection](../firmware/rust/storage/schema.rs)
  resolves the column on the main table with a zero-row query. Preparation,
  stepping and finalization remain in the SQLite stack analysis.
  Recovery removes orphan thermal samples and marks interrupted
  shots before the event consumer starts.
- The [rotation owner](../firmware/rust/display/rotation.rs) keeps the
  requested orientation separate from the geometry applied to the panel.
  The display takes a token under the data-plane lock and performs the
  canvas operation after releasing it. Only the matching completion can
  publish geometry. An older success may change the physical orientation
  while a newer request remains pending. An older failure leaves that
  request intact. Touch acknowledges the pause on its next poll, even
  when it starts after the request.
  The [display task](../firmware/rust/display/worker/orientation.rs)
  retries when the UI mutex is busy. It validates the panel dimensions
  before allocating the sprite. A failed allocation or size mismatch
  triggers an attempt to restore the previous canvas. Only a successful
  replacement invalidates the capture and presents the blank frame.
- The [display worker](../firmware/rust/display/worker.rs) selects the
  startup diagnostic and stops the task after a rotation error or a failed
  allocation of task state or sprite. Only a sprite failure increments the display error
  count. When touch is unavailable the worker requests a button sample.
  [Frame comparison](../firmware/rust/display/projection.rs) checks
  the graph sequence and the fields of the current view. It compares
  floating-point bits so unchanged missing readings can skip a redraw.
- The [display worker](../firmware/rust/display/worker.rs) requests sleep
  once on entry to idle. It finishes composing the first frame before it
  wakes the panel. A busy layout mailbox leaves the screen asleep.
  [Touch and display](../firmware/rust/display/handoff.rs) share an atomic
  panel state and a coalescing wake flag. The workspace cannot supply its
  own readiness flag.
- [Presentation metrics](../firmware/rust/display/presentation.rs) record
  the cycle and presentation intervals, preparation and transfer times,
  and missed deadlines under the existing lock. A cycle taking at least
  200 ms resets the next wait before the capture is published.
  Rust projects frame and skip counts, layout availability, errors
  and geometry into detached status on read. A successful rotation
  clears UI availability and discards retained touches under the same
  lock. The touch cursor and overwrite count survive the transition.
- The [UI mailbox](../firmware/rust/display/mailbox.rs) holds the parser
  scratch space and a separate retained layout in one PSRAM allocation.
  Startup attempts the allocation once. A failure leaves editing unavailable
  and lets the other workers start. Only one parser can borrow the command
  and graph buffers, including while the binding has released the VM lock.
  Submission checks the current geometry under the UI mutex. Identical
  frames refresh the timestamp without advancing the content generation.
  A nonblocking snapshot copies changed content into the display task's
  detached buffer. Rotation invalidates the retained frame before unlocking.
- The [recipe owner](../firmware/rust/brew/recipes.rs) copies the display
  recipe and progress under the data-plane lock. It copies one stage and
  its time mask when the executing shot or stage changes. Editing the
  selection cannot retarget the running shot. The [observation](../firmware/rust/display/observe.rs)
  distinguishes a pending request, a live shot and an independent stock
  timer. It breaks the graph across stale readings and sensor resets.
  [Goals](../firmware/rust/display/goal.rs) use completed intervals on
  the shot clock. A pressure threshold and a safety timeout never supply a
  planned end time. The [display owner](../firmware/rust/display/projection.rs)
  applies navigation to a detached frame. A plan or history page cannot
  replace the live model published to the controller.
- A [screenshot](../firmware/rust/display/capture.rs) keeps the geometry
  and request ID from admission. The display task takes the pixel buffer
  out of the slot while holding the capture mutex, then releases the mutex
  before allocating or copying 230,400 RGB bytes. Status stays available
  during the copy. Release reports busy and reads report that the frame
  is pending. A rotation invalidates a pending request and preserves an
  already completed frame. Release clears the metadata and keeps the
  allocation for reuse. The workspace can read at most 4,096 bytes at once.
- The display retains an acknowledged signature and overlay until the
  replacement is accepted. A failed mailbox read cannot wake a blank panel.
  The panel and mixer execute on separate stacks.
  The [composition loop](../firmware/rust/display/compose_adapter.rs)
  selects the retained page, prepares thermal traces and dispatches
  drawing operations. The [worker](../firmware/rust/display/worker.rs)
  reads a detached sound snapshot and retains speaker readiness. It
  sequences cue playback, volume changes and recovery from a failed
  speaker start. The M5 adapter reports the result of each device call.
  The [display settings](../firmware/rust/display/settings.rs) publish
  volume and mute together in one atomic word. Another word holds both
  ends of the sleep schedule and its flags. Rust rejects an invalid
  change before replacing either setting. The panel loads a schedule
  only when idle and uses the same snapshot to decide whether to read
  the clock and whether to sleep.

The [Rust display worker](../firmware/rust/display/worker.rs) enables
screenshot requests after canvas setup, publishes power after the driver
returns and records skipped frames, wake, sleep and presentation timing.
Startup resets screenshot availability before admitting work.

The [BLE diagnostics owner](../firmware/rust/scale/diagnostics.rs) keeps
boot-lifetime receive counters and 16 link events under the radio lock.
Only a successful termination request can claim a later failure or
disconnect with the same handle and generation. Polls copy 24 bytes of
link metadata. An explicit history request copies the 792-byte snapshot
and sorts it after releasing the lock.

The [Rust manager](../firmware/rust/scale/manager/link.rs) consumes the
same callback records that NimBLE queues. It checks the connection handle,
generation and peer MTU evidence against the live link under one lock.
It parses advertisements outside the lock and admits candidates only for
the current scan. A pending timer write leaves a tare at the queue head
until the receipt arrives. A matching disconnect cancels the timer and
probe and updates optional diagnostic history before a manual scan can
resume. A host reset records the old peer and pending tare outcome before
invalidating the link. A late reset cannot overwrite an earlier failure.

Only the manager drains the notification ring. Its sample batch and loss
counters stay private. It releases the pipeline lock before taking the
lifecycle lock, copies the peer and callback loss interval together and
releases that lock before recording. A critical callback overrun fails
the manager and retains the loss interval for the recorder.

The [manager replay](../tools/native_transport/test_scale_manager.c)
checks loss reporting, sample validity and event order. It also arms a
real ATT trace and checks that the manager returns to an idle wait after
expiry. The diagnostic build includes this deadline alongside timer, tare
and retry deadlines. The [link replay](../tools/native_transport/test_scale_link.c)
checks stale and matching replies, invalid callbacks and the sanitized
name, service and signal strength in the public candidate list.

The [display worker](../firmware/rust/display/worker.rs) reads the initial
rotation, releases the lock for panel setup and checks the dimensions
before allocating the sprite. The [projection adapter](../firmware/rust/display/projection_adapter.rs)
collects detached machine, brew input, brew status, pump, pressure and
scale readings. It copies the selected recipe and UI context under the
data-plane lock and drops the recipe borrow before sampling Wi-Fi.
[Frame refresh](../firmware/rust/display/observe.rs)
samples the wall clock on a new shot, projects the frame and publishes
it before waking the UI.

## What still depends on native code

The controller and browser workspace interfaces remain in place. The
following application decisions still need Rust owners before the native
side consists only of bindings and platform operations.

| Remaining work | Representative native implementation |
| --- | --- |
| Display service | The [panel service](../firmware/native_transport/data_plane_display_owner.inc.hpp) still binds the render workspace to the canvas and coordinates the rotation and layout adapters. |
| BLE lifecycle | The [GAP callback](../firmware/native_transport/coffee_ble_gap_callback.inc.h) still coordinates notification admission, copy failures and wakeups. The [control binding](../firmware/native_transport/coffee_ble_control_api.inc.h) still coordinates request admission with queue submission. |

The adapters must enforce initialization, alignment, lock scope and
non-reentry. Rust lifetimes cannot enforce the end of a raw pointer loan
after it crosses the ABI. A bounded command count alone gives no latency
guarantee.

## Verification

The [scale tests](../tools/test_bookoo_scale.c) exercise startup errors,
timeout and retry through the Rust lifecycle. The [callback replay](../tools/native_transport/test_connection_trace.c)
checks stale and current connection generations. The [manager test](../tools/native_transport/test_scale_manager.c)
runs startup and queue service through the production task.
The [discovery replay](../tools/native_transport/test_scale_discovery.c)
covers a full queue, a stale completion during a new scan, a peer with
the same bytes and a different address type, and disconnects before and
after the manager takes a request.

The [port replay](../tools/native_transport/test_uart_ports.cpp) runs the
Rust supervisor with the production queue adapter. It races interrupts
with attachment and removal, rejects incomplete installation and delays
a command submission past worker shutdown. A failed driver deletion
must preserve the cancelled receipt and the discard total across retry.

The [layout replay](../tools/native_transport/test_display_layout.cpp)
checks failed allocation, parser contention, a full 320-command frame,
identical submissions, graph replacement and stale geometry. The
[display-loop replay](../tools/test_display_capture.py) submits frames
through the same Rust parser reservation and publication entries. It
injects mutex contention during wake and after the update overlay.
The same replay checks plan edits against the published model, changes
the recipe during extraction and checks pressure ramps, counted stages,
stock brewing, sensor gaps and flushing.

The [screenshot replay](../tools/native_transport/test_display_capture_geometry.cpp)
calls the same request, status, read and release entries as the workspace.
It checks stale runtime IDs, allocation failure, rotation during a pending
request, portrait pixels retained after rotation and access during copying.
Rust returns the touch notification decision with the rotation result.
When the capture mutex stays busy for the 20-millisecond rotation wait,
the next copy rejects the old generation before borrowing panel pixels.
Rust signals a UI wake after the replacement canvas reaches the display.
The display loop reads the frozen screenshot in pages after sleep, wake
and replacement of the update overlay.

The [rotation tests](../tools/native_transport/test_display_rotation_state.cpp)
queue a change during panel startup and reject duplicate and stale
completions. The [display loop](../tools/test_display_capture.py) injects
a busy UI lock, unexpected dimensions, canvas failure and a concurrent
request while the driver runs. During transfer of an update overlay,
the replay changes the active transaction. The production update owner
receives the acknowledgement after transfer and applies it only to the
transaction shown on the panel. The [worker](../firmware/rust/display/worker.rs)
reads update status through the same Rust owner used for workspace queries.
The replay also replaces a pending dual-slot record with a corrupt lookup
and checks that the panel restores the UI without reusing stale status.

The [lease replay](../tools/native_transport/test_uart_leases.cpp) starts
the production Rust supervisor inside the task creation call. It rejects
a missing profile, partial allocation and either occupied port. A failed
launch releases both ports. Nine subsequent sessions share a single
reservation through allocation and grant failures. The test delays a worker
past the join timeout, then checks that no queue was deleted before its
completion signal. Both workers resume without another task allocation.

The [UART tests](../tools/test_native_transport.py) run both Rust workers
with host queues. They exercise a claim between admission and execution,
an observed reply during priming, a successful pump-off frame before a
queued command, full-duplex traffic and a shutdown racing a producer.
A second owner can publish as soon as the control mutex is released. The
older caller must leave that owner's routes intact. The tests also try
to reenter a live direction and cancel startup with cleanup pending.
The [frame tests](../tools/native_transport/test_steam_water_forwarding.cpp)
split input across reads, revoke a steam edit, and check the emitted
bytes and receipt for a stalled injection. They also check an expired
injection, a zero-byte timeout and a complete write. The submission
tests exercise a completion before the producer returns and a change
of authority while waiting for the transmit lock. Tests also read back
the FIFO counts, the minimum stack margin across both workers and the
first fault after a reset. A delayed handoff from run 17 used to erase
the ready snapshot for run 18. The publisher test checks that the
snapshot and epoch survive both the stale handoff and its cancellation.
It also covers generation wrap and reattachment on the same run. The [latency tests](../tools/test_runtime_profile.py)
exercise the production histogram at its bucket and saturation limits.

The [combined replay](../tools/test_shot_storage_pipeline.py) links
the production Rust startup, brew, signal, pump, recorder and storage
code with C/C++ application code and SQLite, without MicroPython. It
fails storage creation twice and checks cleanup with a partial and a
complete history pool. The third attempt succeeds. The replay
uses the [client harness](../tools/native_transport/test_machine_session.c)
to attach a workspace before the shot and replace it between bytes two
and three of a stock frame. The old wake request expires on detach.
The same harness tries a stale client, a mismatched profile, an invalid
lease and a competing open. It checks that the original session still owns
the request ledger. A reset timeout prevents a replacement from attaching.
Retrying without a brew worker releases the pump and clears the ledger.
A fault while publishing stop input withdraws that run. The next retry
restores command admission. A later fault closes the active session and
reports the worker code to brew before waking the supervisor.
The stored shot retains the first runtime, profile and firmware IDs.
An edit changes the selection from 75% to 65%. The shot keeps revision 1
at 75%. A 43% acknowledgement updates the observed value while the 56%
command keeps its generation. The original frame finishes unchanged.
A subsequent revision fails at VFS sync. On reopening, revision 2 is
still selected and the recorded shot still references revision 1.
The replay also checks the learning state after a reset succeeds and
after a failed reset leaves the previous state loaded. It clears the
visible selection and verifies that a real reopen restores revision 2.
Separate database failures exercise a missing directory, an absent
selection and a learning row with an oversized profile key. The replay
also forces queue refusal during a SQLite statement and during commit,
checks the live and durable revisions separately, and runs a recipe job
before its sender returns. The [storage replay](../tools/native_transport/storage_replay.hpp) runs
the task through a failed mount, a failed capacity probe, a successful
remount and a database retry. It checks the original probe error after
the status call changes the platform error, releases the failed card
once and reads the journal through the Rust update owner. A shot and a
pending brew request each defer an overdue flush. The replay observes
the actual flush, checks UI wakes across failed and successful opens,
and samples free stack at the reserve, one byte below it and zero.
It checks the warning count and minimum again after headroom recovers.
A separate cold start
checks all eleven boot checkpoints with capture degraded and SQLite ready.

The [startup tests](../tools/test_internal_ram_buffers.py) interrupt
each reservation and worker launch, retry and check which workers and
buffers survive.

The [resource replay](../tools/native_transport/resource_replay.hpp) runs
the same task against real files in a temporary directory. It checks row
ownership across allocation failure, startup rollback, queue saturation
and mutation of the caller's buffer. Both an active pump and a pending
brew request defer writes. After a remount it verifies tail repair,
failure on a directory in place of a file and both rotation limits.
The same task drains discarded records while unmounted, writes a
capture after remount and returns its JSONL bytes through a queued
range request. A cold start prunes a sparse capture over 100 MiB
before an injected open failure. The [UART test](../tools/test_uart_capture.py) boots fresh processes
with missing, disabled, enabled and malformed settings and a failed
allocation. It fills the ring, fails a setting commit and checks
telemetry and losses after a disable and re-enable. The integrated
replay checks the order of mirrored and generated bytes after the
storage worker writes them to disk. The [active file test](../tools/native_transport/test_active_log_read.cpp)
delays directory size changes until sync and checks incremental reads, failed
sync, queue refusal, full pages, catalog overflow and name collisions.
The [update replay](../tools/native_transport/update_replay.hpp) sends
two batches through the same task while it services a log range, rotates
resource files and restores the database. The release marker straddles the
batches. The test changes the caller's prefix before delivery, checks
partial and final bytes on disk, then requests a fresh candidate readback
alongside a pending recipe query.

The [thermal replay](../tools/test_shot_store.py) checks published
fit parameters against a separate read of the committed record. A separate
[payload test](../tools/test_internal_ram_buffers.py) reuses the whole
job ring during allocation and checks that the late response is freed.
The same replay checks a late pump receipt, a cancelled command, exhausted
capture slots, a busy database, and the final learning count read back
from the stored diagnostic page. The lifecycle test checks the actual
terminal records emitted after both queued and deferred stops. It
changes the pump target after queuing an event and checks that history
has the value at the pump edge. The storage replay injects a second
loss when the snapshot lock is released. The queue test also retries
an old acknowledgement against a newer generation with the same revision.
The [response comparison](../tools/native_transport/compare_responses.cpp)
checks 4,019 byte-for-byte responses and pagination receipts.

The [upload replay](../tools/native_transport/test_usb_ota_poc_receive.cpp)
uses the production receiver and storage worker with a socket pair and
[simulated platform operations](../tools/native_transport/usb_slot_platform.hpp).
It covers a stale queued generation, invalid embedded release, failed
boot selection and confirmation retry after the durable record changes.
The [USB replay](../tools/native_transport/usb_wire_host.hpp) checks
partial writes on both links, a final short block, timeouts, missing
links and retry after a refused cancellation.
The upload replay uses real SD journal files and checks UART interruption,
backup reuse, remount after a corrupt NVS lookup and failed boot marking.
The [recovery replay](../tools/native_transport/test_usb_ota_poc_recovery_profile.cpp)
uses a real slot file and simulated partition. It checks the flash bytes,
failure order, rollback, profile format and work between yields.
The [boot replay](../tools/native_transport/test_sd_recovery.c) runs the
production recovery entry with simulated board and flash operations.
It covers both boot paths, corrupt authority, failed confirmation, low
stack warnings, interrupted writes and a failed partition readback.
The verifier also reads the stamped main image when a bundle is present.

With the [host dependencies](firmware-build.md) installed, run the replay
and lifecycle checks from the repository root.

```sh
python3 -m unittest \
  tools.test_shot_storage_pipeline.ShotStoragePipelineTests.test_shot_queue_keeps_boundaries_and_history_after_reading_loss \
  tools.test_native_brew_data_plane tools.test_machine_boot tools.test_shot_store \
  tools.test_ota_batches tools.test_usb_ota_poc tools.test_recovery_image_verifier
```

This tests the integrated path with simulated timing, queues and drivers.
It does not boot the complete machine or restart a real interpreter.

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
