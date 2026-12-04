# Shot-control baseline before ownership migration

Status: host and compiled-source baseline only. No production behavior changed.
The source base is `d618297bdb1b670429811f4166e0022f0e95a0aa`; its firmware and
tools are unchanged from the compiled source revision `5ea237bb913eaa252bfc0bb42095d40e10c225e7`.

## Current owners and inputs

The existing native brew task owns shot lifecycle and thermal decisions. Its
`cycle()` reads a reusable `coffee_brew_runtime_snapshot_t`, performs loading,
checks the logical shot and machine events, and sets heater output. It runs at
`BREW_TASK_PERIOD_MS = 100` ms. Its thermal and lifecycle state is in
`brew_runtime.c` static storage. The snapshot includes the brew input, live shot,
native request, and temperature-learning state.

The telemetry task currently owns pump phases and flow decisions. Its
`TelemetryState` is allocated in PSRAM (the source describes it as 17 KiB) and
contains the recorder, flow candidate, filtered-pressure candidate, flow model,
learner, and handoff detector. `publish_shot_live_status()` reads the recorder's
live summary and selected scale sample, copies global pump and pressure state
under `s_lock`, then advances preinfusion, ramp handoff, pump flow, pressure
backoff, scale correction, and learning eligibility. It commits controller
state back under the lock and publishes the stop-input snapshot. Scale and
pressure measurements reach this owner as timestamped events through the
bounded telemetry queue; recorder tail handling and observations are also
telemetry-owned.

