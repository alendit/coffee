# Native CoreS3 data plane

The runtime is compiled into the single atomic CoreS3 image by
[`tools/build-firmware.sh`](../tools/build-firmware.sh). There is no optional
native mode. The board serves the embedded dashboard and hosts the controller
workspace.

When the native component's `micropython.cmake` is staged, release staging
verifies the pinned SQLite 3.54.1 amalgamation by the SHA3-256 of its official
archive, then copies the engine into the component before CMake compiles it.
The generated amalgamation stays under the external build workspace's
`dependencies/sqlite-3.54.1` directory rather than the source tree.

## Ownership and behavior

`coffee_uart.c` owns both CoreS3 UART drivers and the high-priority forwarding
workers. Mirrored chunks use bounded partial-write loops. Generated commands
enter a bounded queue, return an ID immediately, serialize per destination, and
publish completion or failure through command receipts. Storage, display,
MicroPython, and networking are never awaited by a forwarding worker.

The native supervisor starts forwarding on cold boot with a valid, enabled
hardware profile. Python attaches with a runtime ID and the profile digest.
Native code executes admitted commands and signal overrides. A VM soft reset
revokes that session's control while preserving the forwarding tasks and
partial frames. See [machine ownership](architecture.md#native-machine-and-control-runtime).

`HEAT %` averages valid LCC heater-request bits over the trailing five seconds,
using available samples at startup. It counts ON requests divided by all requests;
it does not measure heater power. The 60-second graph records these shorter
averages once per second. Browser capture analysis uses the same five-second
moving average while retaining separate before/after-shot statistics.

The native capture ring feeds a lower-priority SD task. It exclusively owns the
SPI SD device and IDF FAT filesystem at `/sd`; MicroPython does not mount the
card or call its VFS. Capture JSONL preserves the viewer's byte fields and adds
direction, mirrored/generated origin, sequence, profile/runtime/firmware
identity, schema revision, and RX/TX software timestamps. Records remain
bounded in memory; queue depth, high-water, drops, write/flush latency, and
errors are prepared snapshots. Files rotate at 8 MiB and retention stays under
100 MiB. Mount failure never formats the card.

The display task exclusively owns `M5.Display` and its canvas. MicroPython
composes complete drawing lists from prepared machine snapshots; the native
backend copies and validates them before the display task presents a frame.
The task presents at most five frames per second, and the display sleeps after 30
seconds without observed UART activity unless a bounded manual wake or OTA
presentation keeps it awake. UART forwarding never waits for Python
composition or presentation.

The shipped Python composition preserves target/current temperature, heater
percentage, the 60-second graph, machine timer/READY state and steam icon.
The `display` workspace area exposes live source replacement, inspection and
reset alongside screenshots. Saved user composition has its own revision and
lives outside immutable firmware releases. See [live display composition](live-display-ui.md)
for editing, persistence and failure behavior.

MicroPython exposes bounded typed operations through `/v1/state`, `/v1/config`,
`/v1/health`, `/v1/logs`, `/v1/logs/range`, `/v1/jobs/<id>`,
`/v1/commands`, and `/v1/commands/<id>`. State and health are prepared data;
target changes, ranged reads, and generated commands return asynchronous job
or command IDs. Request bodies and log pages have fixed limits. Trusted generic
workspace code is submitted through a separate bounded HTTP job protocol and
runs in a dedicated MicroPython thread; it does not execute in the uasyncio
request handler and has no hard-cancel operation. There are no dynamic recording
processors, WebREPL startup, board static assets, or old controller WebSocket
endpoint. The off-board browser runs fixed capture analysis in a bounded Worker.

The checked-in default profile is disconnected, preserving the established
Port B/Port C electrical mapping without enabling machine I/O. Port B carries
LCC TX to Gicar RX at 3.3 V; Port C carries Gicar TX through the level shifter
to LCC RX. Target temperature starts at 94 C and is persisted by the native
owner when changed.

## Pump DimmerLink connection

One native pump worker owns every DimmerLink SET, GET, frequency, calibration,
probe, and interface transition. Its persisted selection defaults to UART2 at
115200 baud, 8N1. Standard Port A wiring uses UART TX GPIO1 to DimmerLink
RX/SCL and UART RX GPIO2 from DimmerLink TX/SDA. The optional I2C interface
uses GPIO2 as SDA and GPIO1 as SCL, address `0x50`, and 100 kHz, with external
pull-up resistors.
That owner configures external I2C_NUM_0 and leaves the shared CoreS3 internal
M5.In_I2C bus on I2C_NUM_1 untouched. See RBDimmer's [I2C register map and
switch commands](https://www.rbdimmer.com/docs/dimmerlink-I2CCommunication).

Startup probes the selected interface first, then may read-only probe the other
interface to report the last confirmed active mode. The saved selection and
confirmed active mode remain separate in `pump.status()`. Boot and ordinary
retries do not send EEPROM mode-change commands. `GET /v1/pump-interface` reads
the current status. An explicit selection through `PUT /v1/pump-interface` (or
`pump.select_interface(mode, expected_idle_generation)`) is accepted only
while idle with the current idle generation. The owner saves the selection,
claims the existing unprogrammed startup-prime fence (it does not pulse the
pump), sets the old interface to zero, sends the required mode command, releases
the old driver, configures the target, and confirms it with validated register/protocol
responses. A live LCC pump/valve frame preempts before the mode command; shots
starting after the command is committed cause read-only interface reconciliation
without another mode command. Until confirmation, readiness and stale readback
remain invalid; normal pump commands are held if the selected and confirmed
interfaces differ.

UART remains installed after a missing startup GET and waits for a notification
while idle. Failed normal SET transactions retry after 10 ms, doubling the delay
after each consecutive failure (20 ms, 40 ms, 80 ms, and so on); a successful SET
ACK resets the sequence. The ACK timeout and command spacing still apply. I2C
SET requires a valid 0-100 level readback and clear status/error response; the
accepted SET percentage and actual GET level are reported separately and may
differ numerically. Nonzero I2C SET also requires calibration register `0x23`
to confirm completion and status READY. Startup requires a valid 50/60 Hz
reading from `0x20`; UART SET acknowledgments and GET readback retain their
existing protocol.

Startup uses the existing relay lease, bounded to three seconds, with SET0
best-effort before AC arrives. Requiring confirmed zero before that lease
creates a circular dependency when the uncalibrated module ignores SET0.
After I2C calibration and a valid frequency, startup must successfully SET0
and subsequently GET0 before it reports ready. Ownership, idle freshness,
shot preemption and relay safe-off checks still govern the lease. The last
startup attempt error remains visible during retry wait.

Pump status exposes the validity flags and nullable raw signed ESP-IDF results
`i2c_version_transfer_result` and `i2c_address_probe_result`. The first is the
VERSION register transaction result. Only when that transaction fails, the
same native owner makes one address-only probe of `0x50` on its existing I2C
bus and reports its separate result. A successful VERSION transaction does not
trigger an address probe; both diagnostics clear when I2C probe state is reset
or UART is confirmed.

The owner follows the vendor Tasmota [dummy-read workaround](https://github.com/robotdyn-dimmer/DimmerLink/blob/main/tasmota/berry-driver/DimmerLink.be)
for this MCU: it discards the first register-pointer read and uses the next
read as the register value.
Pump status exposes nullable `i2c_status_discarded` and
`i2c_status_authoritative` bytes and retains the most recent rejected STATUS
byte in `i2c_status_rejected`; each has a corresponding validity flag. This
keeps an invalid returned byte visible through the safe zero-output cleanup.

The first deployed switch on 2 November saved I2C but did not confirm a reply
on either interface. A diagnostic release reported address NACK at `0x50`.
After the user rewired the module and the read/startup corrections were
deployed, the approved automatic startup test confirmed I2C calibration,
50 Hz, post-calibration GET0 and ready state, with relay command off afterward.
See the
deployment and response-test evidence.
The later rounded-readback regression check
confirmed accepted SET68 with reported GET67, ready state and no pending retry.

Power DimmerLink from 3.3 V and connect its ground to CoreS3 ground. Do not
connect its VCC to the Port A 5 V rail: the module's logic levels follow VCC,
and 5 V signals are unsafe for the CoreS3's 3.3 V GPIO. RBDimmer documents
[the voltage relationship and warning](https://www.rbdimmer.com/docs/dimmerlink-tasmota-xdrv-build)
and [the required MCU/VCC match](https://www.rbdimmer.com/blog/faq-9/dimmerlink-not-detected-on-i2c-uart-mode-default-issue-32).

The separate CoreS3 power diagnostics still read the board's BUS_EN latch and
AXP2101 battery/VBUS/TS values. They do not probe or control DimmerLink.

The CoreS3 power patch carries the relevant guarded switching sequence from
[M5Unified commit 44952cb](https://github.com/m5stack/M5Unified/blob/44952cb8e4ac88bf04ad23b9dfd6f4b05c788348/src/utility/Power_Class.inl).
It preserves external-supply protection while handling an already-enabled
output and delayed TS ADC readings. Pump status exposes the BUS_EN latch and
validity-tagged battery/VBUS/TS readings; the latch is not a voltage measurement.

## Inferred steam display state

The machine owner selected an event model on 2026-10-16: a steam-button press
enters steam, and either the next steam-button press or pump activation ends it.
The selected mode remains active after button release. See
[the signal evidence and event model](steam-mode-indicator.md).

The display observes validated mirrored Gicar flag bit `0x10` for the steam
button. The controller assumes brew at startup, arms the toggle after a
validated released frame, toggles once on a later press, and ignores held
frames. It also observes the LCC pump-command candidate, control byte B bit
`0x10` (raw frame byte 2). A validated pump-off observation arms this input;
its later off-to-on edge ends active steam. A held pump command cannot create
repeated exits, and a pump exit cannot re-arm a held steam button. The inference
never changes forwarded or generated UART bytes.

If valid Gicar data becomes stale for five seconds or the native telemetry
queue reports a dropped record, the telemetry owner resets the inference to
the assumed brew baseline, clears partial parser frames and both graph
histories, and waits for clean released/off observations before arming again.
Browser capture analysis uses the same event rules and resets to its brew
baseline on sequence gaps, malformed records, or stale Gicar data. Partial
frames cannot span those boundaries. `steam_mode_source` distinguishes the
assumed brew baseline, an inferred Gicar button toggle, and an inferred LCC
pump-command exit.

Steam presentation uses a 140 C effective target and zero display offset. Brew
presentation returns to the persisted `target_temperature_c` and its 10 C
display offset; the configured target is never replaced by the steam target.
There is no validated persistent mode level to resynchronize a mid-session
controller or capture start. Starting while the machine is already steaming can
leave the inferred mode inverted. A later observed pump activation ends steam
without requiring a button press, but missed events can still leave the state
incorrect until an observed exit. The pump bit is supported by capture
correlations; its physical output has not been independently measured. These
values are display and analysis state only; they are not evidence of actual
pump actuation or the machine's physical mode.

## Display screenshots

The `display` workspace area exposes one on-demand screenshot of the last
successfully presented canvas. The native display task copies RGB888 pixels
into a lazily allocated 230400-byte PSRAM buffer. Capture does not read the
panel bus or wake a sleeping screen; `display_awake` reports whether the
screen was awake when copied. Before the first presentation, capture
fails with `frame_unavailable`.

A client supplies a unique 32-character lowercase hexadecimal `capture_id`
and the current `expected_runtime`. The retained slot stays immutable until
released. Other capture IDs receive a busy response. Status, reads, and release
check both identities, and reads contain at most 4096 bytes. Frame metadata
includes dimensions, stride, format, presentation generation, and monotonic
presentation/capture times. See [the protocol](workspace-protocols.md) for the
authenticated routes and recovery behavior.

With the private controller configuration already in `.local/workspace.json`,
save a PNG on the host:

```sh
.venv/bin/python -m tools.workspace screenshot /absolute/path/cores3.png
```

The exporter validates each chunk against the same frame metadata, writes the
PNG atomically, and releases its acknowledged slot. A lost submission response
reports the capture/runtime identities for inspection without replaying the
request. This captures the rendered framebuffer; physical panel faults still
require observation of the device.

## Build and tests

The pinned target build restores the exact IDF 5.5 FATFS component and namespaces
its `f_*` and `ff_*` symbols because UIFlow links its own oofatfs copy. The
minimal MicroPython manifest keeps asyncio but excludes the UIFlow app modules;
the controller Python files occupy the user partition and the four browser
files stay in the off-board bundle.

Focused checks:

```sh
python3 -m unittest tools.test_native_transport tools.test_typed_controller tools.test_http_stream_transport
python3 -m unittest tools.test_display_capture
node tools/test_analysis_worker.js
node tools/test_browser_app.js
```

`tools.test_native_transport` compiles the shared C core with
`-Wall -Wextra -Werror`. Its saturation witness fills the production capture
ring, checks its drop counter, and verifies forwarding still emits the intact
ordered bytes. The JSONL witness checks generated origin, direction, timestamps,
identity, schema, and invalid-length rejection. The pinned full firmware build
and artifact assembly are recorded in the package progress log; none of these
checks exercises electrical behavior or writes to a physical board.

CPython tests and target compilation do not execute controller imports under
MicroPython. Smoke-test changed startup helpers on the matching runtime before
activation. In particular, keep decorators free of function metadata assignments:
MicroPython rejects writes to a function or closure's `__name__` and `__doc__`,
which can stop module import before application diagnostics initialize.
