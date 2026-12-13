# Shot-to-shot temperature learning

The [linked PID](native-brew-algorithms.md) uses a machine response model.
The [shot storage worker](../firmware/native_transport/data_plane_temperature_learning_storage.inc.hpp)
fits heater gain and delay from recorded samples after the thermal trace
closes. Interrupted shots are excluded. The [thermal control guide](native-brew-thermal-control.md#planned-end-and-learning)
describes the fit and the conditions for accepting it.

The [SQLite store](../firmware/native_transport/shot_store_temperature_learning.inc.hpp)
keeps the machine profile under `machine-thermal-v1`. Shot and recipe identifiers
record the source of each fit. Firmware updates preserve this data. Each shot
uses its admitted model even if another fit completes while it is running.

`GET /v1/config` exposes the learned parameters, fit provenance and active
model. Queue a reset with `POST /v1/config/temperature-learning/reset` and
body `{"runtime_id":"…"}`. Check the status for completion or failure.

Host witnesses run with `python3 -m tools.test_temperature_learning`,
`python3 -m tools.test_brew_native`, `python3 -m tools.test_shot_store`,
`python3 -m tools.test_shot_storage_pipeline`,
`python3 -m tools.test_brew_temperature_native`, and
`python3 -m tools.test_typed_controller`. They do not establish device timing or
physical temperature response. The October acceptance record describes the
earlier feedforward multiplier implementation.
