# Coffee for Lelit Victoria

[![Host tests](https://github.com/alendit/coffee/actions/workflows/ci.yml/badge.svg?branch=main&event=push)](https://github.com/alendit/coffee/actions/workflows/ci.yml)
[![Latest firmware release](https://img.shields.io/github/v/release/alendit/coffee?label=firmware)](https://github.com/alendit/coffee/releases/latest)

Coffee adds a touchscreen controller and local browser dashboard to the Lelit
Victoria PL91T. An M5Stack CoreS3 SE sits between the factory display and machine
control boards, running the proxy and recording shots on microSD.

- **During a shot**, see temperature, heating requests, and pressure or cup flow
  when the corresponding sensors are connected.
- **After a shot**, review the recorded phases, traces, yield, and tasting notes
  in the browser.
- **For the next shot**, edit recipes with stages driven by pump power, pressure,
  estimated inlet flow, or output over time. Calibrated pump control and a
  compatible scale enable the corresponding targets and weight-based stopping.

![CoreS3 controller showing the ready temperature, selected recipe, sensor status, and recent temperature and heating traces](docs/screenshots/controller.png)

<details>
<summary>See a recorded shot in the browser dashboard</summary>

![Browser shot history with duration, yield, brew phases, and control and scale traces](docs/screenshots/browser-shot-history.png)

</details>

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
