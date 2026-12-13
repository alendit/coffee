# Atomic CoreS3 release

`tools/build-firmware.sh` produces a credential-free bundle with main and
recovery images, the board-hosted dashboard, checksums, and deployment
instructions. GitHub Releases publish the same base bundle. Initial USB
installation requires a separate private personalization step.

## Upstream MicroPython trial

The [Coffee CoreS3 board](../firmware/upstream/) builds the main application
on the upstream MicroPython 1.27.0 ESP32 port. It freezes the Coffee application
and embeds the dashboard. Native M5Unified and M5GFX still handle the board.
The image leaves out UIFlow's runtime, Python M5 bindings and peripheral apps.

Start with a completed release SDK, a clean checkout and a new output directory.
The trial creates its own firmware version commit and tag.

```sh
bash tools/build-upstream.sh /tmp/coffee-cores3-build /tmp/coffee-upstream-trial
```

The script exports pinned sources from the SDK cache and reuses the patched
ESP-IDF, toolchain and component downloads. It compares the compiled partition
table with the release build and runs the same stack checks. The output is
`build/micropython.bin` under the trial directory, with evidence in
`stack-checks/`. The trial produces no recovery image or release bundle.

UIFlow remains the default for releases and their source catalog. Before
switching, check the upstream image on a CoreS3 for USB access, display and
power initialization, BLE, UART continuity across VM resets and OTA recovery.

## CoreS3 code-size profile

The main app uses component-local `-Os` overrides for the pinned `esp-dl`,
`esp32-camera`, `espressif__esp_jpeg`, M5Stack face/pedestrian models and QR
decoder, and the compiled audio pipeline, codec, and ADF library sources to fit
the fixed `ota_0` slot. The build first resolves IDF-managed components, then
applies `firmware/native_transport/peripheral-size-fit.patch` across the pinned
UIFlow and ESP-ADF trees. Precompiled audio vendor archives remain untouched.
The build does not change the partition layout, remove runtime features, or
change global optimization settings. The native Coffee control, UART,
telemetry, and network C modules keep their existing source-scoped `-Os`
options.

`manifest.json` records the exact source revision and recipe file hashes,
component translation-unit counts, observed optimization flag sequences from
the generated `compile_commands.json`, and the Coffee native module flags. This
profile is a code-size fit; peripheral and audio runtime performance has not
been measured, and no runtime improvement is claimed.

The build pins UIFlow `50e440780492aa847378c7d3477ab912f7063bac`, MicroPython
`78ff170de9e32c79db6e64d3e33d2bd60002bdcd`, and ESP-IDF
`735507283d5b2f9fb363a1901172dbd9e847945d`. Its selected ESP-IDF patch removes
the FATFS component, so the build restores the exact pinned component and
namespaces its FATFS symbols to coexist with MicroPython oofatfs. The build also
disables MicroPython LVGL and extends UIFlow's CoreS3 frozen manifest so the
required `_boot.py` and board startup modules remain present. UIFlow display
assets stay off the controller filesystem image.

Use Python 3.12, Node.js/npm, Git, CMake, Ninja, GNU Make, a C/C++ toolchain,
and the native dependencies in the [Actions workflow](../.github/workflows/ci.yml).
On macOS, install the Xcode command-line tools and make GNU Make available on
`PATH`. Start from a clean Git checkout and a new build workspace with several
GB free.

Acorn reads the browser source imports, esbuild bundles the page and Terser
minifies the release scripts. Install the locked versions after checkout and
when the lockfile changes.

```sh
npm ci --prefix tools/browser-minifier
bash tools/build-firmware.sh /tmp/coffee-cores3-build
```

The base bundle is under `/tmp/coffee-cores3-build/artifact`. The build stages
one Git commit and tag with a Europe/Berlin timestamp and uses that version in
both images. For a downloaded archive, verify the accompanying `.sha256` file
with `sha256sum -c` on Linux or `shasum -a 256 -c` on macOS, then extract it.

Embedded Python sources omit comments and compact block indentation, continuation
indentation, and horizontal operator/punctuation gaps. Packaging verifies token and syntax-tree equivalence
and preserves string literals and traceback line numbers. This reduces flash
usage without changing the partition layout or compiler optimization profile.

```sh
bash tools/build-firmware.sh /private/tmp/coffee-cores3-release
```

For later builds with the same board patches, keep the pinned toolchain workspace and run
`bash tools/build-firmware.sh --reuse /private/tmp/coffee-cores3-release`.
Use a fresh workspace for the first build with the linked brew PID.
Recovery CMake caches are separated by checkout path, so a different source
worktree can reuse that toolchain without manually clearing a stale cache.
Before stamping, the script runs host checks for the linked brew PID, the C flow
settings admission boundary and SQLite shot storage.

