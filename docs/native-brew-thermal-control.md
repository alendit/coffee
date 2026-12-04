# Native brew ownership and thermal loading

## Outcome and scope

The controller owns ordinary brew outputs for the admitted request, including
loading, pump operation and weight stop. Heating starts before the
pump when the thermal estimate calls for it. One loading phase belongs to the
brew request; preinfusion, bloom and pump changes never restart it.

Use the existing native command executor, recipe/preinfusion/flow owners,
temperature plugin and shot recorder/SQLite storage worker. Do not add a
workspace area, database, worker task, generic scheduler or diagnostic service.
Do not change recipes' output targets, normal-brew timing meaning, flow control,
steam behavior, cleaning behavior or recipe-edit availability beyond integration
needed for native brew ownership. Firmware activation and physical thermal
acceptance are separate from source/host-test completion.

## Brew ownership and sequence

The telemetry owner resolves the gesture from the original physical button
frames and publishes the result in the native input snapshot. A Brew release
within one second selects a shot. The control task creates and admits the
request when it consumes that tap, retaining the original button-down
timestamp. Admission begins shot preheat and the recipe's temperature
readiness gate determines when to open the path.

A fresh Brew sample held for at least one second selects a flush in ready mode.
The control task opens the pump and valve at 100% and publishes the Flushing
phase. Release closes the path and restores the previous pump target.

Hot Water pressed while Brew remains held, within one second or on the same
frame, gives the backflush cleaning chord precedence. The LCC controls that
cycle. When native Brew interception is active, the handoff forwards Brew down
first and adds Hot Water on the next validated frame while Brew stays down.
The LCC then receives physical button levels, including release. A fresh Brew
press during a running shot remains its manual stop.

Arming interception claims only the brew-button field in the existing forwarding
path. It claims no idle pump, valve or heater output. Admission acquires the
request's output authority before loading; manual stop, automatic stop,
cancellation and revocation release it. Startup and idle calibration retain
their existing owner and behavior. Do not identify a native owner by its output
mask or add exceptions allowing competing owners to coexist. Preinfusion uses
the explicit request owner identity when excluding its own command from
foreign-owner conflicts.

The native sequence is request, loading, recipe preinfusion/bloom when enabled,
normal brewing, and recovery. Admission snapshots the active recipe, creates
one logical request identity and authorizes the existing output fields. A second
physical brew press cancels loading or stops brewing. Steam/water selection
ends ordinary brewing and changes mode. Power loss, stale machine inputs or
lost output authority revoke the active request. No cancelled request can start
the pump later. The native telemetry owner qualifies the backflush chord from
original button frames.

Record user-request time, actual pump/brew start, normal-brew start and stop as
separate events. Recipe target_time_s continues to measure normal brewing;
loading is not added to it. Establish scale baseline relative to actual brew
start. Existing shot storage and UI consumers obtain lifecycle from the native
brew owner instead of inferring it from LCC-directed toggle edges.
The shot screen opens at the request, including loading. Live and browser stored
graphs use request time as zero and mark actual pump start separately. Extraction
durations and scale baselines continue to use actual pump start.
The original LCC pump/valve can remain off throughout a native brew. Its idle
state must not stop the native timer or inhibit preinfusion. For that shot the
native request lifecycle supplies the stop observation.

The existing stop-by-weight policy retains its output prediction and target
behavior. Its accepted stop ends the native brew request directly. This change
must not send a toggle that could start the stock controller. Manual stop and
cleaning retain precedence over a pending automatic stop.

## Thermal control and initialization

Use the recorded boiler sensor, with raw/display offset provenance unchanged.
Maintain the thermal state across loading, extraction and between-shot
observations: pump stop does not erase heat already in flight. Feedback plus
the predicted thermal disturbance determines heater demand. Remove the
independent +/-0.15 PID trim clamp. Limit actual duty to physical 0..1 and apply
antiwindup using actual output saturation. Retain valid-temperature, operating
mode and output-ownership checks.

The seed comes from the existing three-shot constrained model in
evidence/PID/20261028-flow-tuning/thermal-calibration.json, fixed initial inflow
1.3 g/s. Its heater response is a delay followed by a first-order lag:

- Heater delay: 17.4706 s; response time constant: 18.4408 s.
- Effective full-duty heating gain: 0.8474 degrees C/s.
- Effective capacity: 998.2186 J/K; effective heater input: 845.9018 W.
- Water response delay: 7.3440 s; response time constant: 19.6286 s.
- Heater lead relative to the water response: 10.1266 s.

