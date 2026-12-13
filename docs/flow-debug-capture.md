# Shot flow controller capture

Flow debug capture is disabled by default and is independent of flow learning.
When enabled, two fixed PSRAM slots hold one active shot and one ended shot
waiting for the storage task. Each slot holds up to 640 control decisions and
640 pump command outcomes, enough for 128 seconds at five records per second of
each kind. The two slots together are statically bounded to 512 KiB. A full
slot drops only debug records; it never spills to storage while a shot is
active.

The storage task writes the slot after the terminal shot record has passed the
existing admission path, and waits if another shot is active. Rows live in schema version 13 table
`shot_flow_debug_events` and follow the shot's normal purge lifecycle. A start
snapshot records the runtime and shot IDs, model/settings/calibration and prior
posterior. An end snapshot records the future model and posterior after the
shot, including any eligible learning promotion or explicit settings edits.

Format version 1 payloads are packed little-endian. Monotonic timestamps ending
in `_us` are microseconds. Pressure is millibars, weight is centigrams, scale
flow is centigrams per second, drive values are percent, and target/predicted
flow values are grams per second. The event envelope contains a per-shot
sequence, monotonic event time, kind, format version and opaque payload bytes.
Decisions append an optional signed 16-bit `flow_error_percent`: +10 means the
shot-local estimator multiplies frozen model flow by 1.10, so inverse control
requests baseline flow equal to target / 1.10. It records the correction applied
to that decision, or zero while ramping or pressure limiting. Older V1 decisions
omit this tail and decode with zero correction.

The native estimator resets each shot. It observes log(actual/model) using the
existing delayed acknowledged-drive/pressure history, sustained-flow eligibility
and OPV exclusions. A scalar Bayesian update combines scale observation noise
with initial coefficient uncertainty plus 0.15 log-space mismatch deviation;
state variance grows by 0.05 squared per second between observations. Evidence
is accepted at most every 500 ms. Model coefficients and delay stay frozen;
post-shot fitting still receives the original, uncorrected observations.

Settings use `GET`/`PUT /v1/flow-debug-capture` with `{ "enabled": boolean }`.
Shot-specific data is available through the dedicated bounded route
`GET /v1/shots/<shot-id>/flow-debug?offset=N&limit=4`; ordinary state and shot
recording responses do not embed debug rows. `python tools/fetch_flow_debug.py
<base-url> <shot-id> <output.jsonl>` pages until EOF and checks shot identity,
row sequence, version and payload encoding before writing records.
The JSONL includes decoded fields in `data`, readable event names and command
elapsed time, while retaining `payload_hex` for exact inspection. Invalid
prediction floats decode to `null`. The decision's learning-context flag is a
context check; the `learner_updated` flag and observation count show an actual
accepted update. Its prediction error compares current readings, rather than
the learner's delay-aligned residual.

The setting is stored as `coffee_flow_dbg/enabled` in NVS. Packed rows use
293 bytes per snapshot, 76 per ordinary decision, 90 per staged decision
and 47 per command. The two fixed PSRAM slots have a combined 512 KiB limit.

## Checking pressure forecasts

With capture enabled, staged shots record one decision per fresh pressure
observation seen by the pump calculation. Flag bit 8 marks the staged V1 tail
(two unsigned bytes for stage index and pump mode, then three floats). Bit 9
marks timed pressure ramps. The tail reports forecast pressure, the recipe
target at the same horizon (both in bar), and the hypothetical drive percentage
from directly inverting the model. Missing values decode to null. Timed ramps
use a [bounded forecast correction](pump-flow-control.md#staged-pressure-control)
even with capture disabled. The inverse estimate in `shadow_drive_percent`
remains diagnostic. Compare `target_drive_percent` before the guard with
`desired_percent` after the guard and `acknowledged_percent` at observation time.

Fetch one JSONL per shot as above. Score the recorded forecast with

```sh
python3 -m tools.fit_pressure_response shot.jsonl
```

For a new offline fit, supply several files with the test shot last. Fitting
requires NumPy. The tool estimates the change in pressure 500 ms after the
sensor timestamp from a constant, pressure in bar, slope in bar/s and estimated
inlet flow in g/s at acknowledged drive. It interpolates the outcome within
a single ramp and skips gaps over 300 ms. Compare with holding pressure
constant on the same windows. Scores reflect the commands actually issued.
They cannot predict the outcome of applying the proposed commands.

The initial shadow coefficients came from three Dec 12 Cremina ramps
(08:29, 08:32 and 08:35 Berlin time). For older columns-v1 recordings, supply
the recorded settings and the zero-based pressure stage explicitly, e.g.

```sh
python3 -m tools.fit_pressure_response --calibration calibration.json --stage 2 \
    082926.json 083234.json 083529.json 112258.json
```

This approximate mode uses sampled requests as proxies for acknowledgments
and tolerates a 650 ms gap for the slower recording cadence. Keep its scores
separate from native capture results. Check rising and declining ramps
separately. A low prediction error alone cannot establish tracking accuracy.
