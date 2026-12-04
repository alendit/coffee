# DimmerLink startup calibration

See the [2 November pump/display investigation](dimmerlink-failure-20261102.md)
for the later intermittent failure, recovered live diagnostics and repair order.

Implementation commit `3da8ca815d4648f0177e799e2b92ddb0e240d7b7` adds startup
calibration and pump indicators to the existing native UART owner and the
CoreS3/browser headers. Commit `26800c7` fixes the C linkage of the native
authority bridge exposed by the firmware linker.
Commit `2dbc5cf` corrects production service-session coexistence; `b41a35c`
uses the pinned MicroPython boolean predicate for its native argument check.
Commit `4b874c7` moves the build identity below the title after a physical
capture revealed overlap with the connection icons.

## Behavior

With fresh idle machine inputs, the controller supplies pump AC for at most
three seconds per attempt, with the valve closed. It sends best-effort SET 0%,
waits 200 ms after enabling AC, sends UART RESET, and verifies plausible mains
frequency (45–65 Hz) and GET 0%. Failed attempts retry after ten seconds off.
Missing mains or unknown/stale machine state defers calibration. Real machine
activity, manual control, and overrides preempt it. The normal persistent
control service carries an explicit native role and can retain heater/LED
owners during startup. Its pump/valve owners preempt startup; raw/manual
sessions retain precedence. Service sessions cannot publish raw plans or inject
raw frames. The existing native UART
egress retains a bounded pump-off obligation until it sends OFF or a newer
machine command actually supersedes the startup output.

This historical build used UART2 at 115200 8N1, GPIO2 TX and GPIO1 RX. Current
standard Port A wiring uses UART GPIO1 TX/GPIO2 RX or I2C GPIO2 SDA/GPIO1 SCL.
All pump UART transactions now space command transmissions by at least 100 ms and recheck ownership after
waiting. Forwarding does not wait for those UART transactions or Python.

The pump icon is red when disconnected, amber when connected but not yet
calibrated, and green after validated calibration. Idle zero output is separate
from the selected recipe strength. A startup banner alone does not confirm
calibration. Connection/calibration status reflects observed protocol results;
idle success sleeps until work arrives rather than continuously probing.

## Normal adjustment repair, 31 October 2026

