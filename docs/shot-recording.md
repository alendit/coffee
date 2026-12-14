# Shot recordings and recipes

This document defines shot-storage and recipe behavior. It is an implementation
contract; host tests do not establish the installed firmware version or physical
machine response. Firmware support and hardware acceptance must be reported
separately.

## Stored entities

Shots are durable domain entities, independent of diagnostic capture logs and
their retention policy. The controller owns a SQLite database at
`/sd/coffee-data/coffee.sqlite3`, outside firmware release directories. Log
rotation and firmware updates must not delete shot or recipe data.

A recipe has a stable ID and immutable numbered revisions. Each revision has:

| Field | Meaning |
| --- | --- |
| `name` | Human-readable recipe name |
| `coffee_kind` | Drink kind, for example espresso or cappuccino |
| `coffee_beans` | Human-readable beans description |
| `coffee_weight_g` | Dry coffee dose in grams |
| `grind_number`, `grind_letter` | Baratza Sette setting, for example `(9, "E")` |
| `target_time_s` | Target brewing duration from normal-brew start when preinfusion is enabled, otherwise from machine brew start |
| `target_output_g` | Target beverage mass in grams |
| `target_temperature_c` | Target brew temperature in °C; nullable when unknown |
| `pump_strength_percent` | Integer pump dimmer target from 0 to 100%; old and new recipes default to 100 |
| `preinfusion_enabled` | Enables the pressure-triggered bloom stage; defaults to false for old and new recipes |
| `preinfusion_start_percent` | Pump dimmer request while acquiring target pressure; defaults to 30 and is bounded to 1–100% |
| `preinfusion_target_pressure_mbar` | Fresh pressure threshold for entering the pressure hold or pump-off bloom; defaults to 3000 mbar and is bounded to 100–11000 mbar |
| `pressurized_bloom_duration_s` | Pressure-regulated hold after target acquisition and before pump-off bloom; defaults to 0 seconds and is bounded to 0–30 seconds |
| `bloom_duration_s` | Pump-off bloom duration after any pressure-regulated hold; defaults to 5 seconds and is bounded to 0.1–30 seconds |

When enabled, the shot starts with the configured preinfusion pump request.
After fresh pressure reaches the target, the existing pressure-target
controller holds the configured pressure for `pressurized_bloom_duration_s`
when it is nonzero. The hold starts at the upper end of the zero-flow range in
the unobstructed calibration. Pressure feedback adjusts drive above that floor.
The pump then turns off for `bloom_duration_s`, and normal
recipe brewing resumes. A zero pressure-hold duration goes directly to the
existing pump-off bloom. The shot valve remains open from preinfusion through
bloom and normal brewing. Pressure must be fresh when the shot is admitted and
while pressure is being acquired; the existing 500 ms freshness contract
applies. If pressure is unavailable or stale at admission, or the target is
not reached within the 30 second acquisition timeout, the shot stops with a
persisted, visible reason. The timeout is a preinfusion policy limit.

The pressure-hold and pump-off bloom deadlines belong to the active shot. A
pump-off command or an aging UART observation does not pause a phase clock or
require another pump-on edge. An observed machine stop, a completed shot, or a
pending stop request still takes precedence over resuming normal brewing.
The Gicar start observation can arrive before LCC enables the brew path. Initial
LCC idle commands pass through without cancelling the admitted shot; after the
path first runs, clearing it releases preinfusion ownership. A requested stop
can also release ownership before the path first runs.

`target_time_s` measures normal brewing only when preinfusion is enabled.
The recording can include loading before shot execution. The inspector labels
`start_monotonic_us` as zero, so earlier readings have negative times. For
simple recipes the pressure hold and pump-off bloom are part of preinfusion.
Extraction durations still begin at pump start.

Cup-onset time cannot precede normal brewing; if the scale already
shows a fresh threshold-crossing weight at that boundary, onset is no earlier
than the boundary. Scale yield continues to include bloom drips. Phase
timestamps and failure reasons are stored with the shot, including an
interrupted bloom's actual end.
Column recording responses stream machine and thermal rows through separate
bounded passes of the existing recording query. Each pass has its own offset and
end marker; thermal rows include the request-to-pump loading interval.
Completion reconciles phase boundaries with the machine stop's receive time:
a queued stop can predate a control-clock transition. Bloom ends at that stop,
and phase starts after it are omitted so the shot remains valid history.

