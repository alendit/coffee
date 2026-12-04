# Scale data in shot recordings

The first release records BOOKOO measurements and explicit quality events in
SQLite. Temperature and requested heat retain their existing five-cycle
intervals. Scale acquisition, signal processing and shot event construction
remain native; the existing storage worker remains the sole SQLite writer.
No scale event may affect UART forwarding or machine actuators.

## Time and compatibility

Keep the recorder's current logical machine-brew transitions. They are derived
from qualified Gicar frames and the existing button-toggle parser, rather than
being a new claim about pump or valve state. Preserve `end_monotonic_us` as the
machine recording end used by existing clients. A normal machine stop must be
persisted immediately, even while a scale tail remains open. Expose scale-tail
completion separately; extending capture must not lengthen machine duration.

Each scale row retains receive time, sequence, connection generation, signed raw
and filtered weight, reported flow, scale timer, display unit, battery, smoothing
and raw byte 18. Receive time aligns observations; it is not exact physical
measurement time. Persist every admitted notification assigned to a shot,
including final drips, rather than publishing only each manager batch's latest
sample. Keep a separate bounded page for scale rows and quality events.

Additive migration must preserve existing shots and immutable recipe revisions.
Older shots have absent scale data and unknown new timing/yield fields. Reopen
must retain committed rows and mark unfinished recordings interrupted. Never
invent a stop, onset or final yield after an interrupted recording.

## Provisional native policy, revision 1

These defaults make offline implementation and replay possible. They have not
been validated by a nonzero pour or shot and must not be described as tuned.
Keep them together as named native policy constants and store the revision.
They are not browser settings in this release.

| Decision | Initial rule |
| --- | --- |
| Baseline | Before brew start, at least five fresh readings spanning at least 500 ms within a 750 ms window; filtered-weight range at most 0.20 g; latest reading at most 250 ms old |
| Continuity | Same selected device/generation; no interval over 500 ms and no known handoff loss |
| Cup onset | At least 0.30 g above the baseline for at least three consecutive readings spanning at least 200 ms; retain the first candidate's receive timestamp |
| Stable tail | At least 2 s of continuous fresh readings after machine stop with filtered-weight range at most 0.20 g |
| Tail bound | End at 10 s after machine stop if stability has not been established |
| Discontinuity | A filtered-weight fall exceeding 1.00 g between readings at most 500 ms apart is a diagnostic discontinuity, not proof that a cup was removed |

Use the native median-of-three filtered weight for these decisions. Preserve
raw signed weight and the scale's reported flow for diagnosis. Nonzero reported
flow alone is not cup onset: the idle capture already contains small nonzero
flow values with constant zero weight.

The scale's observed zero after automatic shot-start tare establishes the shot
baseline. Otherwise, use a stable pre-brew baseline. Do not rebase after a gap,
manual tare or device change within a shot. A missing prefix before onset means
the first arrival time is unknown; do not infer it from the next positive sample.
A confirmed onset before a later gap can remain recorded, with the later quality
boundary retained. Store the observed baseline and its time/span with the shot;
the rolling pre-brew buffer need not duplicate samples already attached to a
previous shot.

Keep a nullable signed last-observed weight delta for partial diagnosis. A final
yield is complete only with a valid baseline, an uninterrupted eligible series,
a stable tail, and a nonnegative result. Timeout, interruption, missing data,
unverified or manual tare, device change or discontinuity leaves final yield
unknown, while preserving the last observation and the reason. A measured zero is a valid zero; missing
data must never become zero. Cup duration is separate from machine duration and
requires a confirmed onset and an observed scale end.
Onset detection continues across machine stop, including a candidate first
observed or confirmed during final drips. The observed scale end includes the
stability-confirmation interval; it is not an exact last-drop timestamp.

## Lifecycle and quality

If no eligible scale stream exists at machine start, keep the existing
machine-only recording lifecycle. If an eligible scale stream exists, machine
stop closes the machine interval and opens the bounded tail. Machine samples
must not continue accumulating during that tail. Tail stability considers only
post-stop samples. A new brew closes a previous open tail as interrupted by a
new brew before starting the next shot; one sample must not belong to both.
Machine transport failure during brew ends the machine recording without
opening a drip tail. After a recorded stop, machine telemetry gaps neither
close the scale tail nor mark a gap in the scale stream. Machine recording
quality flags do not prevent an observed stop from opening the scale tail.

