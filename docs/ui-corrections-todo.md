# UI corrections — 2026-11-04

Worktree branch: `codex/display-ui-corrections`.
Apply device fixes to the browser where the same information is presented.

## Graph and shot metrics

- [x] Fix missing pressure in the CoreS3 live-shot graph.
- [x] Hide flow in the steam graph.
- [x] Put the pressure scale outside the graph on the left, below temperature;
  reduce label sizes as needed.
- [x] Match graph label colors to their traces.
- [x] Show pump request beside pressure during a shot, with evenly spaced metrics.

Package 1 host evidence: `python -m unittest tools.test_display_ui` (45 tests),
`node tools/test_browser_app.js`, `python tools/test_display_geometry.py`, and
`python -m unittest tools.test_native_transport.NativeCoreTests.test_native_task_graph_geometry_masks_gaps_and_continuous_flow_extent`,
`python -m unittest tools.test_task_view.TaskViewTests.test_live_pressure_trace_requires_fresh_samples_and_marks_stale_gap`,
and the two graph-mask storage tests all pass. A pixel preview was not available; see
`/private/tmp/coffee-ui-corrections-progress.md:18-22`.

Pressure root cause: TaskView required `has_filtered_pressure`, which the
native status bridge does not export. It now accepts a fresh, valid integer
`filtered_pressure_millibar`; null and stale readings remain gaps. The regression
fixture uses the bridge's actual fields and fails against the previous consumer
(255/missing instead of 158). All 76 TaskView/display tests and the browser suite
pass with the fix. A custom graph mask can still deliberately disable pressure.

## Ready view

- [x] Keep the temperature / heat-request graph visible while ready.
- [x] Remove the ready progress timeline and preheating timer.

Package 2 host evidence: `python -m unittest tools.test_display_ui` and
`node tools/test_browser_app.js` pass. The ready graph reuses the temperature/
heat histories; the task ready/cold state and recipe controls remain active.
Final layout review also removed the duplicate live pressure overlay and moved
the flow-control indicator clear of the shot metrics and landscape ready graph.

## Steam transition

- [x] Leave steam mode only after continuous pump engagement exceeds 2 seconds.

Package 3 host evidence: the production-linked native steam detector witness
passes, including short pulses, exactly 2 seconds, more than 2 seconds, and
mode/signal-gap resets. Device and browser consume this shared native mode.

## Verification and delivery

- [x] Verify graph/metric behavior with focused host checks.
- [ ] Render a pixel/device preview (unavailable in this session).
- [x] Verify ready-view behavior with focused host checks.
- [x] Verify steam timing at, below, and above the threshold, including reset.
- [x] Commit each completed work package.

Firmware build, deployment, device performance, and physical steam acceptance
have not run. All implementation items are committed and host-verified; a
pixel preview and physical acceptance remain unperformed.

Broader verification at `979ef7c`: the 173-test native transport/editor/brew
run has 3 failures and 8 errors, identical to a clean archive of base `51915bb`.
They concern pressure calibration fixture expectations, the wake witness's
rotation stubs, the profile pin fixture, and host thread-stack sizing. Focused
changed-path witnesses pass; these existing failures were preserved.