These are model-conditional initialization values, not independently measured
physical efficiency or capacity. The model constrained electrical heater power
to the independently observed 1130 W; 0.7486 efficiency is an effective fitted
coefficient. Use one coherent seed rather than independently selecting favorable
parameters from different fits. The complete seed/equations and resulting
units must be recorded alongside implementation. A response delay is not an
instruction to hold 100 percent heat for that duration. Loading demand and pump
release must account for current temperature, heat already pending and expected
water load. Hot starts may require no extra loading.

`e_c` is the existing display-to-raw boiler offset: raw target is brew reference
plus `e_c`. It is not a control deadband. For elapsed seconds `dt`, normalized
heater duty `u`, water inlet load `q` in g/s, heater lag `h`, and water lag `w`,
the model advances as follows:

```text
a_h = exp(-dt / tau_h)                 h_next = a_h h + (1-a_h) u(t-delay_h)
a_w = exp(-dt / tau_w)                 w_next = a_w w + (1-a_w) q(t-delay_w)
a_c = exp(-4.18 w_next dt / C)         T_next = 22 + (T - 22) a_c
T_next = T_next + g (h_next - u_idle) dt
```

Here `tau_h=18.4408 s`, `delay_h=17.4706 s`, `tau_w=19.6286 s`,
`delay_w=7.3440 s`, `C=998.2186 J/K`, `g=0.8474 °C/s`, `u_idle=44/1130`,
and inlet temperature is `22 °C`. Each new fresh boiler sensor sample anchors
`T`; the model does not free-integrate temperature between sensor updates.
Actual inlet load is zero with the pump or valve off, uses the existing 1.3 g/s
pre-cup estimate, then fresh reported output flow, with the pump-flow model as
fallback. Configured output target flow remains separate: it sets the loading
plan and future end horizon.

The fixed history is sampled every 100 ms and holds 320 points (32 s). Projection
uses the active request's frozen gain and delay and is cached for 100 ms. It
predicts at the current heater delay without assuming speculative heater input.
Loading expects the configured flow plan, and the known bloom interval pauses
planned pump load. Feedforward shifts that plan by `delay_h-delay_w` and converts
expected water heat demand to duty with `4.18 (T_target-T_in) q / (C g)`, plus
idle duty. Feedback and physical 0..1 saturation remain active throughout; the
seed gain and delay are not permanent control constants.

## Planned end and learning

Remove the Python-to-native continuously published stop forecast, including
settings/status/UI dependencies that exist solely for that handoff. Actual
stop-by-weight prediction remains intact.

Before ramp-up completes, recipe time supplies the initial thermal horizon.
On the existing flow controller's first ramp-complete transition, calculate
once:

planned_end = ramp_complete_time + max(target_output - output_so_far, 0)
                                  / configured_target_flow

Use the active recipe's immutable target and configured target flow, not the
instantaneous scale flow. Latch the timestamp for that shot; later scale samples
or feedback changes do not move it. The horizon schedules heating; it does not
force a time stop. Feedback and pending thermal state still accommodate earlier
or later actual stops. Disabled flow control must not leave heating without the
recipe-time horizon.

Learn effective heater gain and response delay from temperature, admitted heater
requests and water-load estimates, rather than independently tuning boost
duration, taper lead and feedforward scale. Initially retain the seeded response
time constants and water response; do not attempt to independently identify
physical efficiency and capacity from the same traces. A bounded delay search
and gain fit over the existing recorder's retained thermal samples is sufficient;
do not introduce a general optimizer. The search support follows the observed
history and timestamp resolution. An uninformative fit retains the previous
estimate and reports why. No arbitrary per-shot parameter step cap is required.

Fit starts on the existing thermal-close event after recovery or a mode/shot
boundary, not at the main-shot terminal. The worker verifies the main shot is
complete and fits only PRE_CONTEXT, LOADING, EXTRACTION and RECOVERY samples
before that close. It searches delay candidates from 0 through 30 s at 1 s
steps and estimates positive finite gain while accounting for the nuisance
initial heater state. A tied delay may update supported gain while retaining the
prior delay. Interrupted main shots do not train; future steam/water samples
after close are excluded.

