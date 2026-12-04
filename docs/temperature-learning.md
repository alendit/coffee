# Shot-to-shot temperature learning

The native brew runtime observes the raw boiler sensor during the same 100 ms
control cycle that runs the native temperature plugin. It accepts each fresh
sensor timestamp once, computes a time-weighted `target - measured` error, and
tracks the heater saturation fraction. The target is the native configured
target plus `e_c`; the saved target and display target are unchanged.

The observer continues after the clean extraction completion for 30 seconds to
record the post-stop peak. It does not claim or extend heater ownership during
that window. A result must be at least 10 seconds long, have at least 10
in-shot samples with at least 80% fresh time coverage, and match the same
runtime, shot, configuration/reset epochs, and an observed auto-stop marker
from the stop-by-weight owner. Gaps over 500 ms, stale samples, steam or
hot-water activity, control loss, reset/reconfiguration, a new shot before the
peak window completes, or missing/mismatched auto-stop provenance reject that
outcome. Pending outcomes are in RAM only and are discarded on restart.

Learning changes only the native feedforward scale. The user setting remains
the baseline. A candidate multiplier is frozen when each shot starts and is
used only by the native plugin step path. The persisted multiplier is bounded
to 0.50–1.25 and can move by at most 0.03 per valid shot. Peak overshoot above
target by 0.5 C reduces the multiplier by up to 0.03, with that condition taking
priority over mean error. Otherwise, a mean error outside ±0.3 C can change the
multiplier when the shot began within 0.5 C of target and heater saturation was
below 80%. These are conservative engineering guardrails, not fitted machine
parameters.

One versioned profile is stored in the existing native SQLite shot-storage
worker. The profile includes the native algorithm identity, native ABI
configuration (including target, PID terms, `e_c`, flow and feedforward scale),
the native heat-schedule enable/boost/taper/trim settings, plus recipe
identity/revision. The heat schedule settings participate in identity even
though ABI v1 bytes stay unchanged. Python-only `b_f`, `f01`, and `f02_s`
settings are not part of the current native algorithm ABI and are not hashed. A profile
mismatch starts at multiplier 1.0; the next valid update replaces the single
stored profile. Status distinguishes the multiplier applied to the current or
next shot from `stored_multiplier_ppm`, the last committed database value, so a
write that completes mid-shot cannot appear to have changed current actuation.
Writes, resets, errors, and pending state are exposed with the brew temperature
status returned by `GET /v1/config`. An explicit reset can be queued with
`POST /v1/config/temperature-learning/reset` and body `{"runtime_id":"…"}`.
The response is asynchronous; status reports when the reset is pending, failed,
or committed. A committed reset invalidates any in-flight observation without
changing that shot's frozen multiplier.

Host witnesses run with `python3 -m tools.test_temperature_learning`,
`python3 -m tools.test_brew_native`, `python3 -m tools.test_shot_store`,
`python3 -m tools.test_shot_storage_pipeline`,
`python3 -m tools.test_brew_temperature_native`, and
`python3 -m tools.test_typed_controller`. They do not establish device timing or
physical temperature response. Main and recovery firmware build acceptance is
recorded in the acceptance evidence.
The controller was unreachable during this package; deployment and physical
temperature/performance verification remain pending. No machine outputs were
operated.
