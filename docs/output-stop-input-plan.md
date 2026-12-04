# Coherent inputs for recipe output stopping

The stop policy must decide from one native publication of machine and shot
state, with freshness attached to the measurement it actually uses. Sequential
monitoring reads and a bounded event-history cursor cannot establish that.

The behavioral authority remains CS-STOP in
docs/completed-shot-transactions-plan.md. The direct user scenario is a new
Pinoro shot with clean, fresh BOOKOO readings: crossing its captured 40 g
output target requests one native stop pulse and the machine ends the shot.
This scenario currently fails on firmware20261026161517. Source acceptance
and physical acceptance must be reported separately.

## Evidence and ownership

- Runtime0200000000a1-13776 read the correct40g target, then inhibited shot
  70bb93fb8b2d8cb650fa946faf48df8a with a generic machine-input gap. It ended
  at47.30g. Shot and scale quality flags were zero.
- A read-only reproduction of snapshot -> data_status -> events returned
  8/32 legitimate frames later than the earlier snapshot, with no reader
  loss or explicit gap. The Python-only ordering candidate is preserved at
  /private/tmp/coffee-stop-event-order-candidate.patch and is not admitted.
- telemetry_task owns qualified decoder state, the live recorder and frozen
  recipe. It publishes machine state and recorder state in separate critical
  sections. A combined reader of those old globals is insufficient.
- coffee_brew_input_t already owns button level/RX/last rising edge and real
  telemetry-gap generation. Ring overwrite means historical reader backlog;
  it is not decoder loss.
- BLE notifications, decoder RX times and snapshot read time use the same
  ESP monotonic clock. Recorder delta freshness must use its own consumed
  scale sample time/generation, not a different latest BLE sample.

## Contract and evidence matrix

| ID | Required invariant | Owner and direct evidence | Establishing package |
| --- | --- | --- | --- |
| CS-STOP | Existing authority applies unchanged. Read skew and history backlog must not prevent its valid direct scenario. Real loss, stale/invalid scale, ownership conflict and unknown pulse outcome retain their existing disposition. | Production recorder -> native publication -> real driver builder -> NativeTransport -> ControlService/OutputStopPolicy -> existing native one-shot; exact40g crossing and one attempt, with negative controls. | STOP-INPUT |
| OS-OBS | A policy observation couples machine/button provenance, shot identity/phase, frozen target and derived weight from one completed telemetry cycle. A reader sees the old complete observation or the new complete observation. | Interrupt writer between ordinary machine/recipe/recorder updates and final publication; assert the published tuple cannot tear. Include start, stop/tail, next shot and recipe selection changes. | STOP-INPUT |
| OS-TIME | Freshness is checked against a final read clock in the same domain. The weight's acquisition time and source generation belong to that derived weight. Legitimate new samples are not classified as loss; truly future, stale or mismatched data cannot authorize a stop. | Scale-first/policy-input-last reads with intervening samples; native consumed sample metadata and current selection/generation checks. Retain500ms policy action-freshness bound. | STOP-INPUT |
| OS-BOUND | The new observation is bounded volatile state. It adds no task, growing history, storage/query/configuration operation, Python callback or synchronization work to UART forwarding. Locks protect copies only. | Production-linked resource/owner witnesses, sizeof/stack accounting, focused build and matched device observation of whole control cycles and UART timing. | STOP-INPUT |

## Delivery package STOP-INPUT

Useful outcome: the running stop policy can use a coherent observation without
draining machine history, and retains the existing single-pulse behavior.
Establish all four rows together; an exported helper without its real Python
consumer is not a separately accepted package.

Native publication belongs to the existing telemetry owner. At the existing
end-of-cycle publish_shot_live_status critical section, publish a small stop
projection from that cycle's decoder-owned brew input, freshly derived live
summary and frozen shot recipe. Do not enlarge the PID input with a full
recipe or couple this projection to SQLite/monitoring status. Readers copy the
complete projection under the existing s_lock, release it, then build responses.
Timestamp the final read after copying with esp_timer_get_time().

The long-lived data plane survives UART stops and MicroPython soft reset. The
projection is initially unavailable, and its authority follows the actual UART
lifecycle in coffee_uart.c: successful committed run admission, stop request,
asynchronous fault and soft-reset cleanup. Reuse the existing UART run
generation and committed/running authority, with a small shared publication
and read fence. A stop/fault disables availability before owner teardown; a
new run has a new generation and admission-time boundary.