Scale quality is independent of machine-temperature/heat quality. A disconnect,
stale stream, malformed packet, generation gap, ingress loss or device selection
change produces a typed timestamped marker and scale quality flags. It must not
by itself stop otherwise valid machine sampling. Preserve the existing global
storage-loss handling when durable recording itself fails. Expose queue capacity,
depth/high-water and loss; a full queue must not silently thin the scale stream.

Freeze the selected device identity for a shot. A reconnect to that identity is
a generation gap; another device must not silently contribute measurements.
Record the request and disposition for each tare. Manual tare invalidates the
derived baseline once it is submitted or its write outcome is unknown. A later
observed zero does not prove the command caused it. Never retry an unknown
tare outcome.

The telemetry-owned recorder assigns shot membership using receive timestamps,
including delayed handoffs near start/stop. Tests must exercise backlog and
boundary ordering; processing time must not silently move a measurement into
the wrong shot. Keep handoffs bounded, nonblocking and free of I/O. Copy shared
data under short locks, then decode/process outside the locks. No new worker
task is needed. Capacity choices are explicit memory/backlog budgets, not proof
of target throughput; actual SD latency, no-drop cadence and RAM admission need
device validation under matched active traffic.

## Flow charts and optional output stop

The CoreS3 task view uses one temperature/heat/flow chart. Recipe target time
defines its x span (30 seconds when unknown); samples after target time or
machine end are clipped. Flow uses the selected scale's reported values and a
fixed 0–2.5 g/s scale, independent of temperature and heater duty. A bounded
76-bin trace retains the complete target span. Stale readings, disconnects,
scale identity changes, tare boundaries and quality events create gaps. Shot
history excludes the post-machine drip tail from the chart. The browser task
view should use the same prepared trace and metrics rather than recomputing
them from Bluetooth state.

Total duration is machine start to machine end. Liquid-flow duration starts at
the existing confirmed cup onset and ends at machine end. Average flow is the
valid baseline-relative mass increase divided by that liquid-flow duration.
Unknown baseline, onset, gaps or quality failures produce an unavailable value;
missing scale data is never rendered as zero.

Stop-at-output is enabled on startup and waits for fresh idle telemetry before
arming for the next shot. The browser can disable it for the current session;
the next restart enables it again. It has no separate global gram target: the
policy reads the output target from the immutable recipe snapshot for each
shot. If that target is unknown or outside the supported range, the shot is
inhibited without a fallback.

At most every 100 ms, the policy checks the baseline-relative weight delta. If
the consumed scale sample includes fresh, plausible positive flow (at most
10 g/s), it estimates settled yield as current output plus runout plus flow
times delay. Runout is adjustable and defaults to 0 g; delay defaults to 500 ms. It caps the
correction at the smaller of 25% of the recipe target and 10 g. Missing or
invalid flow falls back to the actual target threshold; stale or mismatched
consumed samples fail the existing freshness and provenance checks. Crossing
the actual target remains eligible for a valid shot. Settings apply to the next
shot and reset to defaults after restart. Flow-delay compensation remains
active with zero runout; neither setting guarantees the final cup weight.

The policy requires an eligible active shot, fresh machine and selected-scale
samples, the same scale identity, and fresh original brew-button input. The
recorder owns the shot baseline. When it observes a valid startup tare, the
cutoff uses the new baseline-relative weight. It attempts one
bounded native brew-button press and never retries an uncertain outcome. Stop
status includes the predicted yield, correction, decision time, shot ID, and
consumed scale sample identity. Requested and observed stopped are distinct
statuses. Physical stop behavior and overshoot still require device acceptance.

The final Python check and native next-frame admission are not atomic. Physical
stop behavior and overshoot require device acceptance with a working scale;
disabled-state deployment alone does not establish those properties.

## Learned stop compensation

The configured runout and delay remain the user baseline. A separate signed
correction is added to `runout_g + flow_g_s * delay_ms / 1000` before the
existing zero clamp, correction cap, and actual-weight guard. A positive
correction predicts more tail and stops earlier; a negative correction reduces
the predicted tail and stops later. The bounded update is
`clamp(old + 0.25 * clamp(final_yield_g - target_g, -1, +1), -3, +3)` grams.
These limits and gain are conservative engineering guardrails, not values
identified from measured boiler dynamics. Delay stays fixed by the learner.