The live output-stop policy remains Python-owned. `ControlService._step_direct()`
calls `OutputStopPolicy.step()`. The policy checks the coherent stop snapshot,
scale provenance, physical button state, and shot identity before requesting a
single native weight stop. `brew_runtime` remains the final owner of pump and
valve release. The current schedules are split: brew `cycle()` runs every
100 ms; telemetry publishes after queue wakes or a wait of up to 100 ms; a
normal flow update requires a new pressure sample and 200 ms since its prior
control update (ramp handoff can bypass that gate); and the Python output-stop
policy checks at most every 100 ms. These are pre-migration scheduling facts,
not a shared control period. These owners and handoffs are visible in
[`brew_runtime.c`](../firmware/native_transport/brew_runtime.c#L1475),
[`data_plane.cpp`](../firmware/native_transport/data_plane.cpp#L5797),
[`data_plane.h`](../firmware/native_transport/data_plane.h#L371),
[`shot_output.py`](../firmware/shot_output.py#L111), and
[`coffee_control.py`](../firmware/coffee_control.py#L3323).

## Existing behavioral witnesses

| Scenario | Production-linked witness and expected result |
| --- | --- |
| Temperature loading and bloom output | `test_brew_runtime_cycle.c::test_cold_native_request_loads_before_pump_start` drives the compiled `brew_runtime.c` cycle from a cold 80 °C input. Admission leaves pump and valve off until thermal readiness; after start, the recorded bloom interval disables the path pump and feedforward, then the bloom-end/main interval restores both. |
| Pump phase, bloom, and main-flow handoff | `test_shot_storage_pipeline.py::test_shot_queue_keeps_boundaries_and_history_after_reading_loss` extracts and compiles the production `publish_shot_live_status()` path with `CoffeeShotRecorder`. `native_preinfusion_flow_case()` uses a request at 0.8 s, admission at 0.9 s, start at 1.0 s, pressure progression through 2/4/6/7 bar, and scale samples across bloom. It asserts bloom start at 1.5 s, normal brew start at 7.5 s, then preinfusion `BREWING`, ramp complete, and flow `TRACKING`. |
| Pressure override and release | `test_pump_strength.cpp::test_native_flow_controller` observes 8.9 bar, continued backoff at 8.7 bar, and release at 8.5 bar. It asserts the limited demand falls below the prior drive, release clears `pressure_limited` while retaining the reduced guard, and stale pressure is rejected. |
| Temporary scale correction | The same controller witness supplies log-ratio corrections of `log(1.2)` and `log(0.8)`. It asserts `flow_error_percent` of +20 and −20, adjusted demand, and unchanged permanent settings. Scale generation and epoch changes are separately asserted to invalidate a sample without changing the requested drive. |
| Weight, manual, and unknown stop outcomes | `test_shot_output.py::ShotPredictionTests.test_captured_first_crossing_uses_same_sample_and_stops_before_40g` asserts a captured threshold crossing requests one native stop. `NativeOutputCompositionTests.test_pinoro_stops_once_after_startup_tare_and_rejected_history` composes the recorder and scale parser with the brew owner. It arms before startup tare, stays below cutoff at 39.99 g, requests one stop at 40.00 g despite rejected history samples, and gives a physical brew-button press priority. `ShotPredictionTests.test_run_change_preserves_unknown_native_stop_and_blocks_same_shot` keeps an unknown native result blocked for that shot. `test_brew_runtime_cycle.c::test_weight_stop_routes_directly_to_native_owner` verifies the accepted request releases pump and valve without another pump program; `test_native_manual_stop_ends_owned_path` verifies manual release and a complete terminal result. |

The production owners are covered separately; there is not yet one host replay
that joins cold thermal loading in `cycle()` to the telemetry publisher's pump
phase and flow decisions. The current witnesses still reproduce each owner's
behavior before the move. The owner transition in plan step 2 should add or
extend a shared deterministic input timeline that checks main-phase entry with
a connected scale, then exercise the moved brew-to-flow path.

Focused checks run against this base:

```text
python3 -m unittest tools.test_brew_native.NativeBrewTests.test_production_runtime_cycles_with_fake_platform tools.test_native_brew_data_plane tools.test_pump_strength tools.test_shot_output tools.test_flow_learning tools.test_firmware_stacks tools.test_telemetry_stack
Ran 54 tests; 4 skipped; exit 0.

python3 -m unittest tools.test_shot_storage_pipeline
Ran 7 tests; exit 0.
```

## Compiled stack baseline

The existing release artifact at
`.local/deployments/20261112-105345-808922/artifact` has firmware version
`20261112105348`, source revision
`5ea237bb913eaa252bfc0bb42095d40e10c225e7`, and main image SHA-256
`9860ce7f8027e5aacd920d51c2d50a08b38fde9f7c2d58ebdf4093af8db1de39`. Its
stack receipt identifies the analyzed ELF by SHA-256
`615c54fdf4f642015f5a17ade4040279c3920fb12290c9466951259fbae71f00`. The
receipt and logs are under
`.local/deployments/20261112-105345-808922/artifact/stack-checks/`.

The brew task stack is 4096 B. The compiled `cycle()` frame is 288 B and passes
the existing 1024 B frame check. That check does not bound the whole brew call
chain or the loaded plugin. The telemetry task also has a 4096 B stack; its
gate reserves 336 B for the port and 208 B for IRQ admission, leaving a 3552 B
frame budget. On this artifact the connected-scale shot-start path is 2976 B;
the `live_flow` frame is 1520 B; nested pressure inversion is 2352 B, pressure
prediction and learning log are 2336 B, learning QR is 2320 B, phase handoff
is 2464 B, and handoff queue is 2432 B. The existing telemetry gate passes
these paths. They describe the current telemetry owner and do not establish
that the moved call chain fits on the brew stack.

Before accepting the move, extend the existing release stack gate to the
compiled brew-to-flow path with its existing 4096 B task stack and the
plan-required context and interrupt reserves. The current brew check does not
compute those reserves along a nested brew path.
Keep acquisition and recorder storage out of that path; move only the required
mutable decision state once, and pass bounded timestamped scale/pressure and
actuator-acknowledgement inputs with their sample identities and run/shot
fences. Do not pass `TelemetryState`, the recorder, or a learning archive by
value. The current `coffee_brew_runtime_snapshot_t` is the lifecycle/thermal
boundary; the next package can add only the small measurement and ownership
fields needed by the moved pump decision.
