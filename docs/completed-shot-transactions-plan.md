# Completed-shot persistence

Goal: a shot performs at most one SQLite write transaction, after recording
finishes. Fresh live weight and recipe-output stopping remain available when
history storage fails. Native deployment is excluded from this source package.

The direct scenario is a Pinoro shot with a connected BOOKOO scale: its live
weight reaches 40 g, policy issues the existing stop pulse once, and the finished
recording is saved together. Repository witnesses can establish that composition;
a real brew remains unverified until a separately authorized deployment/test.

## Current evidence and owners

`CoffeeShotRecorder` owns machine/scale interpretation, live summary, sequences,
and the tail. `shot_store.cpp` owns SQLite and its PSRAM staging buffer;
`data_plane.cpp` owns the existing nonblocking event queue and storage worker.
Recipes and shot queries share that worker's connection. Python output-stop
policy consumes the native live summary, not SQLite queries.

The production-linked host probe admitted 55 prefix events in one transaction,
then used 22 transactions for 22 subsequent events. This counts transactions,
not device latency. The failed live recording ended at 6.89 seconds with storage
loss; capture writes also failed, so transaction count is not a proven diagnosis
of the underlying card error. The old persistence failure path clears the live
recorder, making a storage problem capable of inhibiting output stopping.

SQLite already uses `journal_mode=PERSIST`; WAL is omitted from the firmware
engine. Retain PERSIST and FULL for this package: the material optimization is
removing SQLite work from recording and reducing commits to one. Sync mode can
be reconsidered from device measurements without changing the recording
contract. FULL does not make the buffered unfinished shot durable.

## Contract and delivery map

All rows are established by package CS1. Status is proposed until reviewed and
then implemented; the table is the package's sole behavioral authority.

| ID | Observable invariant and semantic owner | Lifetime, bound, recovery | Deterministic scenario |
| --- | --- | --- | --- |
| CS-TXN | Shot store starts no shot write transaction during recording and at most one when finalized. | Save start, machine samples, scale events, terminal, and final metrics together; rollback once on failure, with no header fallback or replay. | Trace real SQLite BEGIN/COMMIT/ROLLBACK for a full shot and injected commit failure. |
| CS-FLUSH | Shot store excludes machine brews shorter than five seconds. | Tail duration cannot qualify a short brew; reboot before finalization loses the unfinished recording. | Below/exact five-second machine duration, including a long tail and close/reopen. |
| CS-FINAL | Recorder/store finalize once at machine terminal when no tail is open, or at scale-tail closure. | Existing stable, timeout, interruption, and new-brew tail closure apply. Freeze history at finalization; later corrections for a frozen ID are ignored. A new start supersedes an unfinished buffer by discarding it. | No-scale terminal, stable/timeout tails, new brew after tail, late events for frozen/prior IDs. |
| CS-BOUND | Shot store spools recording events to disk with bounded bookkeeping memory, without a transaction held across brew. | Capacity exhaustion, queue loss, or spool I/O failure discards affected history, increments existing loss/drop diagnostics, and permits later recordings. No partial/header persistence or retry. Queries/recipe writes remain usable. | Exact/one-over capacity, truncated spool, injected allocation/queue/I/O loss, recipe/query interleave, later successful shot. |
| CS-LIVE | Native recorder preserves live shot identity, sequence, baseline, and fresh weight through persistence failure. | Queue/store loss and its acknowledgement cannot reset live derivation or mark valid sensor data stale; actual telemetry/scale gaps retain current invalidation. | Connected-scale shot with a rejecting persistence sink and storage loss acknowledgement; genuine scale-gap negative control. |
| CS-STOP | Existing output policy issues one stop pulse at the captured recipe output despite history failure. | Retain freshness, ownership, first-error retention, idle admission, immutable target, and uncertain-outcome semantics. No change to machine power or UART execution. | Production recorder summary composed with production Python policy, target crossing, stale/gap negatives, one pulse. |

## CS1 implementation and closure

Prerequisite: accepted diagnostic commits e4fb74a3 and 0a1c70a; the latter keeps
failure snapshots separate from recurring status reads. One implementer owns
native recorder/store/data-plane edits and directly supporting host tests and
shot-recording documentation. No new tasks, forwarding callbacks, polling,
locks, Python hot-path work, or per-event allocation are admitted.