Recipe edits create a revision; they do not rewrite prior revisions. A shot
references both the recipe ID and the exact revision selected when brewing
starts. Changing the selection during a shot affects the next shot. A seeded
`Unspecified` recipe has unknown fields rather than invented dose or target
values, allowing recording before a recipe has been configured. Legacy
revisions retain unknown temperatures and receive pump strength 100 during the
schema migration. The native recipe API keeps its temperature and pump strength
arguments optional for older callers. Archive recipes rather than deleting
referenced history.

The initial beans field is text. Separate bean inventory, grinder calibration,
and drink preparation steps can be added when there is a consumer for them.
The Sette number and letter remain separate fields; they are not converted into
a fictitious linear grind-size measurement.

A shot stores its ID, recipe reference, runtime/firmware/profile identity,
monotonic start and end times, an optional UTC start time when the clock is
valid, completion state, and samples. Monotonic time determines durations.
Restarted firmware never resumes an earlier shot automatically.

## Sampling and metric meaning

Record one sample per five machine cycles, approximately 540 ms at a 108 ms
cycle interval. A cycle is one valid Gicar temperature-response frame. Store
actual interval boundaries and cycle counts; do not impose a 500 ms grid.

The stored pump request is a sample at `interval_end_us`. Its step begins
there. The preceding interval contains no evidence that this request
already applied. Preserve explicit zero requests and break the line across
missing intervals. These samples alone cannot establish actuator timing.
See the [recorded ramp example](shot-graphs/guide.md#what-happened-at-16650-seconds).

New history stores the arithmetic mean of valid pressure, weight and flow
readings within each machine interval, rounded to the stored sensor unit.
The last valid reading's timestamp and sensor metadata locate the average on
the trace. Quality events remain available. After machine stop, weight and
flow use the duration of the last full machine interval until drip capture
ends. The recorder still uses all incoming readings for live signals, drip
settling and final yield. History aggregation runs in the storage owner as
part of the final import; existing shots are unchanged.

Each interval contains mean temperature and the percentage of valid outgoing
LCC heater requests that were ON within that interval. Temperature uses the
same sensor conversion and display offset as the existing prepared machine
state; preserve the offset and metric-definition revision as provenance.
Heat measures requests observed at native UART TX FIFO admission, not physical
heater power or confirmed wire delivery. Native control overrides must be
reflected in the recorded outgoing request value. Original input and transformed
output must not be counted twice.

The recorder has a separate outgoing LCC frame parser. It consumes mirrored
bytes, transformed control output, and generated/injected output only when the
entire capture chunk was admitted to the TX FIFO with a valid timestamp. A frame
can span multiple qualified chunks; count it once at the final chunk's FIFO
admission time. Partial, failed, or dropped output resets this parser and marks
heat quality unknown for the affected interval. Existing display averaging
retains its current separate meaning.

Assign requests by FIFO timestamp to actual cycle intervals. Bound the pending
request buffer. If an observation arrives after its interval was committed,
invalidate that interval's heat value and mark the shot incomplete rather than
silently assigning it to a later interval. The same rule applies to a late
output failure; completed rows can be downgraded by subsequent quality evidence.

Keep observation counts and quality information with each sample. Missing
temperature or heater observations produce unknown values, not zeroes or
interpolation. At normal shot end, preserve any remaining partial interval and
mark its smaller cycle count. Transport gaps invalidate the partial interval
and make the shot incomplete. A stale machine or reboot produces an
interrupted shot rather than a successful completion.

The recorder follows the existing qualified brew-button edge interpretation.
This is machine brew timing. First-liquid timing and cup output are future
scale-derived observations and must remain distinct.

### Cleaning cycle

For the Victoria backflush chord, pair validated original Brew and Hot Water
rising edges within one second. For Brew-first, Brew must remain held when the
Hot Water edge arrives. A same-frame chord also qualifies, and the existing
Hot Water-first chord can qualify on Brew press. If a stock shot already
started, the chord discards its provisional recording. The LCC controls the
cleaning cycle.

Cleaning stays latched through input gaps and UART run restarts. While latched,
brew-button presses do not end cleaning. Firmware ends the latch after fresh,
ordered, checksum-valid original LCC frames report both the top brew lamp and
bottom hot-water lamp ON continuously for strictly more than 2,000,000 µs.
Either lamp going OFF, invalid or missing input, a stale interval, capture loss,
or a UART lifecycle boundary clears the observed interval while leaving
cleaning active; wall-clock publication alone cannot complete it. Transformed
or generated output frames do not establish lamp state.

The MCU and browser show a droplet with the completed flush count. A flush is
one observed original LCC pump ON-to-OFF transition while cleaning is latched;
repeated pump levels do not count. Each new cleaning session resets the count.
If no fresh pump level is available at entry or after a capture gap or UART
restart, counting resumes from the next fresh baseline and the display adds
“+” to show that a lost cycle may be missing from the observed count.

On completion, firmware clears the cleaning timer and rebases physical-button
and logical brew-egress state. A held brew level cannot start a shot: firmware
must observe release before the next physical brew rise starts ordinary shot
handling. A full controller reboot loses the in-memory cleaning latch. The
lamp-based completion rule and physical cycle behavior still need device
validation.

## Ownership and durability

The native telemetry owner detects shot transitions and aggregates cycle
groups. It passes bounded immutable recording events to the existing native
SD storage owner without waiting. SQLite connections and statements belong to
that storage owner. Python, HTTP handlers, display composition, and UART
forwarding do not perform database I/O.

Use a pinned SQLite amalgamation with an application-owned VFS over the IDF
filesystem. The VFS must implement actual reads, writes, file size, truncate,
and sync with errors propagated. A single application owner enforces exclusive
database access; the port must reject conflicting opens instead of pretending
that missing filesystem locks are working locks.

Use persistent rollback journaling (`journal_mode=PERSIST`) with
`synchronous=NORMAL`, and verify both settings when opening the database. WAL
and shared memory are unnecessary for the single-owner database. Let SQLite
finish hot-journal recovery before reuse; application cleanup must not delete a
pending journal. After successful recovery, SQLite may remove or zero the
journal. SQL foreign keys, transactional migrations, bounded memory/query
results, and version checks are part of opening the store. Unknown newer schema
versions and corrupt databases produce a storage error without recreation or
formatting.

`NORMAL` retains filesystem syncs but provides less protection against power
failure than `FULL` with rollback journaling. Unfinished recordings may be lost;
power failure can also damage the shared database, including recipes.

Schema version 6 adds nullable `recipe_revisions.target_temperature_c`. The
migration leaves existing revisions and shot references intact and does not
infer temperatures for historical recipes.

Live timing, scale derivation, and output-stop policy progress independently of
history persistence. The storage owner keeps the active shot summary and
sequence state in RAM. It appends machine intervals, scale, pressure and
thermal readings to SQLite TEMP tables with `temp_store=MEMORY` using prepared
inserts. Thermal pre-context and loading readings use the same staging before
START. Recipe operations may flush the TEMP transaction while the recording is
still in memory.

The five-second qualification rule uses a full machine sample or a normal
machine stop at or after 5,000,000 µs. Exactly five seconds qualifies. A stale or
interrupted terminal timestamp alone cannot qualify a short brew, nor can a
long scale tail. Unqualified shots are discarded. Existing historical short
shots remain unchanged.

A qualifying terminal with no scale tail, or the closure of an open scale tail,
triggers one main-database transaction. It writes the shot summary once,
applies staged heat corrections, and imports samples, thermal context and
aggregated scale and pressure readings. Successful import, cancellation and
unqualified shots clear their staged rows. Late thermal recovery readings and
pressure corrections follow the durable update paths after close.

The storage worker defers optional capture/log, flow-debug and resource-history
work while a native brew request is loading or running, a pump shot is active,
or recording events remain queued. It rechecks before each optional operation;
an operation already in progress cannot be preempted. Recipe access remains
available during brewing.

Recording events drain before queries and thermal learning. After thermal
close the worker reads up to 64 thermal rows per turn, seeks from the last
trace index, and feeds all delay candidates including the prior in one pass.
The next turn checks the recording queue again. The fit shares the query
buffer, so queries resume when the fit releases it.

Loss of individual readings can leave a retained shot with gaps. Lost
stage transitions can mark it incomplete with the storage-loss flag.
Failure to admit a recording or loss of a required boundary discards it.
A matching primary or secondary
out-of-queue loss latch is applied before a queued close can start import.
Acknowledging storage loss leaves the live recorder's identity, sequence,
baseline and fresh weight intact. Actual machine/scale input gaps retain their
quality checks and can inhibit automatic stopping. The existing
`shot_admission_dropped` and queue-drop counters expose discarded history.

Import failure rolls back once and does not replay an uncertain commit.
SQLite errors retain their existing connection-invalidation rules. A reset
before finalization loses the unfinished TEMP recording. Legacy active database
rows are still marked interrupted on opening the database. A storage receipt
describes completed work; queue admission is
not durable success. Device timing and physical power-loss behavior remain
unverified by host tests and compilation.

## Public access

Expose `recipes`, `pump`, and `shots` through the existing workspace framework.
Recipe creation, revision, archival, and selection use bounded asynchronous
jobs. Shot listing, detail, and paged sample reads use the same storage owner
and job mechanism. Caller-supplied entity IDs and expected recipe revisions
allow an uncertain write outcome to be inspected before any retry.

The additive `GET /v1/shots/statistics` route reads compact summaries through
that same storage job. Supply `from_utc_us` and `to_utc_us` as UTC epoch
microseconds; the interval is half open, `[from_utc_us,to_utc_us)`. The
optional `limit` is 1–8 and defaults to 8. Callers convert their calendar
boundaries to UTC before requesting the page.

Statistics count shots with a recorded machine end and a completion status of
`complete` or `incomplete`. A gap in an otherwise finished shot's recording
does not exclude its count, recipe dose, or measured cup yield. Interrupted
shots and shots without a recorded end are excluded.

The first response returns `snapshot_rowid`, `items`, and `next_cursor`.
Each item contains `id`, `start_utc_us`, `recipe_id`,
`recipe_revision`, `recipe_name`, `dry_dose_g`, and
`final_yield_cg`. Dose is read from the shot's immutable recipe revision and
is `null` when absent or nonpositive. Yield is centigrams; `null` means
unknown and zero is a measured value.

When `next_cursor` is non-null, request the next page with the same
`from_utc_us`, `to_utc_us`, and `snapshot_rowid`, plus the cursor's
`start_utc_us` as `before_start_utc_us` and its `id` as `before_id`.
The fixed rowid snapshot excludes shots that become durable while pages are
being read. The descending start-time and ID cursor gives deterministic,
non-overlapping pages. A null `next_cursor` ends the read. Existing
`GET /v1/shots` pages are unchanged.

The pump area reports the configured recipe strength separately from the
desired and last acknowledged dimmer level, including the measured line
frequency and calibration state. Its override operation accepts an
exact active shot ID or the current idle generation; an idle override is armed
for the next shot and is discarded if the selected recipe revision changes.
Active overrides remain controller-owned through browser disconnect and clear
at machine end or explicit reset. The dimmer is powered by the switched pump
supply, so calibration/readiness can arrive after pump energization. The
controller reports waiting, ready, and errors, rejects line-frequency
measurements outside 45–65 Hz, and records an accepted level after its SET
acknowledgment. Diagnostic GET readback is separate. After a missing SET
response, the owner automatically retries the latest target with bounded
backoff and keeps output unknown until an ACK. Dimmer changes do not delay or
alter machine pump/valve protocol signals.

### Automatic target flow

Browser Settings expose target-flow enablement, first-drop delay, ramp/hold
tuning, and an optional pressure ceiling; the task view retains the immediate
enable/disable control and phase status. These settings persist in a versioned
NVS record across shots and controller restarts. With no saved record, the
defaults are On, 1000 ms, 2 percentage points/s ramp, 95% target-flow handover,
5 percentage points/(g/s)/s hold gain, 5 percentage points/s maximum hold
change, 500 ms filter, deadband `max(5% of target, 0.05 g/s)`, and pressure
ceiling off (0 mbar). Legacy enable/delay records load with these tuning
defaults and are rewritten in the current format on the next settings save.
Startup restores settings before machine forwarding starts. Updates change
native settings and queue the NVS write on the existing storage worker; a
pending receipt is not yet a durable save. Status reports confirmed saves and
failed or unknown outcomes. Unreadable or corrupt records are retained and
reported, with runtime defaults used instead of silently replacing them.
Tuning changes apply to the next shot; disabling during a shot immediately
releases automatic control. The native pump owner captures the selected recipe
revision, output, duration, and recipe pump strength at shot start. Its target
is `target_output_g / target_time_s`. During preinfusion, flow feedback waits
for normal brewing; the confirmed cup-onset time is anchored no earlier than
that stage. It never revises recipe history.

Feedback starts from the recorder's confirmed cup-onset timestamp: the first
filtered sample at least 0.3 g above the established scale baseline, confirmed
by three readings spanning at least 200 ms. The delay is configurable from 0 to
5000 ms. A new, accepted scale flow sample at or after onset plus delay can
adjust power. Flow must be nonnegative, at most 10 g/s, from the current scale
epoch, and no more than 500 ms old. Missing or invalid flow freezes the last
bounded command and does not accrue control time. A tare, selected-device
change, disconnect, or scale-generation change during a shot inhibits automatic
control for the rest of that shot, even if it occurs before cup onset. A finite
positive recipe ratio has no additional target ceiling; unattainable values
reach a visible pump-power limit.

The controller ramps upward from the current drive at the configured rate,
without integrating startup flow error. At or above the handover fraction of
target, it latches hold for the rest of the shot without changing the command
on that transition sample. Hold starts from the current drive and applies
bounded incremental changes from instantaneous filtered flow error and actual
elapsed time. Inside the deadband it keeps the current drive; there is no
recipe-base spring or carried ramp integral. Samples are deduplicated and
control steps use actual sample elapsed time up to the existing 500 ms
freshness bound. A configured pressure ceiling (0 disables it) blocks increases
when fresh pressure is at/above the ceiling or pressure is missing/stale; it
never blocks flow-driven reductions. Status distinguishes ramp and hold and
reports latched tuning, pressure inhibition, target flow, desired drive, and
acknowledged drive.

Manual shot or pending overrides take priority. With target flow off, “Use
recipe” restores the recipe strength immediately. With target flow enabled on
the active shot, the button clears manual ownership while preserving the
current power as the controller's handback point; the controller resets its
filter and resumes the latched ramp or hold phase with a fresh eligible sample.
If that shot's scale epoch was already invalidated, the last command remains
held until the next shot. Device response and flow behavior under active
brewing still require physical commissioning; host tests do not establish
electrical power or pressure response.

The current selection and recording health are prepared snapshots. Recipe
and shot rows are read through storage jobs, not by mounting the SD card in
MicroPython. Human and agent clients share these domain operations. A generic
unrestricted SQL execution service is not required for this increment.

## Diagnose an interrupted shot

Start with `shot_detail.stop_reason` and `end_monotonic_us`. A native shot
with missing intervals can be `incomplete` and still have a confirmed
`manual_stop`, `weight_stop` or `profile_finish`. A null reason means no
native stop was recorded. Schema 24 adds this nullable field and leaves
existing rows unchanged. Firmware limited to schema 23 cannot open a
migrated database.

For older recordings, check the controller's stop decision before another shot replaces it. Read
`workspace.area("configuration").current()["last_stop"]` and match its
`requested_monotonic_us` to the shot on the same runtime. Subtract the shot's
`start_monotonic_us` from the receipt's `monotonic_us` to get elapsed time at
the stop decision. Compare that with `end_monotonic_us`, which can mark an
earlier loss of recording. A last weight at that point is only a partial yield.

If a later shot has already started, check its `thermal_samples` prehistory
on the same runtime. Subtract the **interrupted** shot's `start_monotonic_us`
from each sample's `at_us`. The last active and first inactive
`path_owner_id`, `pump_on` and `valve_on` observations can bracket the change
in controller output. These samples cannot identify the stop reason or
confirm physical actuation.

Quality flags 68 combine a telemetry gap (4) and stale machine data (64).
Older firmware also used this combination for a gap in forwarded Gicar
frames. Those recordings can end before the actual stop. Check incoming
machine samples and the forwarded stream separately when available.

During native execution, a forwarded gap now marks history incomplete (4)
and discards the partial interval. The next valid frame resumes recording.
The native start and matching stop define the timer. The telemetry task
feeds ordered scale samples to `BrewCupMetrics` and publishes its weight,
flow and sample identity for both Time priority and predictive stop. The
target comes from the same pinned request. Stock shots still depend on
button edges. Loss of actual machine or scale inputs retains its own checks.

A forwarded Brew press can leave a stock timer running without a recorded
shot. While this timer is alone, the display omits the previous request and
the selected recipe's targets. The timer clears after more than two seconds
of fresh, ordered Victoria idle commands (`00 07 00` with the heater bit
masked), with buttons released and steam inactive. A modified command or
a stale interval breaks the observation. Recovery removes the provisional
graph window without creating a result. It cannot end a native shot, an
active recording, a scale tail or cleaning.

Run the host interruption cases from the repository root with

```sh
python3 -m unittest tools.test_native_brew_data_plane \
  tools.test_native_transport.NativeCoreTests.test_stop_input_publisher_is_complete_and_rejects_paused_old_run
```

The cases inject a forwarded gap at 6.176463 s (0.9 g) and 40.303096 s
(22.9 g) with recording enabled, disabled and rejecting writes. The two
points come from the December 12 Cremina shots. Intermediate samples and
the continuation to the predictive threshold are synthetic. This checks
controller behavior given a gap. It cannot establish what caused the
original interruptions.

## Replay a pressure handoff

Run the host replay from the repository root with Python 3, Git and a C++ compiler. The capture uses read-only controller requests. By default it checks the two newest recordings and requires both to be complete. Pass shot IDs to reproduce a particular investigation. Keep the JSON capture under `.local` so another session can use the same inputs without contacting the controller.

```sh
python3 -m tools.replay_pressure_handoffs \
  --config /path/to/private/workspace.json \
  --save-input .local/replays/pressure-handoffs.json
```

Replay that capture against the working tree and the build immediately
before the pressure handoff change. Look up the build by its firmware
version so the example also works in a clone of the public repository.
Each run compiles the saved recipe and runs the native pump decision on
the host. The output shows the prior recorded drive, the first recorded
request after entry and the request the replay produced at the handoff.

```sh
python3 -m tools.replay_pressure_handoffs --input .local/replays/pressure-handoffs.json
previous=$(git log -1 --format=%H --grep='stamp firmware 20261211144412' -- firmware/version.txt)
test -n "$previous" && python3 -m tools.replay_pressure_handoffs --input .local/replays/pressure-handoffs.json --ref "$previous"
```

The capture uses the shot's exact recipe revision and the time-based stage advances in its stage trace. For each pressure-to-pressure advance, it uses the nearest valid filtered pressure within 500 ms and the pump request recorded at the previous sample close. It uses that request as a proxy for the acknowledged drive and aligns any pressure sample taken just after the transition to the handoff for replay. The report shows the original pressure sample offset. Calibration comes from the live controller at capture time. Check its provenance before comparing a shot recorded on another runtime or before a calibration change.

This replay isolates one control decision at a recorded boundary. The shot history supplies sampled observations, so pressure-triggered advances, intermediate commands and the puck's hydraulic response require finer observations. Use a live shot to verify the measured pressure response to a changed drive command.

## Verification and future extension

Acceptance must cover recipe history after edits, five-cycle aggregation at
irregular cadence, split mirrored output, transformed and injected heater
requests, partial/failed/dropped output, late output, partial intervals, gaps,
interrupted shots, query bounds, database reopen, migrations, I/O failure, and
preservation under capture-log rotation. Exercise the actual SQLite engine and
custom VFS on the host, then compile both firmware images through the stamped
release workflow. Physical SD durability and machine timing remain separate
hardware evidence.

BLE scale acquisition, baseline-relative output, cup flow and first-liquid
timing are implemented; see the [scale integration brief](ble-scale.md) for
protocol details and bench evidence. Output stopping uses the captured recipe
target and native live metrics independently of history storage. The
[completed-shot persistence plan](completed-shot-transactions-plan.md) records
the spool/import boundary and host acceptance scenarios. Physical stopping and
target resource behavior require separate device acceptance.

References: [SQLite VFS interface](https://sqlite.org/c3ref/io_methods.html),
[SQLite journaling and synchronous settings](https://sqlite.org/pragma.html),
[Baratza Sette 270 manual](https://assets.breville.com/ZCG1270/manual-sette270-v2.1-en.pdf).
