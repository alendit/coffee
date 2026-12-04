# Controller sounds

The CoreS3 speaker plays seven original, restrained bell phrases inspired by Japanese
station and device chimes. They use soft attacks, short decays, restrained
harmonics and a D-major pentatonic palette:

| Event | Phrase | Length |
| --- | --- | --- |
| Shot start | D6 → A6 | 480 ms |
| Preinfusion end | E6 → A6 | 400 ms |
| Shot end | A6 → E6 → D6 | 830 ms |
| Wake from standby | D5 → A5 → D6 | 720 ms |
| Enter standby | A5 → E5 → D5 | 760 ms |
| Enter steam mode | E5 → A5 → B5 | 560 ms |
| Leave steam mode | B5 → A5 → E5 | 700 ms |

Standby follows the machine-off view: no fresh machine sample within five
seconds, or an off timer state. A return to fresh, non-off telemetry plays the
wake cue. Each transition plays once. The first observation establishes a
silent baseline, and panel sleep, touch wake and OTA overlays do not change
machine standby. These two cues do not require shot admission or an active
transport run. If a standby transition coincides with a shot cue, the standby
transition takes priority. Steam cues follow the published native steam mode:
entering steam plays the rising phrase; leaving through the steam-button toggle
or the existing pump-exit detection plays the falling phrase. They indicate mode
transitions rather than temperature readiness or opening/closing the steam wand.
Startup, unknown mode, stale telemetry and assumed-brew resets establish a silent
steam baseline. A wake into steam plays only wake. Mode transitions take priority
over simultaneous shot cues.

Preinfusion end means normal extraction starts after pressure acquisition and
bloom. Recipes without preinfusion play only the start and end cues. The start
cue plays once when native brew admission begins shot preheat.
The live Brew view and cue use the same admission. A held-button flush
and a backflush cleaning chord leave the brew cue silent. The end cue requires
an observed shot-to-last-shot transition. Loss of known/fresh shot state
resets extraction/end tracking.

The native display task checks brew admission and telemetry every 200 ms,
including when the screen sleeps or no Python UI frame changes. It copies only
the sound inputs under the existing lock, then queues playback outside the
lock. No control, telemetry or UART loop gains audio work. After canvas
allocation, speaker configuration is set without starting the driver. The first
cue starts it; failed startup is cleaned up and leaves the controller silent.
Once playback is idle for at least 200 ms, the display owner ends the speaker
driver. The grace period uses elapsed time so catch-up display passes cannot
cut off the last DMA samples.

M5Unified's mixer reads static signed 8-bit mono PCM directly from flash at
12 kHz, using a 24 kHz hardware output and master volume 80/255 (raised from
64/255 for all seven cues). WAV previews retain their PCM sample level; the
speaker master-volume setting applies on the CoreS3. Channel 7 is
reserved for these cues; a new cue replaces the preceding one to avoid delayed
notifications.

Settings → Sounds exposes only volume and mute. Both use the existing
configuration record, revision checks and save worker through `/v1/config`.
Older records default to volume 80 and unmuted. A sound-only save does not
reconfigure the temperature controllers. The display owner applies the two
native values; muted cues are consumed rather than replayed after unmuting.
There is no separate sound storage, endpoint, task or audio buffer.
The preferences add two small native state values and two fields in the
existing settings object; sample RAM and playback buffers are unchanged.

The seven sample arrays consume **53,400 bytes of flash and zero sample RAM**.
Playback still requires temporary RAM: the unchanged 2,304-byte speaker task
stack (which includes its 1,024-byte mixer buffer), 1,024 bytes of DMA payload
(two 256-frame mono 16-bit buffers), and task/I2S metadata. This reduces the
previous 4,096-byte DMA payload by 3,072 bytes. Task and DMA resources are
released between cues. A small library semaphore remains after first use;
observer/playback state uses the already allocated display stack. This is not
a zero-RAM audio driver. No additional Coffee task, sample buffer, queue,
decoder, synthesis or per-frame allocation is introduced.

`tools/generate_shot_sounds.py` owns the score and synthesis. It writes
`firmware/native_transport/shot_sound_pcm.h`; playback does no synthesis or file
I/O. To regenerate and listen locally:

```sh
python3 tools/generate_shot_sounds.py --preview-dir .local/shot-sounds
```

To verify the committed samples and the production display loop:

```sh
python3 tools/generate_shot_sounds.py --check
python3 -m unittest tools.test_display_capture tools.test_shot_storage_pipeline
```

The generator can also check a real linked image. It compares every cue's bytes
with the score and requires its entire symbol to reside in flash rodata:

```sh
python3 tools/generate_shot_sounds.py --check --elf /path/to/micropython.elf \
  --toolchain-dir /path/to/xtensa-esp-elf/bin
```

Host checks verify request acknowledgement before pump start, one-shot delivery,
interruption/restart handling and the actual display-loop playback calls.
Physical speaker loudness, audio quality and device timing require a listening
check on the CoreS3. First-cue setup latency, possible underflow with the smaller
DMA queue, and matched active-playback CPU/heap behavior remain device checks.
No device performance improvement is claimed.