The existing capture JSONL is UART-only; it lacks BOOKOO data, shot UTC and the
captured recipe. Its 8 MiB rotation and 100 MiB pruning also invalidate simple
offset pairs. Reuse the storage owner, queue and compact typed event codec,
without changing that public capture format or copying UART traffic again.

Replace prefix admission with one private reused scratch spool beside the shot
database. Save the immutable start once, then append compact typed events using
the existing admission representation. Keep start metadata, offsets, counters,
one compact record and one restored-event scratch in a preallocated PSRAM state
bounded to 2 KiB; remove the old 16 KiB prefix allocation. Use one POSIX descriptor
with bounded read/write operations, avoiding an implicit stdio buffer. Handle
short writes/reads and EINTR explicitly. Set the SD mount's `max_files` from six
to eight to admit the scratch descriptor alongside persistent files and transient
storage operations. At pinned ESP-IDF revision
`735507283d5b2f9fb363a1901172dbd9e847945d`, this adds
`2*sizeof(FIL)+8` requested mount-allocation bytes, before allocator overhead.
Target size, placement, and device headroom remain unverified. Keep one scratch
descriptor during recording without routine close/reopen or a descriptor
arbiter. Descriptor exhaustion/open failure discards only recording and leaves
a healthy SQLite connection usable; include recipe/query access after that
failure in the witness. Report allocator costs as unverified, not zero.

A private 512 KiB spool cap admits over six minutes at the observed roughly 11
events/second and at most 112 bytes/event, beyond the 30-second target plus the
existing ten-second tail. This is a disk-space bound, not a brewing time limit:
overflow loses history and cannot stop or inhibit the live shot. Revise it when
event rates or recording workloads change. There is no per-event fsync,
reboot replay, recovery journal, spool rotation, or durable unfinished-shot
guarantee. Reuse/truncate the scratch file for the next start after finalization
or discard; ignore leftovers after restart. Recipe ID/revision in the start
references the existing immutable recipe table, so a second recipe database
snapshot is unnecessary.

There is one current spooled recording. The recorder closes an old tail before
emitting a new start; the storage worker finishes import before consuming that
start. Noncurrent late
events have no immediate SQL fallback. Keep finalization/discard identity fences
bounded to existing recorder history assumptions; duplicate IDs already in the
database must not cause another write transaction. Remove the old loss-header
and immediate post-admission persistence paths.

On finalization, check matching primary/secondary out-of-queue loss identities
before admitting the close event to import; discard affected history instead
of merely marking its terminal incomplete. Flush only if needed for read
visibility, rewind to the remembered start offset, and stream the existing SQL
event appliers inside one batch transaction on the storage owner. Validate
record counts and the expected end offset; truncation/read failure rolls back
once. Preserve original errors before rollback/connection invalidation, and
never resend an uncertain commit. Allocation, open, write, seek, and read failure
must leave recipe/query access usable where SQLite itself opened successfully;
recording is unavailable and live control remains independent. Discard/ack of
lost persistence performs no SQL. Mark the recording finalized/discarded before
any error path can cause a fallback write or late replay.

Freeze recorder persistence emission for a finalized ID, including late quality
or scale corrections, so it cannot create another transaction or loss episode.
Separate sink delivery success from recorder progress. A rejected persistence
event still advances the logical sequence and live state. The out-of-queue loss
latch can discard staged history and be acknowledged without clearing live
machine/scale state. Genuine input loss continues through its existing quality
paths. Do not introduce a second live recorder or duplicate policy.

Classify old tests that require active database rows, per-event transactions,
loss headers, or storage-induced live reset as replace. Retain and strengthen
recipe provenance, sample values, scale tail/quality, rollback, and input-gap
tests. Use production-linked owners and the real SQLite/VFS; add no test-only
production behavior. Inspect compiled host frame sizes for changed storage
call chains against the already tight device stack; do not claim host frame
sizes establish device headroom.

Exit evidence: focused native store/recorder/pipeline tests including spool I/O
and pending-loss/finalization ordering, a real SQLite
transaction-count witness, the recorder-to-policy stop composition, unchanged
public monitor/default-on browser tests, clean diff, and a scoped commit. Native
build, device timing, card-error diagnosis, and physical stopping are explicitly
unverified under the no-flash boundary. No elapsed-time performance improvement
may be claimed from transaction counts alone.
