# Calibrated pump flow control

The controller chooses pump drive from a learned response model and the latest
pressure reading. Calibration supplies the drive dead zone, unrestricted capacity
and measured pressure ceiling. Scale observations adapt the remaining drive and
pressure response and the scale delay. A shortfall earlier in the shot does not
become extra requested delivery later.

## Calibration and prediction

Settings → Automatic target flow contains the measured table, calibration
buttons, learned parameters and learning settings. Each calibration sweeps pump
drive from 10% through 100% in ten steps:

- **Calibrate unobstructed flow:** collect unrestricted water in a cup on the
  connected scale. The completed run replaces the flow column.
- **Calibrate blind pressure:** use a blind portafilter. The completed run
  replaces the highest measured pressure column.

These are explicit actuator operations. A failed run retains the previous column.
The table retains measured values; prediction uses monotone envelopes and linear
interpolation between rows, with an implicit zero-drive row.

For drive `u` and measured pressure `p`, define:

```
F(u) = monotone reference curve from unobstructed calibration
Qmax = highest measured unobstructed flow
a = learned drive response exponent
k = learned pressure coefficient per bar
predicted_flow(u, p) = Qmax * (F(u)/Qmax)^a * exp(-k * p_bar)
```

Zero calibrated capacity produces zero predicted flow. Positive `a` and
nonnegative `k` preserve increasing flow with drive and decreasing flow with
pressure. The learned exponent adjusts the intermediate drive response while
preserving the dead zone and `Q(100%, 0) = Qmax`. The target calculation inverts
this equation and then `F`, with the existing actuator handoff.

The blind-pressure table supplies the empirical ceiling and pressure guard.
Its intermediate points are not inverted for flow prediction. The measured OPV
ceiling does not imply zero pump flow. Each flow adjustment uses the latest
measured pressure. Timed pressure ramps also use a short forecast described below.

Both measured columns are needed for model control. There is no alternate flow
controller when a column is missing. Pump drive percentages are dimmer commands,
not measurements of electrical power.

## Staged pressure control

The [pressure tracker](../firmware/native_transport/brew_pressure_tracker.hpp)
starts a low-pressure fill at the first calibration point with measurable flow.
It holds that request until pressure reaches a quarter of the target or 0.5 bar,
whichever comes first. The recipe's exits remain active throughout filling.
Consecutive pressure stages carry the current drive across the transition.
The first positive correction skips the calibrated zero-flow range. An explicit
pump-off stage still requests zero.

On each new reading, the tracker projects the measured slope forward 500 ms.
On timed ramps it also evaluates the recipe curve at that horizon and blends
the trend with the pressure forecast from acknowledged inlet flow. The forecast
can shift the projected pressure by at most 0.5 bar. Without a fresh pair of
readings within 300 ms, the controller falls back to measured pressure and
the current target. Corrections can add 12 or subtract 20 drive percentage
points per second, with at most 300 ms of accumulated error per observation.
Stage flow limits and the independent pressure guard can reduce drive further.
The tracker retains the reduced request so it cannot wind up behind the guard.

