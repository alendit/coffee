# Coffee for Lelit Victoria

[![Host tests](https://github.com/alendit/coffee/actions/workflows/ci.yml/badge.svg?branch=main&event=push)](https://github.com/alendit/coffee/actions/workflows/ci.yml)
[![Latest firmware release](https://img.shields.io/github/v/release/alendit/coffee?label=firmware)](https://github.com/alendit/coffee/releases/latest)

Coffee adds a touchscreen controller and local browser dashboard to the Lelit
Victoria PL91T. An M5Stack CoreS3 SE sits between the factory display and machine
control boards, running the proxy and recording shots on microSD.

## On the CoreS3

<p align="center">
  <img src="docs/shot-graphs/previews/mcu-heat-loading.png" alt="Heat loading at 77% with a 92 °C target">
  <img src="docs/shot-graphs/previews/mcu-live.png" alt="Stage 3 of 4, ramping toward 9 bar at 25.2 seconds">
  <br>
  <img src="docs/shot-graphs/previews/mcu-timed.png" alt="Timed extraction with dashed targets at 36 g and 50 seconds">
  <img src="docs/shot-graphs/previews/mcu-selected.png" alt="History with the 10.2-second ramp highlighted on the pressure and cup weight graphs">
</p>

These [display previews](docs/shot-graphs/previews/README.md) show simulated
heat loading, a ramp to 9 bar, timed extraction and the recorded ramp in History.

- **While warming up or steaming**, follow the temperature and heater request over the last minute.
- **During a shot**, see the active recipe stage, its target and the measured response. Edit the next recipe at any time. The running shot keeps its original revision.
- **In History**, tap a colored segment to see the stage duration and highlight it on both graphs.

## In the browser

In **Shot history**, each stage colors the same time interval on every
plot and in the shared PNG. Select a stage to deepen its shading, then
move the cursor to compare pressure, pump request and cup weight.
In this Cremina Level Kimbo recording, the
[cursor at 16.650 seconds](docs/shot-graphs/guide.md#what-happened-at-16650-seconds)
shows the latest reading from each trace with its own timestamp.

<p align="center">
  <picture>
    <source media="(max-width: 700px)" srcset="docs/screenshots/browser-shot-review-phone.png">
    <img src="docs/screenshots/browser-shot-review.png" alt="Cremina Level Kimbo shot history with the pressure ramp selected and a shared cursor at 16.650 seconds">
  </picture>
</p>

Add tasting notes and share the whole shot or a selected interval as a PNG.
See the full dashboard on [desktop](docs/screenshots/browser-shot-history.png)
or [phone](docs/screenshots/browser-shot-history-phone.png) and the
[export with all six traces](docs/shot-graphs/previews/export.png).

## Try the dashboard without hardware

Install Python 3 and Node.js, then start the dashboard against a simulated controller.

```sh
git clone https://github.com/alendit/coffee.git
cd coffee
npm ci --prefix tools/browser-minifier
python3 tools/serve_scale_ui_fixture.py --port 8765
```

Open [the local dashboard](http://127.0.0.1:8765/). You can edit recipes and
open a sample recording. The [fixture guide](docs/browser-task-view-fixture.md)
shows how to switch machine states and load example shots.

## Set up a machine

Start with the [hardware bill of materials and setup](docs/hardware-setup.md).
It covers the passive UART connection, the inline proxy, and the optional
pressure sensor, pump dimmer, and Bluetooth scale. Once installed, the
controller serves the dashboard at its address on your local network.

Recipes can target pump power, pressure, estimated inlet flow or output
over time. Calibrated pump control and a compatible scale enable the
corresponding targets and weight-based stopping.

Get the main and recovery images, manifest, and checksums from
[GitHub Releases](https://github.com/alendit/coffee/releases). Use the
[firmware guide](docs/firmware-build.md) for private personalization and the
initial USB installation. The [bring-up guide](docs/bring-up.md) covers
connection and optional workspace access.

## Build and test

The [Rust controller library](firmware/rust/) runs on the CoreS3. It validates
the hardware profile at boot, forwards and records UART traffic, manages
control sessions and checks input safety. It runs recipe stages, preinfusion,
pressure and flow control, pump calibration and learning, Bluetooth scale
discovery, the shot timer and weight-based stopping. It also schedules heater
output and runs thermal prediction and PID for brewing, preheating and steam.

Rust owns the UART supervisor and workers, brew, pump, telemetry, scale,
touch, display, storage, network receiver and update watchdog task entries.
It also drives OTA and recovery decisions. The [runtime ownership guide](docs/rust-ownership.md) describes
the shared state, bindings and drivers that remain in C and C++. The
controller and browser workspaces retain their public interfaces.
The [linked stack checks](docs/rust-stack.md) give task budgets for both
build variants and list the outstanding storage and SDK obligations.

Build the pinned CoreS3 firmware from a clean Git checkout with Python 3.12,
Node.js, Rust 1.85+ with Cargo, and the [host build tools](docs/firmware-build.md). The build stamps
and tags its source commit before compiling both images.

```sh
python3.12 -m venv .venv
.venv/bin/python -m pip install -r tools/requirements.txt
npm ci --prefix tools/browser-minifier
bash tools/build-firmware.sh "$HOME/coffee-cores3-build"
bash tools/check-host-tests.sh "$HOME/coffee-cores3-build"
COFFEE_IDF_SOURCE="$HOME/coffee-cores3-build/esp-idf" .venv/bin/python -m tools.check_rust_parity
```

GitHub Actions runs the firmware build and the complete host suite for pull
requests and pushes to `main`. Manually run **Tests and firmware** on `main`
to publish the tested bundle under its build tag.

For development, start with the [architecture map](docs/architecture.md) and
[source navigation guide](docs/source-layout.md). See the [recipe definition](docs/staged-recipes.md)
for staged profiles and the [workspace protocols](docs/workspace-protocols.md)
for controller and browser code access.

## License

Coffee source is available under the [Apache License 2.0](LICENSE).
See [third-party notices](NOTICE) for bundled components and firmware dependencies.