An old prepared publication must fail commit after that authority changes.
Old cached state or queued old-run input must not become authorized merely by
receiving a new publication stamp. The proposed private approach rejects input
whose native acquisition time precedes the new run's admission boundary and
keeps the projection unavailable until the required fresh, qualified Gicar and
LCC inputs for that run have been consumed. Verify the existing capture RX
timestamp provenance; do not change the public capture-log format. Bind each
prepared tuple to its run, and validate the same current run at commit and
read. A read straddling stop/restart must not return authorization from the old
run. Reuse existing epoch authority with bounded acquire/release reads where
needed; add no per-frame lock, forwarding callback or task.

A run change invalidates the Python candidate and restores fresh idle
admission. The projection is rebuilt from owner state and is never persisted
or retried. Lack of the new binding reports unavailable, with no fallback to
the old multi-read path. Native image and Python consumer deploy together.

Python retains recipe-threshold policy, eligibility/freshness checks, claim
ownership, one-attempt and unknown-outcome handling. Read external scale status
first for current connection/selection/tare validation, then the compact native
projection last. Validate native delta sample identity/generation and age as
well as external current state. Use the same observation path before a claim
and during post-claim revalidation. Do not compare a newly read sample with an
older snapshot clock or wait/retry until a comparison happens to pass.

Real decoder gaps remain authoritative through telemetry_gap_generation and
known/RX fields. The last physical rising edge remains latched natively, so a
slow Python reader cannot lose the press merely because32 ring entries were
overwritten. A gap during a candidate or a relevant physical press inhibits
that shot; a later clean publication must not erase the candidate's first
failure. Idle admission and immutable shot identity remain required.

The existing pulse executor is retained. It matches the actual original frame,
limits consumption to one application, and rechecks native session/lease. It
does not atomically bind transmission to a shot ID or to every policy input.
Post-read physical changes remain an existing asynchronous handoff limitation;
this package must not claim otherwise. It does not add a generic transaction,
new actuator owner or retry mechanism. If review finds that the required
CS-STOP behavior cannot be met within that boundary, return that concrete
counterexample to design rather than adding an unreviewed execution fence.

## Focused validation and deployment

Use the production projection builder/publication surface in a host witness,
including a reader between old-global updates and the final commit. Cover:
initial unavailable; complete old/new generations; start/tail/rapid next
shot; immutable target despite recipe selection changes; later BLE sample;
stale consumed delta despite a newer fresh BLE sample; generation/selection/
tare change; real decoder loss versus ring overwrite; physical press;
pre/post-claim input changes; claim conflict; exactly one pulse and no retry
after unknown outcome. Exercise the actual main._native_driver adapter.

For lifecycle closure, publish shot A in run N and pause a production writer
after preparing another run-N observation but before commit. Exercise UART
stop, asynchronous fault and soft-reset cleanup; reads must become unavailable.
Start N+1, resume the old writer and deliver queued old-run captures. Neither
may restore usable run-N state or authorize its candidate, including when a
reader straddles the lifecycle transition. Consume fresh qualified N+1 inputs,
observe idle, then start a new shot and cross40g with one ordinary pulse. Show
the authority used at preparation, commit and read. Keep public capture logs
unchanged and use the production fence/publication operations in this witness.

Retain useful existing recorder, pulse, persistence-failure and ownership
witnesses. Replace tests coupled to policy event-draining with stable behavior
checks. Add no test merely to mirror field names or source layout.

Run focused deterministic suites, an exact clean-revision gate and independent
implementation review before authoritative device acceptance. Source commits
and a fresh build_release_bundle.py stage must precede compilation. No flash
while the user is using the machine; verify idle/machine power state before
authorized Wi-Fi deployment. Do not start a brew or turn on machine power
without the user's required OK.

After deployment, first run a read-only coherence/freshness probe with live
UART/BLE traffic. Then observe the user's40g test with stop reason and native
receipt. Record physical outcome and final output separately from requesting a
pulse. Compare whole-owner-cycle/tail timing, internal free/largest block,
stack margin and UART timing under identified workloads. Host timing is not
device timing. Graph rendering is a separate independent package.

## Conditional implementation notes

Expected physical owners: data_plane.h/.cpp for the projection/cache and
publication; shot_recorder.h/.cpp for same-delta sample metadata if not already
available; coffee_uart.c for a detached binding; main.py/native_transport.py for
the actual adapter; shot_output.py for the consumer; focused existing tests.
Prefer a small production-linked pure projection helper if that is needed for
meaningful host concurrency evidence; do not create a generic snapshot framework.

Likely projection fields: publication generation/time, final read time,
button level/RX/last rise, timer known/state and relevant path RX provenance,
decoder-gap generation, shot ID/phase/start/end, frozen target, scale eligibility/
quality/delta and the delta's sample time/source generation/identity. These
field names and representation are not public promises. Keep fixed bookkeeping
within roughly1KiB; avoid large binding objects on the10KiB control stack and
record the actual size and stack evidence. No full recipe JSON is needed in
the recurring policy read.