The build runs the compiled telemetry and storage stack gates before building
recovery and packaging. It removes Xtensa property metadata only from a temporary
analysis ELF and verifies that every allocated section and `.debug_frame` retain
their addresses, flags, sizes and bytes. A failed gate stops the build; passing
logs and the ELF hash receipt are copied into `artifact/stack-checks/`.
To repeat these checks on an existing image without compiling or stamping:

```sh
python3 tools/check_firmware_stacks.py /path/to/micropython.elf \
    --toolchain-dir /path/to/xtensa-esp-elf/bin --output-dir /private/tmp/coffee-stack-checks
```

The resulting `/private/tmp/coffee-cores3-release/artifact/` contains
`firmware.bin`, `manifest.json`, `SHA256SUMS`, `browser/`, a tested
`serve_dashboard.py` launcher, and controller sources under `controller/`.
The manifest identifies the selected
freshly verified rollback image at
`.local/atomic-bigbang/pre-cutover-flash.bin` and its SHA-256 evidence at
`.local/atomic-bigbang/pre-cutover-flash.sha256`. The backup image itself is not copied
into the public build artifact because it contains the previous installation's
private settings.

## Private personalization

Create `.local/atomic-bigbang/coffee_secrets.py` with literal string assignments
to `SSID`, `WIFI_PASSWORD`, and `WEBREPL_PASSWORD`. Use the existing WebREPL
password if migrating a board. For a fresh install, supply a private nonempty
value for the recovery record. The firmware runs with WebREPL disabled.

In `.local/atomic-bigbang/workspace_secrets.board.py`, assign the string `TOKEN`
to 64 lowercase hexadecimal characters generated with `openssl rand -hex 32`.
Set both files to mode 0600. The personalizer accepts literal assignments and
keeps these inputs and the personalized artifact private.

Source the pinned build environment and create a private personalized bundle:

```sh
export PATH=/tmp/coffee-cores3-build/bin:$PATH
export IDF_PATH=/tmp/coffee-cores3-build/esp-idf
export IDF_TOOLS_PATH=/tmp/coffee-cores3-build/idf-tools
source "$IDF_PATH/export.sh"
python3 tools/personalize-release.py \
  --bundle /tmp/coffee-cores3-build/artifact \
  --workspace /tmp/coffee-cores3-build \
  --private-secrets .local/atomic-bigbang/coffee_secrets.py \
  --api-secrets .local/atomic-bigbang/workspace_secrets.board.py \
  --output /tmp/coffee-cores3-personalized
```

Personalization uses the pinned local build workspace to create a filesystem
with Wi-Fi and workspace settings. It also stores the supplied WebREPL password
in a private recovery file. To personalize a downloaded bundle, pass its
extracted `artifact` directory as `--bundle` and supply a compatible staged
local build workspace as `--workspace`.

## Initial USB install and recovery

Check a selected image without touching the board:

```sh
.venv/bin/python tools/deploy-workspace.py /tmp/coffee-cores3-personalized
```

Disconnect the machine harness and save a full-flash backup of any existing
installation before proceeding. Put the CoreS3 in ROM download mode by holding
the bottom RST button until the internal green LED lights, then release it.
Replace `/dev/tty.usbmodemXXXX` with the board's serial device. The wrapper
checks the ROM connection and writes at 460800 baud.

```sh
.venv/bin/python tools/deploy-workspace.py /tmp/coffee-cores3-personalized \
  --port /dev/tty.usbmodemXXXX --execute
```

The CoreS3 runtime USB interface does not reliably enter the ROM loader through
USB control-line resets. The tool therefore has no automatic-reset mode and
refuses to write unless its non-mutating ROM preflight succeeds.

See the [firmware update and recovery guide](firmware-ota.md) for Wi-Fi updates,
the recovery partition, and backing up or migrating an existing installation.

The merged image covers addresses `0x0` through `0xf5ffff`. The final 640 KiB
internal `storage` partition at `0xf60000` remains untouched. The rollback image
is a verified 16 MiB full-flash read. The SD card is external to flash; native
mount disables format-on-failure and the storage worker caps retained captures
at 100 MiB. Preserve the complete SD card during either operation.

The controller also exposes its generic workspace code mode through a bounded
HTTP submit/job/reconcile/inspect protocol. Code runs in a dedicated MicroPython
thread outside the HTTP request loop; the generic MCP `execute` tool waits for
its receipt. The typed `/v1/` data API and native data plane remain independent.

After boot, open the dashboard at the CoreS3's address on your local network.

The page uses the same-origin typed state, configuration, capture, and command
routes without credential controls. Workspace code execution and MCP discovery
remain authenticated. `tools/serve_dashboard.py` remains available as an
optional loopback development server and authenticated proxy.