Each stop candidate snapshots its correction, recipe, configured runout and
delay, scale identity, and runtime epochs. Learning is eligible
only after the same shot's automatic stop is observed and the native recorder
reports a complete `stable` scale tail with a final yield and zero shot/scale
quality flags. The native tail requires two seconds within 0.20 g and sample
gaps no larger than 0.5 seconds, with a ten-second maximum. A final yield is
therefore unavailable at pump stop. Manual stops, uncertain pulses, new brew
before tail settlement, manual tare, device changes, scale discontinuities, or
telemetry/epoch changes reject the observation.

The correction is applied only to a later shot candidate after its storage
commit; it never changes the current shot's threshold. One active learned
profile is keyed by recipe identity/target, baseline runout/delay, and scale
address. A baseline or profile change starts from zero rather than reusing a
correction from another identity. Tare and connection epochs reject the current
observation without erasing a profile for the same properly baselined scale.
The native storage task commits the versioned correction and last-trained shot
ID together, preventing a repeated update after restart. Uncommitted candidates
are discarded on reboot; old stored shots without automatic-stop provenance are
not backfilled. Storage errors preserve the last committed correction and are
reported in `output_stop.learning`. `POST /v1/auto-stop` accepts
`reset_learning: true` to clear the learned correction without changing the
user baseline.

## Ordered implementation

1. Add the typed native stream, SQLite migration and bounded page, preserving
   current machine lifecycle. Verify each admitted notification persists once,
   machine samples remain unchanged, scale quality is separate, and reopen and
   loss behavior are explicit. Reserve the timing/yield fields defined above.
2. Add the native baseline/onset/tail policy and compatibility-preserving stop
   update. Exercise overlap, delayed boundaries, stale/gap/tare/device changes,
   interrupted tails and timeout using deterministic production-linked replay.
3. Add browser live telemetry, explicit connection/selection/tare actions and
   shot scale/timing presentation. Keep unavailable data visibly absent.

Each package is committed and accepted separately. A stamped integrated firmware
build follows source acceptance; deployment, physical bench acceptance and
matched target performance remain distinct gates.

Package 1 passes source/host acceptance at `473f90d`. Tests include detached
notification batches through the real SQLite engine, delayed samples across two
shots, pre-start markers, idle progress, loss ranges spanning shot boundaries,
tare submission, bounded pages, old-schema migration and interrupted reopen.
Parent acceptance also ran the production codec/recorder/store/JSON/VFS witness
with the production SQLite wrapper under ASan and UBSan. Host queue layouts are
39,936 bytes for shared telemetry input, 5,120 bytes for pending scale input and
9,216 bytes for storage events, all allocated in PSRAM. These figures do not
establish Xtensa alignment, target RAM admission or SD throughput. Package 1
preserves immediate machine close until package 2 adds the independent tail.

Package 2 passes source/host acceptance at `35b571e`, including a parent rerun of
90 focused tests and ASan/UBSan with the production SQLite wrapper. Schema v5
retains historical baselines after invalidation, independent machine/tail ends,
nullable yield and the policy revision. Deterministic replays exercise onset
across machine stop, loss entirely within the tail, generation/discontinuity
boundaries, tare, idle baseline recovery, timeout and interrupted reopen. A
production-publisher witness checks the live tail summary. The additional
pre-brew/tail windows occupy 672 bytes in the host layout; target allocation,
performance and physical policy validation remain pending.

Package 3 passes source/host and rendered-fixture acceptance at `9724ce8`.
The browser pages scale events only for the selected recording, breaks plotted
lines at quality boundaries, distinguishes unavailable yield from measured
zero, and reloads an open tail without changing machine duration. Live state
reads use the native summary, and scale actions use a bounded typed request
receipt with explicit runtime/client/request identity. Tests cover delayed
responses, single-write tare reconciliation, changing selections and old shots.
These checks do not establish controller BLE or physical measurement acceptance.

The integrated artifact `20261021174629` passes build and bundle acceptance from
clean stamped source `cc1f502`, including all three packages and build-preflight
copy/fixture corrections. Both main and recovery images fit their intended
slots; the parent independently checked their source identity, payload hashes,
bootstrap layout and native owner configuration. See the
build record.
No firmware was deployed. Device startup/internal-RAM admission, matched live
workloads and physical onset/yield policy acceptance remain pending.