## Verification on 2026-11-06

- All 21 display and shot-storage integration checks passed. The HTTP witness
  fixture was refreshed for the current steam-profile and power-service startup
  seams; it binds its temporary localhost server outside the sandbox.
- PCM regeneration check passed: 20,520 sample bytes, with zero-valued first
  and last samples and peaks below clipping.
- Main and recovery built successfully as `20261106195154`, at tagged source
  `60a8d58baad117a571f535c44719a008cf0a0f17` (implementation `d8af739`).
  The build reused the pinned local toolchain after checking that build recipes,
  vendor patches and recovery sources matched its prior verified build.
- Main image: 9,825,216 bytes; recovery: 379,008 bytes. Both fit their partitions.
  Bundle checksum, release-identity and component admission passed through
  `tools/deploy-workspace.py`'s read-only `validate_bundle`. All three generated
  PCM byte sequences were also found in the compiled main image.
- Bundle: `/private/tmp/coffee-shot-sounds-release/artifact`.
  Release ID: `c6a4b581a9de38773ded9501c9acd2ded32cdbbc72b1374511b39c4a0de8e2c2`.
  Main SHA-256: `ff1b0a38e652c7a5dfff1464a9b62c945b9f891255f0100d893c8c17851d5ff8`.
  Build command: `bash /private/tmp/coffee-shot-sounds-build.sh`, exit 0.
  Build log: `/private/tmp/coffee-shot-sounds-build.log`.
- No upload, activation or physical speaker test was performed. Device CPU,
  memory headroom, control latency under playback and perceived volume remain
  unmeasured.

## Standby extension on 2026-11-07

- Added wake and standby phrases and raised the shared speaker volume from
  64/255 to 80/255. The generated samples total 38,280 bytes; all have zero first
  and last samples and peaks below clipping. Regeneration check passed.
- All 14 display checks passed. The production display-loop witness exercises
  shot start, extraction, shot end, sample expiry into standby and fresh-machine
  wake, with repeated observations. Standby/wake still play with shot admission
  inactive. Existing panel sleep/wake and OTA cases stay silent.
- The broader 21-test display/shot-storage run had two compilation failures in
  existing extracted telemetry fixtures. Both reproduced on clean baseline
  `d9087b7e6b32c5e3063905ed7947fee1bb24ce52`: missing cleaning-chord helpers and
  constant, plus missing BOOKOO timer-phase declarations in the queue witness.
  These fixtures do not include the updated production dependencies; they are
  not recorded as passing or changed by this sound extension.
- Main and recovery built successfully as `20261107102457`, tagged source
  `a16e909d092c54c9e31ee72e611dc253cbdf2cba`. The isolated clean checkout contains
  implementation `587cb4f` plus its build stamp, excluding concurrent runtime
  cache work in the shared checkout. All 14 display checks also passed on this
  exact build revision.
- Main image: 9,852,064 bytes; recovery: 379,008 bytes. Both fit their slots.
  Read-only bundle validation passed, and all five PCM byte sequences were
  found in the main image.
- Bundle: `/private/tmp/coffee-standby-sounds-release/artifact`.
  Release ID: `ca6fdf0232a63d52952e7e714f48c0ec8738af9133c63dee43a8a7f7f4bc7fdb`.
  Main SHA-256: `b7d165256e8c3911648afba767e8f402a3c5fe1659b9ecbd505b490e216c2f86`.
  Build command: `bash /private/tmp/coffee-standby-sounds-build.sh`, exit 0.
  Log: `/private/tmp/coffee-standby-sounds-build.log`. The build reused the pinned
  toolchain after recipe-digest and vendor-patch checks, staged a fresh version,
  and built recovery in a separate directory for the isolated source path.
- No upload, activation or device listening/performance check was performed.

## RAM and runtime audit on 2026-11-07

The resource change removes eager audio startup and releases the speaker task
and I2S channel after a monotonic 200 ms idle grace period. Driver output is
24 kHz with two 256-frame mono buffers; the mixer stack remains unchanged.
There are no new Coffee tasks or buffers and no audio work in control/UART
forwarding. Configuration is set once, and driver allocation occurs only for
an event. Active playback needs temporary task/DMA/driver RAM; the library's
binary semaphore remains allocated after first use. Failed initialization is
explicitly cleaned up rather than relying on the driver's ambiguous `playRaw`
return value.

The production display-loop witness covers idle startup without `begin`, lazy
start, unchanged five-cue order/configuration/volume, playback retention,
real-time tail grace including back-to-back overdue passes, one-time release,
restart for a later cue, and partial-start failure cleanup. All 21 display and
shot-storage tests passed. The additional internal-RAM suite had one stale
fixture compilation failure (`coffee_bookoo_timer_phase_observer_t` was not
included); it reproduced using unchanged `4be313d` source. It is not counted
as passing and was not modified by this package.

Before changing source, `tools/profile_runtime.py` captured a read-only baseline
on installed firmware `20261107121719`, runtime `0200000000a1-4412`, with the
machine off and no deliberately triggered audio. Over 5,328,952 us, all 29 tasks
were observed; `spk_task` was suspended with zero measured CPU delta. This
establishes that idle speaker CPU was already negligible, while its task was
retained. The baseline files are `.local/perf/sound-ram-before/{cpu,identity}.json`.
The public state response did not expose heap counters; no live heap recovery
is claimed.

