# Source navigation

Start with the module that owns the behavior. Use `rg` for a known symbol and
an AST outline to find the relevant function in an unfamiliar module.

## Native runtime

The data plane owns native task coordination and the shared lock. Hardware
operations that depend on private task state live in the corresponding
`*.inc.h` or `*.inc.hpp` file. The brew pump calculation compiles separately
and accepts a snapshot and scratch storage from its caller.

| Behavior | Start here |
| --- | --- |
| Task creation, PSRAM allocation and rollback | [Rust startup](../firmware/rust/boot.rs), [reservations](../firmware/rust/boot_adapter.rs), [FreeRTOS operations](../firmware/native_transport/data_plane.cpp) |
| Scale and pressure queue depth, loss and recovery | `sensor_ingress.hpp`, `data_plane_telemetry_queue_drops.inc.hpp` |
| Machine telemetry and frame decoding | `data_plane_telemetry_*`, `data_plane_gicar_*`, `data_plane_lcc_parser.inc.hpp` |
| Recording queues, shot queries and log storage | `shot_storage.hpp`, `data_plane_storage_*`, `data_plane_shot_*`, `data_plane_log_*` |
| OTA storage transactions | `data_plane_ota_*` |
| Display layout, rendering, capture and touch | `display_layout.hpp`, `display_render.hpp`, `data_plane_display_*` |
| Pump hardware and flow projection | `data_plane_pump_*` |
| Recipe selection, brew admission and recorded revision | `shot_recipes.hpp`, `shot_progress.hpp`, `data_plane_brew_*` |
| Recipe validation, stage transitions and pressure ramps | [Rust profiles](../firmware/rust/brew/profile.rs), [execution](../firmware/rust/brew/profile/stages.rs), [tracking](../firmware/rust/brew/profile/stages/tracking.rs) |
| Input safety, gestures and preinfusion | [Rust inputs](../firmware/rust/brew/input.rs), [preinfusion](../firmware/rust/brew/preinfusion.rs) |
| Brew input publication, coherent reads and stop-run lifecycle | `brew_observations.hpp` |
| Pump decision calculation and conditional commit | `brew_pump_decision.cpp`, `data_plane_brew_api.inc.hpp` |
| Pump calibration, limiting, scale handoff and per-shot learning | [Rust pump model](../firmware/rust/pump.rs), [controller](../firmware/rust/pump/controller.rs), [learner](../firmware/rust/pump/learn.rs) |
| Pressure conversion, acquisition and filtering | [Rust pressure driver](../firmware/rust/pressure.rs) |
| Cold-boot hardware admission | [Rust hardware profile reader](../firmware/rust/transport/profile.rs), `machine_profile.c` |
| UART capture, forwarding and lifecycle | [Rust transport](../firmware/rust/transport/mod.rs) |
| Scale protocol, connection state and timer | [Rust scale](../firmware/rust/scale.rs), [state machines](../firmware/rust/scale/) |
| PID and output-stop prediction | [Rust brew functions](../firmware/rust/brew.rs), [steam and preheat](../firmware/rust/brew/steam.rs) |
| Thermal fit, live temperature history and forecasts | [Rust calibration](../firmware/rust/thermal.rs), [live model](../firmware/rust/thermal/live.rs) |
| UART forwarding, native control operations and MicroPython bindings | `coffee_uart.c`, `coffee_uart_control_native.inc.h`, `coffee_uart_control_binding.inc.h` |
| BLE connection, GATT, scale events and bindings | `coffee_ble.c`, `coffee_ble_*.inc.h` |
| SQLite schema, transactions, admission and queries | `shot_store.cpp`, `shot_store_*.inc.hpp` |
| Control admission, plans and frame processing | [Rust control core](../firmware/rust/control/mod.rs), `control_core.h` |
| Recurring native brew cycle and output lifecycle | `brew_runtime.c`, `brew_runtime_*.inc.h` |
| Shot lifecycle, scale/pressure routing and trace emission | [Rust recorder](../firmware/rust/recorder.rs), [queues and history](../firmware/rust/recorder/) |

