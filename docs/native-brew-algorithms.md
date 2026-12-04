# Native brew algorithms

Custom brew control runs in a native FreeRTOS task. Python keeps saved settings,
configuration jobs, target mirroring and the browser/CoreS3 interface. The task
reads native telemetry, checks phase and freshness, invokes the loaded algorithm
and maintains the existing bounded UART control lease. It does not call Python.
The algorithm runs only for new sensor samples; each accepted duty is handed to
the native control core as an integer ON duration with a stable one-second
window origin. The core selects the heater bit at each outgoing LCC candidate
start, independently of PID and sensor cadence.

The supplied algorithm implements the existing PID and feedforward equations.
Its parameter units and saved defaults are unchanged. This migration changes
execution ownership; it does not establish new PID tuning or shot performance.

## Lifecycle

There is one loaded module. The shared native loader reads the default directly
from the running image's `controller/brew/algorithm.so` asset. An explicit
hotload can select `/sd/modules/brew/algorithm.so`. Both sources use the same ELF
relocation, symbol lookup and unload lifecycle. The native task alone owns its
handle and state. Python management uses `BrewTemperatureService`:

```python
service.configure_algorithm()          # apply current saved parameters
service.arm_algorithm()                # requires a fresh subsequent brew start
service.disarm_algorithm()             # release custom output
service.replace_algorithm(module_bytes) # replace, load and leave disarmed
service.replace_algorithm(source="sd") # explicitly hotload a staged SD file
service.replace_algorithm()            # restore the running image's module
service.status()
```

`replace_algorithm()` without arguments always loads the image. Passing bytes
stages and hotloads a custom SD module. Selecting `source="sd"` loads an already
staged file. The selection lives only in that request: reboot, reflash and normal
reloads all use the image, even if the custom file remains on the card. No saved
setting or boot flag enables hotloading. Status reports `algorithm_source` as `image`, `sd`, or `none`,
alongside the loaded identity. Replacement
releases output, frees the old state and closes the old ELF before loading the
new file, including when its filename is unchanged. A failed load remains on
stock control. Configuration is copied into native-owned memory. Boot never
restores armed state.

Management runs between algorithm calls. The normal call does not acquire a
replacement mutex, track readers, allocate memory or interact with Python.
The existing short UART authority locks remain around claim/program/renew
operations; they are never held over plugin execution. A timed-out management
caller cannot free a module still owned by the task.

Plugins are trusted native code. A hung call cannot safely be unloaded by a
second task. UART workers have higher priority and the output lease expires
without renewal. Native instructions can still crash the device; this interface
is not a sandbox.

## Build and install an algorithm

The C ABI is [brew_algorithm_abi.h](../firmware/native_transport/brew_algorithm_abi.h).
The supplied implementation is
[pid_plugin.c](../firmware/native_transport/brew_pid_plugin/pid_plugin.c).
Build for ESP32-S3 using the pinned IDF/toolchain environment used by the firmware:

```sh
python3 tools/build_brew_algorithm.py --project "$PWD" --workspace /path/to/build-workspace
python3 tools/update_brew_algorithm.py /dev/cu.usbmodem2101 /path/to/build-workspace/brew-plugin-artifact/coffee_brew_algorithm.so
```

Use committed sources and the explicit USB port for the connected CoreS3. The
first command builds only the algorithm. The second stops overrides, unloads
the module, transfers and verifies the file, then restores the application with
a reboot using the image module. It does not flash firmware or hotload code.
After startup, explicitly hotload the staged file through the workspace:

```sh
python3 tools/workspace.py execute 'import brew_temperature; brew_temperature.active_management_service().replace_algorithm(source="sd")'
```

The hotload leaves brew control disabled. Enable it through the usual settings
when ready. Calling `replace_algorithm()` restores the image without rebooting.

SD access is native: Python can read the packaged flash asset but cannot open
`/sd`. A fixed native sink owns temporary writes, size/hash checks, synchronization
and installation. FATFS cannot overwrite an existing filename by rename, so
installation retains a previous-file backup until the new file is installed.
During an explicit SD operation, a missing current file is recovered from that backup. An incomplete
temporary file is ignored.

Firmware releases build the initial algorithm after the clean source stamp and
embed it in the verified release payload. The loader consumes those image bytes
directly, using temporary aligned PSRAM input only when needed by the ELF parser;
executable code/data are relocated into RAM as before. Nothing is copied to SD.
An active custom module is discarded on every reboot, including upgrades and
rollback. The staged file remains available for a future explicit hotload. An
incompatible, invalid or unreadable custom module reports an error and leaves
control disarmed; it does not silently select the image instead.
The former `/sd/brew` and `/sd/cache/brew` directories are unused. Their contents
may be older firmware materialization and are not promoted to custom overrides.
Use the normal update command to stage a custom module at the new path. SD
readiness and file recovery are checked only for custom operations; loading the
image does not inspect or wait for SD storage.

## Status and validation

The current status includes the loaded module hash/ABI, armed/active state,
reason, native step count and step duration/interval counters. These distinguish
native progress from HTTP or display responsiveness. The counters measure
software execution, not heater power or puck temperature.

Host tests exercise the production runtime with a fake clock and UART boundary,
PID reference vectors, same-name module replacement, load failures, command
ownership, session revocation, input freshness and interrupted asset installation.
The target build and actual CoreS3 load/control observations are recorded
separately under `evidence/native-algorithms/20261020/`.