The retained `20261107121719` main ELF passed the new `--elf` check: all five
arrays, totaling 38,280 bytes, are in flash rodata and match the rendered score.
Playback still requires physical acceptance for setup latency, sound quality,
underflow, transient/idle heap and largest-block behavior, and CPU/control
latency under matched active traffic. No deployment or reset was performed by
this audit.

Main and recovery compiled as `20261107132615`, tagged source
`446937e57e24ecac1f14bc32c26b2f3ce50b51a6` (implementation `821b5de`). The new
main ELF passed the same five-cue flash-placement and byte-identity check.
All 21 display and shot-storage checks also passed on this exact build revision.
Compared with the retained `20261107121719` ELF, `.dram0.data` stayed at 32,808
bytes and `.dram0.bss` stayed at 66,528 bytes. These linked section sizes cover
static RAM; they do not measure transient driver allocations or heap recovery.

The build command was `python3 tools/deploy_firmware.py --build-only --workspace
/private/tmp/coffee-average-release-549e36a`. Both compilations succeeded, but
concurrent source edits caused the final clean-source guard to reject packaging.
Packaging then succeeded with `tools/build_release_bundle.py finish` from an
isolated clean worktree at the exact stamped commit. All 105 staged native
source/header/CMake files and 33 frozen Python sources matched that worktree;
the finisher also verified the embedded release identity and both image versions.
The other session's source edits were preserved.

The bundle is `.local/deployments/20261107-132613-526853/artifact`; main is
9,851,936 bytes and recovery is 379,008 bytes. Both fit their slots. Read-only
`validate_bundle` and `load_bundle` checks passed, including component checksums,
bootstrap/OTA identity and OTA admission. Release ID:
`5f48a8859d9f661691dfce0f03c2d1c30a5f160e608bb439d1804cd9b764a07f`.
Main SHA-256:
`b052728b6b105a6ffac5ed6d2770a49f47e9f1fa53896e1780b03281c313cf38`.
The build log is `.local/deployments/20261107-132613-526853/build.log`.

## Steam extension on 2026-11-08

Added steam start (E5 → A5 → B5, 560 ms) and finish (B5 → A5 → E5,
700 ms) at the existing 80/255 volume. The two phrases add 15,120 bytes of
flash PCM. They use the existing speaker channel, DMA configuration, task and
idle-release path. Standby and steam history share one byte on the existing
display stack, replacing the previous two-byte standby observer; there is no
new buffer, task, allocation or recurring control/forwarding work.

All 21 display/shot-storage checks passed. The production display-loop witness
plays each steam cue once, including exits by button and pump, with shot
admission inactive. Production service checks cover silent startup in steam,
assumed-brew reset, unknown mode and stale/reconnect baselines. PCM regeneration
passed; all seven samples have zero endpoints and peaks below clipping.

Main and recovery built as `20261108092822`, tagged source
`1ef8ad19db227073f50a92762e1b2bfef46b8a24` (implementation `d2d1365`). The linked
main ELF passed the seven-cue byte-identity and flash-placement check: 53,400
sample bytes in flash rodata, zero sample RAM. Against the retained
`20261107193128` ELF, whose embedded version and release identity were checked,
`.dram0.data` stayed at 32,808 bytes and `.dram0.bss` at 66,528 bytes. No firmware
source changed between that baseline and the parent of this extension.

The original cache failed before compilation because required Git metadata and
the ESP-IDF setup script were missing. The intact cache
`/private/tmp/coffee-shot-crash-build-20261107` matched the pinned vendor revisions
and build-recipe digest. The standard `tools/deploy_firmware.py --build-only`
command compiled main there; its old recovery directory belonged to another
checkout, so recovery was compiled separately with the same source stamp using
`idf.py -C firmware/recovery -B <cache>/build-coffee-recovery-steam-20261108
-D SDKCONFIG=<cache>/recovery-sdkconfig build` (exit 0). The existing cache was
preserved. `tools/build_release_bundle.py finish` then succeeded (exit 0), checking
the release marker and both image versions. When reusing a cache, its recovery
directory's CMake source path must match the checkout; a separate build directory
avoids deleting an unrelated recovery build.

Bundle: `.local/deployments/20261108-092820-946982/artifact`. Main is 9,872,656
bytes and recovery is 379,504 bytes; both fit their slots. Read-only
`validate_bundle` and `load_bundle` passed component checksums, bootstrap/OTA
identity and OTA admission. Release ID:
`fc1c2dd8aa4e21a2639334d3c05d71c92f59c2be5e7a04d7e6058145e95311a6`.
Main SHA-256:
`2d38c0a1af462e42210b2bf0f94436d97bf454c9057c3413cada8fb7900ea458`.
Build logs are `build.log` and `recovery-build.log` alongside the artifact.
No upload, reset, machine actuation or physical audio/performance check was
performed. Playback heap and CPU costs retain the earlier device-check limits.
