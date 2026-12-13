# Custom brew temperature control

The brew override adds heat during extraction using boiler-temperature
feedback and an estimate of the heat carried away by incoming water. A separate
steam override uses a simple native PID while steam mode is known and fresh.
CoreS3 Settings, browser Settings and workspace configuration share one service.
Each temperature override has its own saved enable preference and PID settings.
The LCC retains warm-up, idle and standby control.

## Settings and interaction

A rightward swipe that starts in the CoreS3 bottom button bar opens Settings.
The first settings page shows Back; later pages show Prev. Back or a leftward
swipe in that bar returns to the monitor. Swipes consume the
gesture and cannot also activate a button. Settings include separate brew and
steam toggles and editable target and PID parameters, using paged fields on the
320 by 240 display. The browser and workspace expose the same saved values,
enable preferences, actual control state, output demand and effective target.
Editing a field must not be overwritten by status polling.

Initial settings were confirmed by the user on 2026-10-18:

| Parameter | Value | Custom-controller meaning |
| --- | ---: | --- |
| Brew target | 94°C | Raw boiler target is brew target plus E |
| Kp | 0.2 | Normalized heater output per °C error |
| Ki | 0.07 | Normalized heater output per °C-second accumulated error |
| Kd | 12 | Normalized heater output per °C/second temperature fall |
| B | 30 | Intervention-band reference in °F difference: 16.67°C |
| E | 10°C | Fixed boiler-to-brew reference offset |
| F01 | 1 | Machine lighting reference; stock behavior retained |
| F02 | 20 seconds | Machine refill reference; stock behavior retained |
| Estimated pump-on flow | 2 ml/s | Provisional boiler-inlet flow during extraction |
| Inlet water | 23°C | Provisional tank-water temperature |
| Heater power | 1200 W | Configurable provisional heater rating |
| Heater efficiency | 0.95 | Provisional fraction of electrical heat reaching water |
| Heat loss | 5 W | Provisional extraction-time heat loss |
| Feedforward scale | 1 | Multiplier on estimated thermal demand |
| Heat schedule | 1 | Enable anticipatory boost and stop-advisory taper |
| Initial boost | 3 s | Best-effort thermal response estimate |
| Boost base | 1.0 duty | Minimum feedforward base during boost |
| Stop taper lead | 3 s | Best-effort lead before the predicted stop threshold |
| PID trim limit | 0.15 duty | Bounds PID correction around feedforward |

The numeric PID settings match the machine's displayed settings. Their output
normalization and discrete equation are explicitly defined here; the
proprietary LCC algorithm and gain scaling have not been established. Numeric
parity does not establish equivalent controller behavior. B's Fahrenheit-band
interpretation is a family reference, not an independently verified Victoria
implementation. F01 and F02 are references and do not change machine settings.
The original boost and taper settings have since been replaced by the
[thermal response model](native-brew-thermal-control.md). The estimated pump-on flow represents boiler inlet flow, not
scale cup output.

Steam override defaults are separately configured project policy and are not
thermally tuned or confirmed on the machine:

| Parameter | Default | Meaning |
| --- | ---: | --- |
| Raw steam target | 140°C | Direct setpoint; no E offset is added |
| Steam Kp | 0.2 | Normalized heater duty per °C error |
| Steam Ki | 0.07 | Normalized heater duty per °C-second accumulated error |
| Steam Kd | 12 | Normalized heater duty per °C/second temperature fall |

## Algorithm and ownership

Python owns saved settings, configuration requests, gesture handling and the
browser interface. The native brew task runs the loaded PID/feedforward
algorithm once for each fresh sensor sample and publishes its normalized duty
with the current one-second window origin. The native control core retains that
handoff and selects the heater bit at each outgoing LCC command candidate from
the candidate start time, so frame execution continues between PID samples.
The existing native transport owns bounded signal claims, candidate snapshots,
checksum repair and lease expiry. Only `heater_request` in forwarded LCC
commands is claimed for temperature control. The steam-water path separately
sets only the pump and brew-path valve bits while held, and suppresses only the
Gicar hot-water button during fresh steam mode. Other command bits and Gicar
temperature replies are preserved.