The existing flat native-source copy in the firmware build includes these
private headers. Stack-audit tools resolve call sites to their actual file
and local line number, including implementation files.

The pressure-failure test in `tools/test_shot_storage_pipeline.py` links
`brew_pump_decision.cpp` directly. Host tests that extract production code
use `tools/native_source.py` to expand a root's private includes. `tools/data_plane_source.py`
can select data-plane responsibility groups. These readers support the existing
compiled tests.

## Python services and HTTP

`firmware/main.py` passes the same control, temperature and preferences
services to HTTP and Workspace. `ControlService` owns the request queue and
worker. `ManualControl` and `PumpFlowControl` operate on their own state
under the shared API lock.

| Behavior | Implementation modules |
| --- | --- |
| Brew settings, NVS and configuration jobs | `brew_temperature_config.py`, `brew_temperature_storage.py`, `brew_temperature_settings.py`, `brew_temperature_worker.py` |
| Display, graph, output-stop and target-flow preferences | `controller_preferences.py` |
| Brew lifecycle, inputs and temperature control | `brew_temperature_lifecycle.py`, `brew_temperature_events.py`, `brew_temperature_control.py` |
| Control requests, queues and manual claims | `coffee_control_core.py`, `coffee_control_sessions.py`, `coffee_control_owner_queue.py`, `coffee_control_manual.py` |
| Output stopping, flow learning and owner step | `coffee_control_output_stop.py`, `coffee_control_flow_settings.py`, `coffee_control_pump_flow.py`, `coffee_control_owner_step.py` |
| Native adapter methods | `native_transport_profile.py`, `native_transport_recipes.py`, `native_transport_events.py`, `native_transport_ota.py`, `native_transport_display.py` |
| HTTP admission, authentication and dispatch | `connection.py` |
| HTTP route families | `connection_routes_machine.py`, `connection_routes_shots.py`, `connection_routes_control.py`, `connection_routes_workspace.py`, `connection_routes_config.py`, `connection_routes_ops.py` |
| HTTP response shaping and waits | `connection_core.py`, `connection_state.py`, `connection_shots.py`, `connection_waits.py` |

`firmware/source_catalog.py` lists each controller file once. Its group
determines whether release builds install it, dashboard updates transfer it
and Workspace publishes it for inspection. The same catalogue defines the
public browser asset names, content types and encoding.

## Browser dashboard

`web/app.js` imports the dashboard from `web/app-source/dashboard.js`.
Each feature module declares its imports. Edit brew form behavior in
`brew-settings-view.js`, pump slider gestures in `recipe-pump-ui.js` and
chart preferences in `graph-settings-view.js`. Dashboard startup connects these views to the
controller API, navigation and the analysis Worker.

`tools/browser_source.py` follows the entry's static imports. The build
uses this graph to bundle the page, publish the authored sources to the
Worker and generate the controller's source routes. When an import adds
or removes a module, regenerate and check the routes.

```sh
python3 -B -m tools.browser_source --write-source-refs
python3 -B -m tools.browser_source --check-source-refs
```

Use `tools/serve_dashboard.py` or `tools/serve_scale_ui_fixture.py` to serve
the page and Worker from a source checkout. The controller serves a single
minified, deflate-compressed `/app.js`. Workspace reads individual authored
modules using the same source references as the page and Worker.

## Inspect before reading

Find a function and read its owner:

```sh
rg -n 'coffee_db_query|fn process\(' firmware/rust/storage firmware/native_transport
rg -n 'fn (process|run|failure|apply)\(' firmware/rust/storage/query.rs
```

Use ast-grep for structural queries, and filter its JSON output to names and
source ranges when the matching bodies are large. Avoid outlining the entire
repository: the evidence directory and vendored assets are not implementation
navigation targets.
