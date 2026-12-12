# Coffee for Lelit Victoria

[![Host tests](https://github.com/alendit/coffee/actions/workflows/ci.yml/badge.svg?branch=main&event=push)](https://github.com/alendit/coffee/actions/workflows/ci.yml)
[![Latest firmware release](https://img.shields.io/github/v/release/alendit/coffee?label=firmware)](https://github.com/alendit/coffee/releases/latest)

Coffee adds a touchscreen controller and local browser dashboard to the Lelit
Victoria PL91T. An M5Stack CoreS3 SE sits between the factory display and machine
control boards, running the proxy and recording shots on microSD.

- **While warming up or steaming**, follow the temperature and heater request over the last minute.
- **During a shot**, see the active recipe stage, its target and the measured response. Edit the next recipe at any time. The running shot keeps its original revision.
- **Afterwards**, inspect the timing of pressure, pump request and first liquid. Add tasting notes or share the whole shot or a selected interval as a PNG.

![CoreS3 showing the third stage of a pressure ramp](docs/shot-graphs/previews/mcu-live.png)
![CoreS3 showing pressure and cup weight during that stage in History](docs/shot-graphs/previews/mcu-selected.png)

These CoreS3 previews use the display renderer and fonts with replay data.
See [how to read the graphs](docs/shot-graphs/guide.md) for Ready, Steam,
shot navigation, sample timing and exports.

![Browser showing the same ramp across pressure, pump request and cup weight at 16.650 seconds](docs/shot-graphs/previews/desktop.png)

Open the full dashboard on [desktop](docs/screenshots/browser-shot-history.png)
or [phone](docs/screenshots/browser-shot-history-phone.png), or see a
[zoomed PNG with all six traces](docs/shot-graphs/previews/export.png).

Recipes can target pump power, pressure, estimated inlet flow or output
over time. Calibrated pump control and a compatible scale enable the
corresponding targets and weight-based stopping.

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

Get the main and recovery images, manifest, and checksums from
[GitHub Releases](https://github.com/alendit/coffee/releases). Use the
[firmware guide](docs/firmware-build.md) for private personalization and the
initial USB installation. The [bring-up guide](docs/bring-up.md) covers
connection and optional workspace access.

## Build and test

Build the pinned CoreS3 firmware from a clean Git checkout with Python 3.12,
Node.js, and the [host build tools](docs/firmware-build.md). The build stamps
and tags its source commit before compiling both images.

```sh
python3.12 -m venv .venv
.venv/bin/python -m pip install -r tools/requirements.txt
npm ci --prefix tools/browser-minifier
bash tools/build-firmware.sh /tmp/coffee-cores3-build
bash tools/check-host-tests.sh /tmp/coffee-cores3-build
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