The feedback controller uses actual elapsed seconds, derivative on measured
boiler temperature with an approximately two-second low-pass filter, a
derivative-free first update, and conditional integral antiwindup against the
proportional-plus-integral and feedforward demand, before derivative action.
The signed integral correction is bounded between −100% and 100% duty, can
compensate an excessive feedforward estimate, and can always unwind toward zero even when
the proportional term saturates the opposite output rail. Derivative action
cannot admit extra stored correction. Every update, including the first,
combines the signed PID and feedforward terms before limiting output to 0–100%.
The native brew task converts each accepted duty to an integer ON duration in
the one-second window and hands it to the native executor. Duty updates keep the
shot's window origin and take effect at the next candidate boundary; 0% stays
off and 100% stays on. Large timing gaps reset the controller instead of
integrating the missing time.

### Native brew calculation

The [brew task](native-brew-algorithms.md) projects boiler temperature over
the heater delay and estimates the energy needed for incoming water. It
passes that temperature and feedforward demand to the linked PID. The model
uses measured history and the admitted recipe to anticipate loading, bloom
and the planned end of the shot. Changes to gains and offsets use the same
saved settings as before. See the [thermal model](native-brew-thermal-control.md)
for the calculation and learning rules.

### Steam control

The steam PID uses the configured raw steam target directly; it does not add
brew E or use extraction feedforward. Its state and integrator reset on steam
entry, disable, mode loss and stale input. It shares the native heater claim
and duty window with brew control, so only one mode can own the heater at once.
The reported effective target is the configured steam target with a 0°C display
offset. The default 140°C is a project setpoint; the stock LCC setpoint has not
been independently extracted.

Steam derivative action is negative on a rising measured temperature, so higher
Kd provides stronger braking on the same temperature trace. Integration uses
the proportional-plus-integral headroom before derivative action, preventing
that braking from admitting extra stored heat. The integral heat contribution
is bounded to 0–100% duty and unwinds above target. This corrects the previous
antiwindup rule, which could accumulate a large positive integral against the
negative derivative and request more heat with a higher Kd as heating slowed.

Steam entry clears the idle pump override and requests 100% DimmerLink drive.
Holding the physical water button in fresh steam mode requests the native LCC
pump bit with the brew-path valve bit clear. The native forwarder consumes the
button, and raw Gicar input remains available to telemetry. Button release
ends the held-water pump request and leaves the drive target at 100%. The steam
detector ignores the held-water pump command as an automatic steam-exit event.
Existing manual owners of the pump or frame signals prevent admission.
While steam is fresh, the native control core reserves the water-button and
pump/valve fields in both directions. Candidate authorization rechecks steam
authority at transmission and preserves independent heater contributions.

## Activation and recovery

Steam enablement is separate from brew enablement. The steam screen shows
`Temp OFF`, `Temp ON <raw target>`, or amber `Temp ON - paused` when the saved
preference is enabled but native steam control is not active. The browser shows
the same distinction. Steam replaces the previous shot's stop status on this
screen.

A revoked native session leaves the saved preference enabled. Reading status
does not restart control. An explicit steam-enable request checks the native
configuration acknowledgement and obtains a new session if control is no longer
armed; it does not rely on the Python facade's cached armed flag. This repairs
explicit re-enablement after revocation without automatically resuming a stopped
controller. A below-target reading alone does not distinguish a stopped
controller from PID tuning or an active steam load; check native activity and
heater demand before changing gains.

An unavailable, malformed or busy status read does not revoke control or replace
its session. The native worker continues its own lease renewal; confirmed expiry
and explicit cancellation still stop control. Native status exposes
`last_revocation` (also included in the temperature service status), with the
reason, source function, session ID, revoked authority epoch, monotonic timestamp
in microseconds and a revocation count. This bounded record survives re-enabling
control until another authority is revoked; it resets on reboot. Follow-up
cleanup of an already revoked authority preserves the original cause. The
runtime's `reason` continues to describe its current state.

Enabling arms custom control for the next freshly observed extraction start.
In known idle, a Brew release within one second admits the shot on the cycle
that observes the release. A fresh Brew level still held at one second opens
the pump and valve at 100% for a flush. Button-up closes the path and restores
the previous pump target. The backflush chord takes precedence when Hot Water
is pressed within one second while Brew remains held, including a same-frame
press. A fresh Brew press during a native shot still stops it.

