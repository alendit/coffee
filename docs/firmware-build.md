# Atomic CoreS3 release

`tools/build-firmware.sh` produces a credential-free bundle with main and
recovery images, the board-hosted dashboard, checksums, and deployment
instructions. GitHub Releases publish the same base bundle. Initial USB
installation requires a separate private personalization step.

## CoreS3 build

The [Coffee CoreS3 board](../firmware/upstream/) uses the upstream MicroPython
1.27.0 ESP32 port on ESP-IDF 5.5.5. The build downloads both directly and
checks the revisions of MicroPython, ESP-IDF, M5Unified and M5GFX against
[the runtime pins](../firmware/runtime.json). The ESP32 port supplies the
component lockfile for TinyUSB and mDNS. The native board code handles power
and display initialization. WebREPL and MicroPython Bluetooth are disabled.

The board manifest freezes the application and its startup modules. The main
image also carries the dashboard. The build uses the same LittleFS2 sources
as the firmware to create and verify the configuration partition. A new USB
bootstrap starts with erased NVS. An app-only OTA preserves NVS and LittleFS.

The release manifest records source revisions, recipe hashes and compiler
flags from `compile_commands.json`. The build verifies the global ESP-IDF
performance setting and the final `-Os` flag on the Coffee native modules.

Use Rust 1.85+ with Cargo, Python 3.12, Node.js/npm, Git, CMake, Ninja, GNU Make, a C/C++ toolchain,
and the native dependencies in the [Actions workflow](../.github/workflows/ci.yml).
On macOS, install the Xcode command-line tools and make GNU Make available on
`PATH`. Start from a clean Git checkout and a new build workspace with several
GB free.

The host witnesses use the installed Rust toolchain. The firmware build
downloads the pinned Espressif Rust compiler and matching core source into the
build workspace on Apple Silicon and x86-64 Linux. It verifies both SHA-256
digests before installation. To use an existing installation, set
`COFFEE_ESP_RUST` to the root containing `bin/rustc`, `bin/cargo` and the
Rust source for esp-rs/rust-build v1.100.0.0. The board links the
[no_std library](../firmware/rust/lib.rs) through the existing C headers.

Run `cargo test --locked` for the standalone Rust tests. For deterministic
host comparisons against the original controller, run
`python -m tools.check_rust_parity` from the repository root with Git history
including `b992e86366c965ee872e5d42815d8cfc11236341`. This compiles the original
implementation from that commit in a temporary directory, links it with the
Rust code, and compares PID state, stop predictions, ADC conversions, scale
frames and advertisements, scale timer and connection state, thermal calibration
and live forecasts, capture JSONL, control packets and request receipts.
Pressure acquisition tests compare signed I²C results, per-operation error
counts, event coalescing and recovery after missing or failed transactions.
It exercises steam and preheat control, input safety and gestures, changes
each bit of a full recipe separately, and compares preinfusion sequences,
stage exits, pressure forecasts and drive decisions. The pump comparison
covers calibration curves, pressure limits and release, manual override,
delayed observations and the packed triangular fit after each update.
The replay compares events and controller state after each input byte for a
recorded shot and a damaged capture, both with a plan and with a timed
service command. It also compares the storage events from 2,048 simulated
shots with damaged, missing and split commands. The OTA comparison checks
6,480 sequences, including interrupted writes and recovery decisions,
plus 3,072 USB fault traces. Additional comparisons cover full brew turns,
pump transactions, telemetry framing and heater history, storage admission
and loss receipts, display commands and panel primitives.
See [runtime ownership](rust-ownership.md) for the application boundaries.

Set `COFFEE_IDF_SOURCE` to the build workspace's `esp-idf` directory to
also compare cold-boot hardware profiles against the pinned cJSON parser.
CI checks every single-byte replacement and every truncated prefix of
the shipped profile. The [stack proof](rust-stack.md) uses the linked
firmware and is separate from these host comparisons.

On macOS use a workspace outside the symlinked `/tmp` directory, for example
`"$HOME/coffee-cores3-build"`, so ESP-IDF and CMake resolve the same paths.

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

Use a new workspace for the first build with this board. For a subsequent
build, set a new output directory and reuse the pinned SDK.

```sh
COFFEE_BUILD_OUTPUT=/tmp/coffee-release-2 \
  bash tools/build-firmware.sh --reuse /tmp/coffee-cores3-build
```

Recovery CMake caches are separated by checkout path, so a different source
worktree can reuse that toolchain without manually clearing a stale cache.
Before stamping, the script runs host checks for the linked brew PID, flow
settings admission through the C interface and SQLite shot storage.

The build checks [linked task stacks](rust-stack.md) in the main image,
including the Rust and platform call graphs. It reports the remaining
conditional storage limits separately. The same Rust archive links into
recovery, whose check follows synchronous calls from `app_main` through
the drivers before packaging. Each check removes
Xtensa property metadata only from a temporary analysis ELF and verifies that
every allocated section and `.debug_frame` retain their addresses, flags,
sizes and bytes. A failed gate stops the build. The stack reports are
`artifact/stack-checks/result.json` and `artifact/stack-checks/recovery/result.json`.
To repeat these checks on an existing image, source the pinned ESP-IDF export script first.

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
to `SSID` and `WIFI_PASSWORD`. If you want to keep a previous WebREPL password
in a private recovery file, include `WEBREPL_PASSWORD`. The firmware leaves
WebREPL disabled.

In `.local/atomic-bigbang/workspace_secrets.board.py`, assign the string `TOKEN`
to 64 lowercase hexadecimal characters generated with `openssl rand -hex 32`.
Set both files to mode 0600. The personalizer accepts literal assignments and
keeps these inputs and the personalized artifact private.

The personalizer needs a host C compiler and the pinned MicroPython source
checkout. It adds credentials to a private copy of the bundled filesystem,
remounts the image and verifies the files. It leaves the build workspace
and both firmware images unchanged.

```sh
python3 tools/personalize-release.py \
  --bundle /tmp/coffee-cores3-build/artifact \
  --workspace /tmp/coffee-cores3-build \
  --private-secrets .local/atomic-bigbang/coffee_secrets.py \
  --api-secrets .local/atomic-bigbang/workspace_secrets.board.py \
  --output /tmp/coffee-cores3-personalized
```

To personalize a downloaded bundle, pass its extracted `artifact` directory as
`--bundle` and the matching build workspace as `--workspace`.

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