The [capture guide](flow-debug-capture.md#checking-pressure-forecasts) explains
how to check forecast errors and distinguish the hypothetical inverse-model
drive from the request sent to the pump.

## Timing, ramp recognition and pressure limiting

Pressure acquisition runs approximately every 67 ms. Model adjustments use a
200 ms minimum interval and the latest fresh pressure reading. Drive changes
use the acknowledged DimmerLink transport without an additional slew limit.
The transport's 100 ms command gap does not increase the
chosen adjustment rate. These are configured periods; device scheduling can
delay observations and commands.

The [handoff detector](../firmware/native_transport/pump_flow_controller.hpp)
latches when fresh pressure reaches the configured threshold or fresh cup flow
reaches a positive cup target. The regular automatic controller uses this to
begin adjusting drive. A staged recipe continues to command its own drive.

Until handoff, the regular automatic controller holds its starting drive.
Pressure near the effective maximum
takes priority throughout the shot, including preinfusion and before cup onset,
and reduces drive. Bloom remains off. Two or more consecutive top calibration points within
100 mbar of the highest pressure identify a plateau. The effective maximum is the
lower of the configured maximum and that plateau ceiling minus 500 mbar. Without
a clear plateau, the highest measured calibration pressure supplies the empirical
ceiling. Backoff starts 200 mbar below the effective maximum and releases 400 mbar
below it. A higher pending drive is capped to the last acknowledged drive and
reduced without a slew limit. The first crossing with an acknowledged drive sets
the drive ceiling for the shot. Once pressure falls below the release threshold,
flow control can raise drive back up to that ceiling. Without calibration, the
configured maximum still limits pressure.

## Learning and persistence

Staged and regular shots share the same learning lifecycle. The
[observer](../firmware/native_transport/brew_flow_observer.hpp) receives
acknowledged drive, pressure and scale samples independently of which policy
controls the pump. A moving stage curve or a pump rest resets qualification.
After reaching a hold or Time priority, a staged shot needs a fresh handoff
and more than 0.2 g/s of cup flow for one second. Time priority can use its cup
target for handoff. Other stages use the pressure threshold. Stage names and
positions have no meaning here. A scale discontinuity breaks the observation
window. A manual override disqualifies the shot.

Staged backoff starts from the active request and respects the acknowledged
drive and existing ceiling. Limited samples block delayed staged observations.
The ordinary controller retains its existing correction and sub-OPV learning
policy. Both paths accumulate at most one fit per shot, independent of debug
capture.

Native history retains acknowledged drive capacity, measured pressure, timestamps
and interval eligibility independently of scale observations. The model uses a
Gaussian posterior over the drive exponent and pressure coefficient:

```
log(Q/Qmax) = a * log(F(u)/Qmax) - k * p_bar
```

The symmetric 2×2 covariance tracks uncertainty and parameter correlation.
Active drive parameters and delay stay fixed throughout the shot. Native code
collects six entries of a triangular QR factor for each of 21 delay candidates,
using one common set of eligible observations. One scale observation is admitted per
500 ms, matching the scale averaging interval; overlapping 10 Hz samples do not
count as independent evidence. The square-root representation preserves weak
parameter directions with the firmware's single-precision arithmetic.
This costs 508 bytes per contributing shot and
does not depend on debug capture.

After the shot ends, the control owner jointly fits coefficients and delay over
the configured rolling window (default 10, range 1–10 contributing shots). Each
fit starts from one fixed weak Gaussian prior with covariance diag(4, 0.25),
never from the previous window's posterior. Each delay candidate has its own
conditional coefficient posterior and comparable Gaussian marginal evidence.
The highest-evidence delay and its matching coefficients are selected together;
a tie retains the closest candidate to the seed delay. Observation noise controls
measurement weight. There is no per-shot covariance inflation or delay-rate
blending. Uncertainty follows the information retained in the window.

The archive retains ten summaries even when fitting a shorter window, so a window
edit can reuse that history without counting it twice. Its versioned binary form
is at most 5790 bytes, bounded for replacement headroom in the 24 KiB NVS
partition. Fitting and persistence run outside native control and UART forwarding.
The native commit fence requires an idle machine, the completed shot identity
and the unchanged settings revision; a newly started shot wins that fence.

OPV exclusion is independent of the configured maximum-pressure guard. Its
threshold is the highest measured calibration pressure minus 500 mbar. A candidate
observation window starts 500 ms before its delayed causal input and ends at the
scale observation. Any OPV interval, staged backoff, invalid data
or missing pressure history excludes that observation for every delay candidate.
Every pressure observation records eligibility, including short OPV pulses
between retained feature samples. Endpoint brackets must also be eligible, so
interpolation cannot bridge an excluded interval. Delayed scale readings remain
excluded after pressure falls when their windows still cross that interval.

The causal input must be at least 5 s after cup onset, with the separate ramp
detector complete. The common candidate set therefore starts no earlier than
10 s after onset. This is learning admission only. Bloom, epoch, freshness and
ownership boundaries retain their existing checks. Learning history stays in
native state, outside the stack-copied pump status.

| Setting | Default |
| --- | --- |
| Track recipe flow | Enabled |
| Scale response delay | 2750 ms |
| Drive response exponent | 1.7822627 |
| Pressure coefficient | 0.1591696/bar |
| Log-flow observation noise SD | 0.08 |
| Learning window | 10 contributing shots |
| Maximum pressure | 9 bar |

The learned seed comes from eight existing complete shots and 260 common
eligible observations. With measured maximum pressure 11193 mbar, fitting excludes
windows reaching 10693 mbar, along with recorded pressure losses and gaps. The
in-sample flow RMSE is about 0.171 g/s. This describes the seed fit rather than
accuracy on a future shot. The neighboring 2500 and 2750 ms delay candidates have
similar scores, so the initial delay is approximately 2.5–2.75 s. See the
[seed report](pump-flow-seed-20261109.json) for input hashes, shot identities,
candidate scores and residuals.

Reproduce the fit from a saved full `/v1/auto-flow` snapshot and complete
columns-format recordings:

```sh
python3 tools/seed_pump_flow_model.py --calibration calibration.json \
  --recordings recordings --output seed-report.json
```

The tool reads local inputs and performs no live writes. Version 6 migration
preserves existing learned means, delay, calibration and the version 5 posterior.
The current means seed the fixed weak prior. Legacy versions have no per-shot
summaries, so their new rolling archive starts empty; historical evidence is not
fabricated. Settings, posterior and archive use the same post-shot NVS owner and
readback reconciliation. Native single-precision roundoff is tolerated while
real mismatches still fail. The archive is fetched only for restore/persistence;
it is excluded from routine state responses. Explicit coefficient, delay or
calibration edits reset the archive and seed prior. Window/noise edits refit
retained summaries from the same prior. Learned values remain editable.

Settings and calibration results use the existing asynchronous storage worker.
Learned parameters are saved at most once after the matching shot ends, with a
revision fence against overwriting newer explicit settings. Ordinary settings
changes apply to the next shot; disabling tracking takes effect immediately.

The control owner in [coffee_control.py](../firmware/coffee_control.py) runs the
explicit calibration sweeps and queues persistence. Native telemetry in
[data_plane.cpp](../firmware/native_transport/data_plane.cpp) records predictions,
collects eligible scale/pressure statistics and updates the bounded drive handoff.
The post-shot joint fit lives in [flow_learning.py](../firmware/flow_learning.py).
Debug decisions latch accepted observations since the preceding stored record;
the terminal snapshot retains the final accepted count. The existing
DimmerLink worker remains the hardware owner.

Host tests establish the model calculations, timing gates, settings and
calibration state transitions. Physical calibration accuracy and shot stability
require running the resulting firmware on the machine.