Retain learned parameters, fit provenance and training identity through the
existing temperature-learning SQLite worker. Keep learned parameters fixed
during each shot; promote an eligible update between shots. The old
feedforward-multiplier learning rule is replaced, rather than applied on top of
the new response model. A mode change closes the clean brew/recovery outcome and
preserves the observation with the transition reason; it does not silently
relabel steam heat as brew overshoot. Fit quality and parameter identifiability
must be distinguished from physical acceptance. Dynamic heat state is RAM-only;
after restart initialize from fresh temperature and observed idle heater demand
without claiming knowledge of the pre-restart heat history.

## Recording and resources

Extend the existing shot recorder, spool and SQLite event path with the thermal
trace and lifecycle/owner fields needed by learning and analysis. Retain about
30 s of pre-shot thermal context and at least 90 s after stop when uninterrupted.
Freeze request context at the original native request, stream loading under that
identity, and reuse the identity at actual pump start. A cancelled pre-pump
request is discarded without an empty user-visible shot. Persist request and
actual-pump timestamps separately.
Finish the ordinary machine/scale shot promptly. Append thermal recovery in
short storage-worker batches; do not hold a SQL transaction or the main shot
open for the recovery window. Use the existing bounded paging/recording API for
readback rather than adding a facility.

A new shot, steam or water command immediately closes the preceding recovery
segment with its reason, then proceeds. Do not block commands on recording or
mark the completed main shot incomplete because optional thermal recovery was
truncated. Link retained pre-shot context to the correct shot without duplicating
unbounded traces.

Allocate fixed buffers outside control/forwarding paths. Do not introduce
per-cycle allocation, file/network I/O, formatting or large stack-local arrays.
Reuse existing workers and short detached snapshot/queue handoffs. Queue-full
behavior explicitly reports missing optional thermal evidence while preserving
control and the existing main shot's quality semantics.

## Acceptance

Exercise the complete production chain with original LCC pump and valve idle:
physical request, loading, pressure-triggered preinfusion completion, bloom,
normal brewing, selected-scale ingestion and automatic baseline, flow ramp and
tracking, then the Python weight-stop policy's accepted native stop. Do not
construct scale eligibility or lifecycle summaries directly in place of those
owners. Check request outputs released after the accepted stop.

Also exercise idle interception without idle output ownership; unchanged startup
calibration; early heat with pump off; exactly one loading phase through bloom;
hot-start state; manual stop; cleaning handoff; mode change and cancellation
before pump release; no deferred start after revocation;
one-time horizon after ramp; unrestricted feedback braking; thermal state across
shots; main-shot finalization followed by recovery append; recovery preemption;
bounded readback and queue pressure; persistence/restart behavior.

Keep unrelated checkout changes intact and commit verified packages. Use the
repository's firmware stamp/build rules for any firmware build. No deployment
is implied. Compare runtime/resource profiles under matched workloads before
claiming no regression: internal heap, largest free block, task stack margins,
queue pressure, control-cycle execution and scheduling, and UART forwarding
latency. Host compilation/size checks do not establish device timing or physical
temperature response.

## Integration boundary

The native brew runtime owns the sequence, loading state and active thermal
parameters. The control core executes heater/pump/valve demand and button
interception. The data plane owns the published machine timer, original physical
edges, existing cleaning classification, detached recipe/flow snapshots and
recorder lifecycle observations. Output Stop keeps its weight decision and
routes an accepted stop to that owner. The existing storage worker owns
persistence, recovery append and the bounded response fit. Status distinguishes
the frozen active model from the stored fit promoted for a later request.

Relevant baseline owners are brew_runtime.c, control_core.c, coffee_uart.c,
data_plane.cpp, shot_output.py, shot_recorder.cpp, shot_store.cpp and the shared
native snapshot/event headers. Existing browser settings and recording consumers
must reflect the final model and lifecycle without adding a new user flow.
The brew-temperature enable preference still controls custom heater/loading;
ordinary native pump/valve ownership and stop remain available when it is off.
Do not leave obsolete boost/taper/forecast controls that no longer affect output.

Source acceptance requires production-linked host witnesses and inspection of
the forwarding, ownership, lifecycle and scale/stop boundaries. A clean stamped
target build and its compiled stack gates establish build acceptance. Device
resource measurements and a physical shot establish separate acceptance
boundaries; host witnesses do not establish extraction or thermal performance.