Commits `203f6b4` and `c753e60` replace the normal read/set/read sequence with
one latest requested percentage and one native UART worker. After waiting for
the existing 100 ms minimum command spacing, the worker takes the latest
target, sends SET, and consumes its acknowledgment. A newer percentage waits
for that command to finish; it does not cancel the reply. Normal adjustments
send neither GET nor FREQ. An acknowledgment timeout leaves output unknown and
stops further normal commands until the user explicitly requests recovery.
Shot and flow changes preserve that error; they do not authorize recovery.
The manual-only recovery policy described in this historical section was
superseded by the [automatic retry change on 2 November](dimmerlink-failure-20261102.md#automatic-set-recovery).

The default idle target is 100%, including after startup synchronization and
manual shot end. A shot uses recipe strength unless an explicit manual idle
setting was made before it started. With flow tracking enabled, that setting
seeds automatic control; feedback can adjust it after cup onset and the tracking
delay. Without tracking it carries into the shot as a manual override. A manual
change during a shot suspends tracking. Ordinary idle 100% does not override the
recipe. Shot end clears the manual override, and the idle reset action returns
to 100%. Automatic output-stop holds the current request until a newer original
LCC frame confirms both pump and valve off, then restores the latched shot recipe
percentage. Logical recorder end alone cannot release that hold. The browser slider
shows the requested target independently of the last accepted command and last
reported GET value. A historical readback does not establish current output or
physical pump power.

Production-linked host witnesses cover flow updates arriving every 100 ms,
updates during an outstanding acknowledgment, timeout latching across flow and
shot transitions, explicit recovery, idle/shot targets, and startup safe-off
ownership. Browser checks cover stable slider targets during editing, pending
writes, and changing readbacks. These checks establish software behavior, not
DimmerLink reliability under continuous physical operation.

The reported working order was machine off, start controller, then start
machine. The failing order was machine on, start controller, machine off/on,
then a shot whose pump did not engage. The controller also reportedly crashed
when a shot stopped. Before the user's power cycle, ping and TCP port 80 worked,
but dashboard and state requests returned no bytes before their timeouts.
After the cycle, build `20261030191247` responded and reported successful 49 Hz
startup calibration. No retained panic record or subsequent USB crash output
was captured. These observations do not establish the cause of the hang or
crash. Startup synchronization remains unchanged; a machine input gap is not
treated as proof that DimmerLink lost power or needs another reset.

The recovered idle-machine profile on runtime `0200000000a1-12355` covered
10.741 seconds: storage used about 79% of one core and the pump worker about
0.004%. Five state requests had median latency 2.787 seconds. User/browser
activity was uncontrolled, so this is a diagnostic baseline, not evidence of
an improvement. Physical checks of both startup orders, the machine power
cycle, and shot-stop behavior remain required after deployment.

## Verification and release

Final parent acceptance: 262 host tests passed, one skipped, across native
transport, pump strength, brew runtime, display UI, task view, ownership seams,
coffee control, native brew-temperature control and manual control. Browser
app and browser workspace checks passed. Witnesses include stale/steam inputs
mid-pulse, cancellation during GET, lease cleanup without incoming frames,
manual-session preemption, actual newer command supersession, generated-command
admission, retry wakeups and all three indicator colors.

Main and recovery built successfully from final stamp/tag
`20261030172014`, commit `3e7c761`. Bundle:
`/private/tmp/coffee-uart-build-20261029/artifact-dimmer-startup-service`.
Release identity:
`4b2648f52de6034ca9fe68a538670fe791004b42da4b5be88afbc619b05ca990`.
OTA main: 9,976,896 bytes, SHA-256
`f735d992857015d357e6f113c8253d6b10529391027af60992eb1084b4361d9c`.

Mains was off and the shot owner idle for OTA. Fragmented internal memory
required a controller reboot before upload; unknown reset outcomes were
reconciled by changed runtimes and never replayed. Upload and image verification
completed, and final activation was sent once. The candidate was confirmed GOOD
on runtime `0200000000a1-15731`. Evidence:
`/private/tmp/coffee-dimmer-final-boot.json`,
`/private/tmp/coffee-dimmer-final-upload.log`, and
`/private/tmp/coffee-dimmer-final-activate.log`.

An earlier candidate rolled back after the 150-second boot watchdog expired
inside `release_payload_cold_install`, before application workers started. To
avoid that bottleneck, the exact deterministic payload was reproduced from the
built algorithm asset and release sources, matched against the bundle identity,
transferred compressed, and streamed into an inactive cache directory. Every
file digest and the overall payload digest were verified before writing the
installed marker and atomically renaming the cache. The current GOOD cache was
preserved. An obsolete cache was removed only after native slot metadata proved
neither slot referenced it. No watchdog or health criteria were relaxed.
Cache evidence: `/private/tmp/coffee-precache-final.log`.

Live startup initially deferred forever because the first implementation treated
the controller's own persistent service session as manual control. The explicit
role and mask correction was then built and deployed. With mains on, native
observations now show repeated bounded pump-on/valve-closed frames (`0x10`),
followed by both off (`0x00`) and ten-second retry gaps. Two sampled attempts:

| Controller ticks, ms | Observation |
| --- | --- |
| 104545 | Priming admitted |
| 104799 | Pump on, valve closed |
| 107842 | Both off, retry wait |
| 118006 | Next priming attempt |
| 118156 | Pump on, valve closed |
| 121400 | Both off, retry wait |

Initially DimmerLink returned no FREQ reply after RESET (`frequency_no_ack`),
leaving calibration invalid and the indicator red. Mains was turned off and a
physical interruption of DimmerLink VCC was requested, since a controller
software reset does not guarantee interruption of the module supply.

The user subsequently clarified that VCC is connected to Port A's 5 V pin;
the earlier description of an independent 3.3 V feed was incorrect. Actual VCC
and any voltage conversion remain unverified. A requested guarded software
power cycle (OFF, five-second wait, ON) completed, but `getExtOutput()` remained
false before and after, so no physical power cycle was established. Calibration
continued to report `frequency_no_ack`.

After the user manually power-cycled DimmerLink, the unchanged firmware's
automatic retry succeeded on runtime `0200000000a1-15731`: startup state `ready`,
UART connected without error, valid 50 Hz mains frequency, and valid GET 0%.
Both pump and valve bits were off in the final forwarded LCC frame
(`80 00 07 00 07`). Request evidence:
`host-56df943f7b9f42e6b80e4ec7dbb5191f:1` in the October 30 MCP trace.
This establishes automatic synchronization recovery after a real power cycle;
it does not establish the cause of the earlier UART failure. Successful physical
shot acceptance remains pending.

The final physical framebuffer shows the complete timestamp below the title
and a red pump symbol, with no overlap. Capture:
`/private/tmp/coffee-dimmer-final-header.png`. The browser was also verified
connected with the pump description `Pump disconnected` and the UART error.
The post-calibration physical capture is
`/private/tmp/coffee-dimmer-calibrated-green.png`.

Baseline idle profile: `/private/tmp/coffee-dimmer-startup-before.json`, five
seconds on build `20261030125133`. No device performance improvement is claimed;
the final idle-off sample is `/private/tmp/coffee-dimmer-final-idle-off.json`
(valid 5.402-second native interval, 27 tasks, runtime `0200000000a1-15731`).
The workloads are not established as matched; do not infer an improvement from
these separate samples.

## Last two failed shots

Both recorded Pinoro revision 1 with pump strength 100% and target 40 g/30 s:

| Shot | Berlin start, 2026-10-30 | Duration | Recorded output |
| --- | --- | --- | --- |
| `dd6a6b2a6be1109ece7ca603d5be0327` | 15:04:46 | 35.505 s | Final yield unavailable; latest weight delta −0.50 g |
| `46d19189ac5c5a2090230f8b9481eac1` | 14:45:44 | 71.157 s | 20.00 g |

On runtime `0200000000a1-13477`, the current pump owner reported
`frequency_no_ack`, disconnected UART, invalid frequency/calibration and
uncertain SET acknowledgment. Its old applied value was 55%; that historical
value does not establish current output. Independent idle FREQ and GET queries,
spaced 250 ms, also received no replies. No actuation was performed during this
investigation; pump and valve commands were off.

The stored shot samples contain thermal observations, not UART acknowledgments,
so they cannot establish the exact time or root cause of communication loss.
Back-to-back normal-shot UART commands were a concrete difference from the
successful spaced manual tests. The [vendor issue](https://github.com/robotdyn-dimmer/DimmerLink/issues/3)
reports command-rate lockups; pacing is a plausible repair, not proof of this
device's failure cause. Successful real-shot acceptance is still required.

## Verified manual-setting handoff, 31 October 2026

Commit `4f198f5` fixes the explicit idle setting being replaced by recipe
strength at shot start. Production-linked host witnesses cover carrying the
setting into the first recorded sample, changing it during the shot, returning
to idle 100%, and starting a later shot with the recipe after an end or reset.

Main and recovery build `20261031215826` (source `9cf863c`) were flashed and
verified. On runtime `0200000000a1-30245`, shot
`1d243bcf1acc941bf27bc394fc021117` was stored complete with quality flags zero
and a machine duration of 34.929 seconds. Its first stored sample requested
33%, matching the pre-shot manual setting. The live capture observed requested
and acknowledged targets of 33%, then 36% and 41%, followed by idle 100% after
the stop. Telemetry and shot queues lost no records, and no restart was observed.
The user confirmed immediate shot mode, the setting holding at start, and the
pump running until the stop. This test did not reproduce the earlier pump stop;
its cause remains unproven.

## Flow seed, automatic stop, and graph changes, 1 November 2026

Shot `2aecfe62a2c662f86e711af66d039929` recorded 51 pump requests, all 40%,
over 23.063 seconds. Tracking was enabled before the shot and the slider was
untouched. The first 40% request preceded cup onset; the old idle-manual handoff
had suspended tracking. Commits `d52874c` and `4dbeb68` make a pre-shot manual
value the automatic controller's starting point regardless of when tracking was
enabled. Production-linked witnesses cover both orderings and subsequent flow
feedback changing the requested percentage.

Commit `ba86063` admits automatic output-stop and its pump hold under the native
frame-selection lock. It preserves the requested percentage across logical shot
end until fresh original machine feedback confirms stop in the same run and
lifecycle. The release restores the shot's recipe percentage and preserves any
uncertain SET acknowledgment. Host witnesses cover admission/rejection races,
stale and patched feedback, delayed stop, new-shot fencing, and flow freezing.

Commits `777cd96` and `8292784` add a requested pump-percent trace and controller
storage for the four graph-line choices. Browser checkboxes and CoreS3 use the
same committed mask; zero hides every line. Pump and heat share a fixed 0–100%
axis. Missing old pump samples remain gaps. Tests cover browser requests through
the actual HTTP route, stale snapshots, persistence, and CoreS3 plot geometry.
These changes have host acceptance; firmware build and physical acceptance are
separate checks.

## Continuous flow display and frozen screen diagnosis, 1 November 2026

TaskView flow plots join valid readings through the observed shot interval,
interpolate interior gaps, and hold the nearest reading at each edge. A wholly
absent scale draws no line, and future recipe-time padding stays empty. Valid
flow above 2.5 g/s clips at the plot ceiling. These are display rules; recorded
samples, scale quality and control feedback retain their original values.
Temperature, heater and pump traces keep their existing gap semantics.

On build `20261101015823`, the screen repeatedly stopped publishing with
`DisplayUIError: display composition exceeded its freshness window`. A device
profile measured four composition attempts with a 3.328-second maximum wall
time, exceeding the one-second frame freshness limit. Snapshot copies took at
most 15.3 ms. BLE and UART continued operating; after a user reset, the display
failed again with fresh scale samples and about 20 KB free internal heap. No
allocation failure was captured. Commit `c5ca9d9` moves TaskView chart decoding
and drawing to the existing native display owner. Its sidecars use 1,140 bytes
of PSRAM and four additional pointer declarations. Host checks pass.

Build `20261101083903`, exact source `8d5097df3914782bb60b4170b76d6d8cfc4d1aef`,
was flashed over USB to main and recovery with both write hashes verified.
Release identity is `772c64b61221da083a568dc4d50e18bb2592851beb8050490045ee355620f53c`.
The main image is 9,957,792 bytes, with 69,216 bytes of partition headroom.
Compiled internal BSS increased by eight bytes; the command arrays remain
unchanged and the 1,140-byte sidecar extension uses PSRAM. The compiled telemetry
shot-start peak remains 3,488 bytes against its 3,552-byte frame budget.
The native display owner frame is 1,088 bytes on its existing 4,096-byte stack;
that frame measurement does not bound all descendant library calls.

The first boot installed and hash-verified the embedded application payload.
Runtime `0200000000a1-38776` served the expected release and graph preferences.
BLE connected with fresh samples and the standby screen remained fresh, without
display errors. With the machine on, the browser and physical CoreS3 both showed
a continuous flow trace for a 45-second historical shot, with all four series
enabled. The captured physical frame was 154 ms old. Eighteen frame attempts
had maximum composition time 834.5 ms and whole-frame time 845.2 ms, with no new
stale-frame drops or display errors. The scale was reconnecting during this
sample. This differs from the earlier profile's shot and BLE workload, so it is
not a matched performance comparison.

In a subsequent physical shot on the same runtime, the user confirmed that the
CoreS3 screen stayed responsive and auto-stop worked. Shot
`a9aeca4a72a3bd660fe3f55fca28b94a` has an auto-stop decision at 39.59 g against
the 40 g target (1.72 g/s, 500 ms delay), followed by `observed_stopped` with
the reason "Machine reports the shot has ended." Post-shot display status had
zero native errors, no stale frame, and no worker error. Scale samples remained
fresh and the runtime identity did not change. This is one physical acceptance
shot, not evidence that intermittent freezes are eliminated. The shot-history
query initially remained queued. After a subsequent runtime change, the durable
shot detail and scale-event pages were retrieved: final yield was 41.70 g,
with a stable tail ending 3.086913 seconds after machine end and no machine or
scale quality flags. Pump-request samples remain unverified. Automatic flow
control was off; its physical acceptance remains separate.

Scale samples 6031 through 6050 cover the stop region. Sample 6037 had filtered
weight 38.70 g and flow 1.82 g/s, reconstructing predicted yield 39.86 g with
the captured 500 ms delay and 0.25 g learned correction. Sample 6038 at
`10245444711` us had 38.90 g and 1.83 g/s, reconstructing 40.065 g. The recorded
post-claim decision at `10245928178` us followed that crossing sample by
483.467 ms; machine end followed the decision by 149.706 ms. These samples show
an earlier threshold-crossing input, but there is no per-evaluation or
claim-acquisition timing trace to distinguish delayed input admission, missed
evaluations, or time spent preparing the stop request. Do not attribute the
whole interval to one of those stages without further evidence.

Shot `b30994cdf491563ace7fcd24d574ad91` lasted 53.896 seconds. Auto-stop was
enabled for 40 g but recorded an inhibited result because scale quality changed.
Its scale quality flag was 1024 (weight discontinuity); the initial baseline was
373.4 g. The user confirmed taring after shot start. No stop decision was
recorded. This explains that missed stop independently of the display timeout;
it does not establish a shared memory or scheduling cause.

## Bounded follow-ups

On 1 November, HTTP OTA upload of build `20261101015823` was rejected with 503
before staging any image bytes. The controller still ran release `445ef1c`,
while dual-slot authority was GOOD generation 165, slot 0, release `d143e9b`.
Direct USB flashing had preserved that older authority. Native receive admission
requires the running confirmed release to match the recorded good slot, before
allocating its receive buffer. Existing provisioning accepts only absent
authority or an exact idempotent match; there is no supported adoption operation.
Add an explicit adoption transaction that verifies and copies the current valid
main into the inactive SD slot before atomically updating GOOD authority, or
restore the matching known-good firmware before another OTA attempt. Preserve
the existing good slot throughout reconciliation. The new release's application
cache was separately transferred and hash-verified; activation was not sent.

The cold release-cache installer can exceed the native boot-trial deadline;
integrate verified preinstallation with the existing release uploader rather
than relying on the temporary deployment script. Preserve the good cache and
exact request reconciliation semantics.

Recorded shots lack UART result history. A later scoped change should preserve
the shot's pump admission/result summary through the existing shot recorder,
so a failed shot can be distinguished from a later disconnected idle state.

During the verified shot's inspection, the HTTP shot-list and recording-export
requests returned 504, while native asynchronous detail and sample queries
confirmed the saved recording. Profile the five-second HTTP query budget and
shared storage worker under machine traffic, then fix query responsiveness
without adding work to UART forwarding. A timed-out export is not evidence
that the recording is missing.