For ordinary shot control, the controller requires a fresh rising edge after
arming while the native timer is known idle, followed by the native timer's
`shot` state and fresh pump and brew-path outputs. A stop press that changes
the timer to `last-shot` never starts custom control. Enabling during a shot,
or losing the known timer phase, waits for known idle and a later clean start.

Steam/hot-water button events, active or uncertain steam mode, observation
gaps, transport faults and stale Gicar or LCC observations remove brew
eligibility.
After any such event, re-entry requires a new unambiguous extraction start;
custom control cannot resume mid-shot. Event freshness is measured from each
native receive timestamp against the current native `monotonic_us` snapshot;
Python callback scheduling time cannot make queued input appear fresh.

Only a healthy native control cycle may renew the independent heater claim. Its
lease is at most 500 milliseconds, with an update cadence near 100 milliseconds
and input freshness limit at most 500 milliseconds. This bounds the time an
old custom decision survives a native task stall. Explicit disable or mode exit
releases the claim immediately. Native expiry restores the upstream LCC heater
command. An existing manual heater owner blocks custom
admission and remains visible as a conflict; custom control never steals it or
starts automatically when that manual claim later expires within the same shot.

## Configuration durability and interfaces

One Python service validates the complete candidate configuration, serializes
changes against its control steps, persists numeric settings as one versioned
NVS blob, and supplies the HTTP, workspace and device UI adapters. Brew and
steam enable preferences are separate NVS integers, independent of the numeric
settings blob. Version 1 numeric records migrate with the steam defaults. The
previous native target setting is a migration input only when no valid custom
settings record exists. The service's brew and steam targets are mirrored to
native telemetry without a second durable authority. The existing target API
and stored brew-reference range remain
0–150°C. Saving a compatible target above the custom raw-boiler limit remains
allowed, but it immediately disarms custom control and releases any active
heater claim. Custom activation separately requires the configured brew target
plus E to stay at or below 150°C.

The controller's quick off-state step refreshes the raw thermistor value and
its native sample age without processing control events or renewing a claim.
Settings views display that temperature only with the age from the same service
snapshot; a stale or unavailable sample is labelled explicitly.

Updates use runtime identity, expected revision and a request ID. A repeated
request returns its original receipt; a changed payload with the same identity
is rejected. Invalid values or a persistence failure preserve the prior live
configuration. Failed/uncertain persistence inhibits custom activation until
reconciled or reset. Reboot loads a validated complete record and remains off;
an invalid record leaves custom control unavailable or safely disabled with a
visible reason. No file or NVS write occurs in the normal control loop.

## Acceptance scope

One implementation package closes all three interfaces and the shared owner.
Host scenarios must establish:

1. A bottom-bar swipe opens Settings without a tap; edits and toggle changes
   converge through device, browser and workspace APIs, including polling,
   validation, stale revisions, duplicates and persistence/reboot behavior.
2. Fresh brew start produces feedforward before temperature falls; pump pause
   removes feedforward, extraction stop releases control, and only the heater
   bit plus checksum may differ in the forwarded frame.
3. PID timing, derivative initialization/filtering, saturation/antiwindup,
   and configured E/B behavior are deterministic with actual monotonic time.
4. Raw steam target 140°C has no E offset; steam gains and the separate enable
   preference validate, persist, survive reboot and reach the native owner.
   PID timing, derivative initialization, saturation and antiwindup are
   deterministic with actual elapsed seconds and no feedforward.
5. Steam entry requests 100% DimmerLink drive before any water hold. A fresh
   water hold composes pump-on/valve-closed LCC output and remains in steam
   beyond two seconds. Release ends the pump command and leaves drive at 100%.
   Stale input and manual conflicts revoke or prevent held-water forwarding.
6. Stale input, event loss, malformed frames, runtime changes, manual ownership,
   exceptions and a stalled Python policy restore stock heater authority within
   the native lease and prevent brew mid-shot re-entry.
7. Existing direct control, display-source replacement, transport, shot
   recording and release manifests remain valid. The new module is included in
   both the main release payload and recovery-compatible release identity.

Firmware/browser/build changes are committed before a clean, uniquely stamped
build. Deployment keeps the coffee machine off until boot and disabled-state
health checks pass. A framebuffer inspection establishes device rendering;
hardware swipes and an actual controlled extraction remain separate live
acceptance evidence. Thermal improvement is unproven until matched shots are
recorded; replaying old temperature data only proves controller decisions.
