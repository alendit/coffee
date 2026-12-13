# Firmware updates over Wi-Fi and USB

The CoreS3 uses an SD-backed recovery installer. The main application remains a
large MicroPython image; a separate, small ESP-IDF application owns installation
and recovery. Provisioning this layout requires one USB flash. Subsequent
application releases travel over the authenticated controller connection.

## Wi-Fi uploads with dual-slot recovery

The normal deployment command builds only when firmware, browser, or build-tool
sources changed, then uploads, waits for the controller to install and confirm GOOD,
and verifies the running version and post-boot owner health. It reads the machine
plug through `hass-cli` before uploading, again before upload completion starts installation, and after the
attempt. Native modules load directly from embedded
image assets on every boot. Custom files under `/sd/modules` require an explicit
hotload that lasts until reboot; reflash restores the image module. No separate
module installation or image-to-SD copy
is needed. Settings, recipes, recordings and OTA recovery slots are preserved:

```sh
python3 tools/deploy_firmware.py --machine-off
```

It reads controller credentials from the private `.local/workspace.json`.
Install and authenticate `hass-cli` on the host. Set `machine_entity` in the
private `.local/firmware-deploy.json` to your Home Assistant machine plug, or
pass the entity with `--machine-entity`. `--machine-off` authorizes the operation.
The script requires the plug to report off and leaves its power state alone.
On the first run, `--workspace /path/to/pinned-build-cache` selects and remembers an
existing toolchain cache; otherwise it creates `.local/firmware-build`. A changed
bootstrap recipe requires a fresh workspace. Each compilation still stages a
new committed/tagged build identity. An unchanged verified bundle is reused,
including across documentation-only commits. To deploy a specific existing build:

```sh
python3 tools/deploy_firmware.py --machine-off --bundle /path/to/bundle
```

`--build-only` prepares a bundle without device I/O or a machine-off assertion.
The command prints phase milestones; build/upload detail and final receipts are
saved under `.local/deployments/`. The script saves preflight health/status,
activation observations, installed identity, final health/status, the health
verdict and timestamped plug checks. Exit 0 requires matching firmware/release
identity and GOOD authority, ready control/workspace/storage/shot storage,
connected network, healthy transport and no current owner errors. A confirmed
GOOD image with an unhealthy owner produces a failed deployment result and
retains the evidence. No separate manual checks or evidence extraction are needed.
This checks installation and runtime readiness; reproducing a shot crash requires
a separate shot workload.

The release build's telemetry stack gate also checks the main-phase publisher's
compiled call edges through pressure inversion/prediction, learning logarithms
and QR updates, learner history reset, and the preinfusion handoff. These paths
include the telemetry task frame and the existing port/IRQ reserves. Separate
1536-byte publisher and 128-byte history-reset frame budgets prevent bulk
snapshots or QR statistics from returning to the task stack. The gate rejects
the retained crashing `20261111163720` ELF (2096-byte publisher, 688-byte reset).
Controller snapshots use the telemetry owner's existing PSRAM allocation;
history invalidation retains the fitted statistics in place.
Thermal sample emission, pending-close flushing, and machine snapshot publication
are also checked as separate paths. Machine snapshot construction follows thermal
recording in its own non-inlined helper; both thermal emitters reuse one
recorder-owned event buffer in PSRAM, retaining the queue's copy-on-send behavior.

The first Brew frame formats its UTC timestamp inside the native display
refresh. The release check follows the linked calls into newlib and charges
their frames to the 4,096-byte display task. The ESP32-S3 port and interrupt
reserves leave 3,552 bytes. The pre-redesign image `20261212103124` used 3,536
bytes on this path and `20261212170300` used 3,888. Moving the canvas and OTA
snapshot into the display owner's existing PSRAM allocation and expanding the
graph in place brought the measured path to 2,496 bytes in the first corrected
ELF. With the new status corner, `20261213095552` uses 2,512 bytes, leaving
1,040 bytes after both reserves on this path. See
`stack-checks/check_telemetry_stack.log` for each build's numbers.

The retained panic from `20261212170300` was an invalid read at address
`0x10` in the I²C interrupt handler. The record identifies the null bus base
but cannot identify the writer. A passing stack check covers the selected
call path. Verify the first Brew frame, continued sensor updates and a
recorded stop on hardware before accepting a corrected release.

To repeat acceptance against an existing bundle without uploading, activating,
restarting or building, use:

```sh
python3 tools/deploy_firmware.py --machine-off --verify-only --bundle /path/to/bundle
```

Installation includes an 85-second quiet boot
interval to avoid HTTP traffic during recovery/startup (`--quiet-seconds` changes
it). Re-running after an unknown activation reconciles the recorded attempt;
it never sends that activation again. For older firmware that rejects upload
admission with HTTP 503 while the internal heap lacks an 8 KiB block, the command
can restart the controller once after verifying that no receive is active,
then retry upload. New receivers keep their buffer in PSRAM instead. The lower-level commands below remain
available for inspection and recovery.

For an old receiver that admits OTA but then starves Wi-Fi DMA, install the
PSRAM fix with the explicit one-time bootstrap:

```sh
python3 tools/deploy_firmware.py --machine-off --bundle /path/to/bundle --legacy-receiver-bootstrap
```

The script briefly reserves an 8 KiB internal task stack during native
admission so the old allocator selects its existing PSRAM path, then releases
the reservation before uploading normally. The task has a 15-second deadline;
the script records separate DMA and internal heap measurements and never repeats
an admission with an unknown outcome. New receivers allocate in PSRAM directly
and use the ordinary deployment command.

After the dual-slot authority is provisioned once over USB, the existing HTTP
OTA routes stream later images directly into the alternate POC slot. The HTTP
adapter returns the image SHA-256 as its dual-slot transaction ID; status also
reports the record generation and slot. Activation carries those expected
fields and the native storage owner rechecks them before selecting recovery.

Use the existing CLI with an explicit machine-off assertion for dual-slot
uploads and installation:

```sh
python3 tools/ota_update.py --update --machine-off \
  --bundle /path/to/new-bundle --url http://CONTROLLER:PORT \
  --token-file /path/to/private-token-file --observe-boot \
  --observation-report /path/to/new-observation.json
```

HTTP offsets advance only after received blocks are written, hashed and synced.
A short or interrupted request preserves those bytes for resume. The uploader
queries the saved offset and retries the remaining chunk bytes up to five times
after the initial attempt, including recovery from a lost response. Write, hash
or sync failures still fail the receive. Once upload verification finishes,
the controller starts installation automatically through its existing recovery
installer. There is no separate ready-to-install step or host activation request.
The CLI records installation intent before completing the upload and observes
the reboot, including when the completion response is lost. A reset during receive
leaves no installable candidate. A reset after the synced `READY` recovery record
is reconciled from its recorded image identity. When no dual-slot authority exists, the legacy HTTP updater
keeps its existing transaction-ID behavior; corrupt or unavailable authority
fails closed.

The live USB/HTTP receiver uses an 8 KiB PSRAM buffer between receive and SD
writes. Allocating it from internal DMA memory could leave only 43--67 bytes
for Wi-Fi after the native receive task started, stalling an otherwise healthy
connection. The broader internal-heap metric includes RTC RAM that Wi-Fi cannot
use and therefore hid this shortage. The pinned SD driver accepts PSRAM through
a sector-sized internal DMA bounce, preserving DMA memory for Wi-Fi and stacks.
The native network stream already uses PSRAM. Larger HTTP bodies are split into those chunks, with
unchanged per-request sync boundaries. Direct USB transfers use the block size
advertised by the device, including older 16 KiB receivers. Recovery has its own
16 KiB copy buffer; it does not share the running application's heap pressure.

### Observe activation and retain boot evidence

`--observe-boot` follows HTTP `--update` or `--activate` through candidate
confirmation or fallback. It also works with read-only `--status
--transaction-id <ID>` to reconcile an earlier activation without replaying it.
It matches the locally recorded intent's generation, slot, size, SHA-256 and
release identity, and requires two matching terminal samples. Exit status is
0 for the confirmed candidate, 1 for confirmed fallback, and 2 for inconclusive
observation. A failed status request alone does not establish a failed boot.

The default observation window is 900 seconds; `--observation-timeout` changes
the host window, and each status request uses at most 1.5 seconds or the
remaining budget. Other OTA waits now pass their remaining budget into the
HTTP request timeout. This does not change the native 150-second candidate
watchdog, which starts at application entry after recovery copying. Upload,
copying, candidate startup, and any fallback startup need separate timing.

Add `--capture-port /dev/cu.usbmodemXXXX` for passive console capture, armed
before HTTP activation and read continuously through HTTP waits. The report
distinguishes open/read failures from an open port that received no output.
Report and capture files are private, and existing paths are refused.

After a terminal result, a separate diagnostic budget (default 30 seconds,
`--diagnostic-timeout`) collects available retained panic evidence. Add
`--startup-namespace-exists` only after verifying that the device already has
the `coffee_startup` NVS namespace; opening an absent MicroPython NVS namespace
could create it. Missing or older evidence is reported explicitly. Unknown
workspace requests are reconciled by identity rather than resubmitted.

Firmware `20261027125600` adds startup checkpoints before the stable loader and
around candidate boot/main compilation, plus a retained watchdog-timeout
record. Trial generation, slot and release distinguish candidate evidence from
the restored application's timing. The timeout record uses the existing RTC
region and survives warm rollback, but not loss of power; NVS checkpoints
survive power loss. These records work with unchanged recovery and loader
code. Building the firmware does not deploy these native checkpoints.
See the timeout audit and acceptance evidence.

## USB updates with dual-slot recovery

With the espresso machine off and the CoreS3 connected over USB, run:

```sh
python3 tools/ota_usb_poc.py update /path/to/bundle \
  --port /dev/cu.usbmodemXXXX --machine-off
```

The native receiver stages the verified bundle in the inactive SD slot. The
updater records the activation intent and sends it once. Allow recovery and
application startup to finish, then verify the running release and its
`GOOD` status over HTTP:

```sh
python3 tools/deploy_firmware.py --machine-off --verify-only \
  --bundle /path/to/bundle
```

Use the verification command after a queued or unknown activation response.
Opening the USB REPL during startup can interrupt boot confirmation. The USB
updater also supports separate `upload`, `activate`, and `status` commands.
See the [native USB updater](usb-ota-poc.md#using-the-usb-updater) for status
and one-time provisioning of a fresh recovery layout.

## Build versions

Each build has a `yyyymmddhhmmss` version in Europe/Berlin local time. Commit
source changes first, then use `tools/build-firmware.sh` for a fresh workspace
or `tools/build_release_bundle.py stage` before compiling in an existing one.
Staging requires committed firmware, browser and build-tool sources and an empty
Git index. It commits the new `firmware/version.txt` and creates a matching Git
tag before compilation. Unrelated unstaged documentation stays untouched.

Main and recovery images and both release manifests carry that version.
Packaging checks the source commit/tag and the embedded image stamps. The
controller header shows `v<version>` between the title and status icons; the
browser header reads `Victoria monitor v<version>` from the running controller.

## Ownership and transaction

The running application stages uploads through the native SD storage owner.
HTTP handling streams bounded chunks and yields while native work completes.
It does not erase flash, write SD files directly, or stop the UART proxy.
Uploads have an explicit identity, declared length, and SHA-256 digest. A
disconnect or invalid image cannot select a new boot application.

Activation requires at least 30 seconds without UART input. Any activity during
activation preparation cancels that preparation. Installation interrupts the
software proxy, so the coffee machine must be off while installing firmware.

Before erasing the main slot, recovery verifies the complete incoming image and
a durable backup of the previous image on SD. Recovery remains the selected
boot application throughout copying. It selects the new main application only
after read-back validation succeeds. A power interruption during copying returns
to recovery, which can resume or restore from the verified SD files.

The pre-erase verifier reads each SD image once while checking its exact file
size, whole-file SHA-256, ESP segment bounds and checksum, optional appended
image hash, and embedded release identity. Candidate and backup still pass this
full verification before recovery records `MAIN_COPYING`; the SD-to-flash copy,
flash read-back verification, and journal/boot-selection order are unchanged.

Main activation hashes the active image as it copies it to the temporary SD
backup, then syncs and closes that file. Recording the backup reads the stored
copy once to verify its digest before the journal is updated. A same-transaction
retry reuses a backup only when candidate size and identity match, and verifies
the backup itself. Healthy candidate or rollback confirmation relies on the
running release identity, journal phase, and startup health gate; it does not
hash the backup again. Recovery still verifies the backup immediately before
using it to restore the main slot.

The new main application is pending verification. It confirms itself only after
the controller HTTP server, workspace worker, native transport, and data plane
have started successfully and remained healthy. A native startup deadline
resets an unconfirmed application even if Python fails to start. ESP-IDF then
rolls back to recovery, which restores the previous image. A missing or failed
SD card leaves recovery bootable and reports a recovery error; it cannot provide
an independent copy of firmware whose only backup was on that card.

## On-device progress

The native display shows an update overlay from queueing through upload,
verification, activation, and reboot. The transfer row uses the durable bytes
received by the storage owner. The overall bar is an estimate across later
verification, recovery installation, and boot; it is marked approximate and is
not a time estimate. An activation preparation error displays as a failure even
though the verified candidate remains staged.

Before restarting into recovery, the storage owner waits up to 600 ms for the
native display to present the “Installing firmware” handoff screen. Recovery
does not reset the LCD or turn off its backlight; it deasserts the LCD chip
select before mounting the SD card on the shared SPI bus. The screen relies on
the panel retaining that last frame while recovery checks and copies firmware.
Recovery does not update the display with byte progress or failure messages;
failures remain in the existing recovery diagnostics. This package verifies
that behavior in source only; it does not verify screen retention on hardware.

After the candidate boots, the overlay changes to “Checking installed firmware”
while the controller waits for five seconds of healthy startup before native
confirmation. Confirmation restores the normal display. A failed confirmation
transaction shows an error while the native boot-confirmation path remains
retryable.

## Application and source identity

Each application image embeds its credential-free Python sources and browser
assets with a release identity. Stable filesystem launchers select a directory
for that release, extracted atomically on first boot. Native firmware, Python
application, and browser assets therefore change together; rollback selects the
previous release directory. Extracted Python remains editable through the
workspace. Credentials and the canonical UART configuration remain outside
release directories and are never included in a public OTA image.

## Release cache retention

After native boot confirmation succeeds, the controller keeps the running
release and the exact `previous_release_id` recorded by the OTA journal. It
removes other lowercase 64-hex release directories from `/flash/releases`.
Cleanup never runs while an image is pending confirmation; it does not touch
configuration, secrets, user UI, or logs, and it creates no archive. Cleanup
outcome and any retry-on-next-boot state appear in the controller status.

For a confirmed main candidate, the controller verifies and persists the
current/predecessor marker before deleting older release directories. If
recovery restores the previous main image, cleanup reuses the last confirmed
marker only when its current ID matches the restored image. Missing history or
marker errors skip deletion safely. Partial deletions can be retried on the next
healthy startup; cleanup failure does not roll back a confirmed image.

## Flash layout

| Partition | Offset | Size | Purpose |
| --- | --- | --- | --- |
| nvs | `0x9000` | `0x6000` | Existing board settings |
| phy_init | `0xf000` | `0x1000` | Radio initialization |
| ota_0 | `0x10000` | `0xe00000` | Main application (14 MiB, including frozen Python and browser assets) |
| ota_1 | `0xe10000` | `0x100000` | Recovery installer |
| vfs | `0xf10000` | `0x4e000` | Writable configuration, display overrides and boot journals (312 KiB) |
| otadata | `0xf5e000` | `0x2000` | Boot selection and verification state |
| storage | `0xf60000` | `0x0a0000` | Preserved internal storage |

Recovery owns no machine commands. Application and recovery images must fit
their respective slots; bundle generation rejects oversized or mismatched
artifacts. The bootstrap bundle includes the partition table, both applications,
launchers, and personalized configuration. Ordinary OTA packages contain the
credential-free main application only and cannot change the partition layout or
recovery installer.

`tools/deploy-workspace.py --recovery-only` validates a release bundle and
prints a ROM write command targeting only the fixed `ota_1` recovery partition
at `0xe10000`. Add `--execute` to run that command. App-only ROM operations first
read and compare the device's partition table with the bundle. They require a
matching layout. Recovery-only installation does not write main,
boot-selection metadata, NVS, or the configuration filesystem; the existing main remains
selected and the board resets after the write. This replaces the recovery slot
in place, so an interrupted write may require restoring the full USB bootstrap.

### Migrating the previous layout

Partition changes require USB ROM flashing. Keep the machine off. A normal app
OTA does not migrate partitions. Start with a full flash backup while the ROM
loader has stopped the application, so the filesystem and NVS are quiescent:

```sh
.venv/bin/esptool --chip esp32s3 --port PORT --before no-reset --after no-reset \
  read-flash 0x0 0x1000000 /private/tmp/coffee-before-relayout.bin
python3 -m tools.migrate_flash_layout NEW_BUNDLE \
  --flash-backup /private/tmp/coffee-before-relayout.bin \
  --workspace PINNED_BUILD_WORKSPACE --output PRIVATE_MIGRATION_BUNDLE
python3 tools/deploy-workspace.py PRIVATE_MIGRATION_BUNDLE --port PORT --execute
```

The migration tool runs offline. It uses the pinned LittleFS implementation to
copy all `/flash` files except the retired `releases` and `browser` caches into
the smaller image, remounts it, and checks the copied bytes. It fails if the
configuration does not fit. The original full backup remains unchanged and
contains credentials; keep it private for recovery. The migration bundle keeps
NVS settings and PHY initialization and stops before the unchanged `storage`
partition at `0xf60000`. SD recordings and recipes remain on the card.

The previous `coffee_usb_poc/slots` NVS key identifies the old installed image.
Preparation marks only that key's entries erased, preserving other NVS bytes,
and initializes the SDK boot selection as VALID main for the USB installation.
After boot and identity/health verification, re-provision the SD OTA owner:

```sh
python3 tools/ota_usb_poc.py provision NEW_BUNDLE --port PORT --machine-off
```

This writes the running image to SD slot 0 and establishes the new known-good
record. Retain the complete original flash backup until migration, configuration
readback and a subsequent OTA cycle have been verified. Recovery after migration
uses the newly provisioned SD image. The original full flash backup is the path
back to the previous partition layout.

## Acceptance

Repository checks cover bounded transfers, authentication, declared size and
digest validation, interrupted staging/copying, health confirmation, restoration,
and coherent release selection. Both applications must compile against the
pinned toolchain. Physical acceptance requires a bootstrap flash, a successful
network update, and a deliberately unconfirmed update that returns to the prior
working release. Until those hardware checks pass, OTA is implemented but not
accepted on the physical board.

### Hardware status, 2026-10-15

The main firmware stack fix passed a physical invalid-upload check: a 1 KiB
image failed SHA-256 validation without restarting the runtime. A complete
8,907,632-byte main image was subsequently staged and verified on SD.

Activation did not return to a confirmed application within 660 seconds. A ROM
flash read showed the expected main and recovery hashes, with recovery selected
and marked valid. This establishes that recovery started; it does not establish
that installation or rollback completed. The flash dump is retained privately.

Recovery now has an 8 KiB task stack, shared image scratch, bounded USB console
output, explicit CoreS3 SD power initialization, LCD chip-select deassertion
before mounting the shared SPI bus, and cooperative image scans. The corrected
recovery image was installed at `0xaa0000` while preserving main, boot metadata,
and the SD transaction. It still did not return to the application within a
900-second observation window, and its USB console did not enumerate.

The board was subsequently recovered through its built-in USB ROM downloader.
A complete personalized bootstrap containing the corrected recovery application
was flashed and hash-verified, preserving internal storage and the SD card.
The main application reconnected at its LAN address; authenticated HTTP state
and MCP code execution responded, both UARTs were running, and SD storage was
ready with zero storage or display errors. The dashboard connected successfully.
The screen was asleep and UART counters were zero with the coffee machine off.

This USB restoration does not explain the failed recovery handoff or establish
OTA acceptance. Some MCP requests reported inconsistent runtime identities
during reconnect; subsequent discovery, state, and a bounded uptime execution
agreed on the restored runtime. Successful OTA, deliberate rollback, physical
graph review, and investigation of the recovery handoff remain outstanding.

### Hardware status, 2026-10-16

The FAT journal overwrite defect was corrected in `04ecd72`: journal updates
write and verify the inactive slot without renaming over an existing file.
Staging resume was corrected in `ff00105`: the host reconciles matching durable
uploads before writing, and recovered completed candidates report their full
received size. The host suite passed 104 tests before hardware activation.

A subsequent 8,908,240-byte candidate staged successfully, but activation again
did not return within 900 seconds. A USB ROM read of persistent recovery
diagnostics now establishes that recovery reached `transaction-step-result`
and stopped with `transaction step failed (3)`, meaning candidate validation
failed. The saved stack minimum was 5,060 bytes. This attempt therefore stopped
at an explicit recovery error; the precise failed validation check remains
unknown. Saved `errno=17` alone does not identify that check. Recovery was
selected and valid in boot metadata. NVS and boot metadata snapshots are
retained privately.

At the user's request, further testing was stopped. The previously running main
image (SHA-256 `f845f94b458b4f35dd0016af549e62aad64cb86f0eba165d97d367633c7928a9`)
was restored through USB, and boot metadata was changed to select the valid
main slot. Both writes passed esptool hash verification; the dashboard returned
HTTP 200. NVS settings, filesystems, recovery firmware, and SD evidence were
preserved. No further OTA activation or rollback test was performed.

Successful physical OTA and deliberate rollback remain unaccepted. The next
investigation should distinguish the recovery candidate's size, digest, image
format, and release-identity validation failures before another activation.

### Recovery diagnosis, 2026-10-16

The candidate validation failure was reproduced against the exact staged image.
The linked main image contains the scanner's bare `COFFEE_RELEASE_ID:` literal
at byte 585,332, before the actual identity at byte 760,632. The scanner rejected
the bare literal immediately. Commit `617d922` skips malformed matches and adds
a regression test with linked literals preceding the actual identity. The old
scanner rejects the real image; the corrected scanner returns its expected
release ID. Recovery also persists the failed validation stage in its error.

With that recovery image installed, the saved transaction reached main selection
(journal phase 5), and the application returned online. It then missed its boot
health deadline and entered restoration (phase 9). The health predicate required
workspace state `running`, while the actual workspace worker reports `ready`.
Queue inspection contention also replaced worker readiness with `busy`.
Commit `94d1143` uses actual readiness and reports inspection contention
separately, preserving nonblocking status reads. An integration test exercises
the real worker initialization and status lock contention; 105 host tests pass.
The corrected baseline was installed through USB with settings and SD retained.
Its application, UARTs, storage, and workspace returned healthy. Physical
acceptance subsequently completed as recorded below.

### Physical acceptance, 2026-10-16

With the machine off, transaction `43f60ea2…` installed the corrected baseline
and confirmed at journal phase 6, generation 26. Transaction `6ad0f180…` then
installed an intentionally failing candidate. Its startup exception triggered
recovery, which restored baseline release `47970b02…`; the restored application
confirmed rollback at phase 10, generation 36. UARTs, SD storage and supervision
were healthy after both tests. Recovery and settings stayed intact.

The first versioned build, `20261016094542`, was committed and tagged at
`128b04589c71b819bb5a3cf87cb6ea84e66994d9` before compilation. Its main and recovery
artifacts contain the stamp. Transaction `bf84a4a5…` installed the main image
over OTA and confirmed at phase 6, generation 43. The running controller API,
MCP code execution and browser header all report the same version. The existing
recovery application was retained during this application-only OTA update.
Host verification passed 107 Python tests and both JavaScript test suites.
Compact transaction and layout evidence is in
`evidence/OTA/20261016-acceptance/summary.json`.

The steam UI build `20261016232029` subsequently confirmed at phase 6,
generation 78. Native screenshots validated brew, steam entry and return to
brew: steam selects the 140 C display target, removes the reading offset,
rescales the graph and shows the small steam icon. The user accepted this UI
validation. The deployment also verifies the permanent startup bindings for
display capture. Evidence and the scope of the manual checks are in
the steam UI validation record.

### Upload throughput follow-up

The original 16 KiB HTTP batch was split into sixteen serial 1 KiB native jobs,
each flushed and awaited independently. On-board instrumentation during a real
upload measured 1,616 job waits totaling 162.93 seconds (100.8 ms per KiB).
The corresponding 1,408 requested 10 ms sleeps took 141.10 seconds in total.
These are observed application scheduling delays, not measurements of raw SD
or Wi-Fi throughput. Temporary timing wrappers were removed after measurement.

A runtime-only zero-delay cooperative polling experiment reduced the measured
job wait to about 37 ms per KiB. It was discarded on reboot; the shipped polling
policy remains unchanged. Upload body timeouts were reconciled against exact
transaction offsets and resumed; activation was issued once per transaction.

Version `20261016130746` streamed HTTP bodies of up to 1 MiB through 16 KiB native jobs.
The Python reader never allocates the entire request body. A disconnected
request can leave complete native batches on SD; resume from the exact durable
status offset, rather than replaying the original request offset. Each batch
gets its own read and storage acknowledgement timeout.
A single static 16 KiB buffer stays reserved until that job has written and
synchronized its bytes. Queue entries contain small descriptors, with a compile
time size limit of 256 bytes. The storage owner releases the buffer before
publishing completion, including every failure path. Acknowledged offsets only
advance after `fflush` and `fsync` both succeed. The UART owner remains separate
and receives no upload work.

OTA status exposes `max_chunk_bytes`, `write_batches`, `write_total_us`, and
`write_max_us`. The uploader prints transfer duration and throughput before
requesting final image verification, so transfer and verification costs can be
measured separately. Pass `--batch-bytes 65536` to `tools/ota_update.py --upload`
when a slower link times out on the default 1 MiB requests. This changes the
request size while retaining durable offset acknowledgements and exact
transaction reconciliation. Host witnesses exercise production submit/consume code,
including caller-buffer mutation, overlapping submissions, enqueue failure,
short writes, synchronization failure and immediate reuse after completion.
The host request timeout is 90 seconds: a 1 MiB HTTP request includes all of
its durable SD acknowledgements, and measured requests took up to 26 seconds.

The main image uses a 32 KiB TCP receive window with a 24-packet receive
mailbox (window/MSS + 2, rounded up), replacing the 5,760-byte window and
six-packet mailbox. This lets TCP absorb a full storage batch while SD work
completes; that version serialized uploads through a 16 KiB native buffer.
The increased window permits more queued network data per active socket.
Wi-Fi/lwIP allocations prefer PSRAM, preserving internal RAM for native stacks,
DMA and other allocations with internal-memory requirements. Data-plane health
reports the IDF reset reason plus internal heap free bytes, minimum free bytes
and largest free block. The first receive-window trial without this PSRAM policy
panicked with internal heap minimum near 1.5 KiB despite ample external RAM;
that configuration is not a deployable result.

Version `20261016130746` (tagged source commit `822fd87`) passed a full
8,915,248-byte upload in 179.91 seconds (48.4 KiB/s), followed by 46.81 seconds
of staged-image verification and status checks. Its SHA-256 matched the bundle.
The same runtime remained alive throughout; internal heap minimum was 29,447
bytes, with no storage, display, supervision or UART errors reported. The
machine was off, so this does not measure forwarding latency under live traffic.
The firmware was installed by USB; these upload tests did not activate or
reboot it. Recovery rollback acceptance remains the earlier, separate result.

This improves the reported 30-minute transfer by about ten times, but does not
establish a hardware throughput limit. Native writes and synchronization consumed
40.78 seconds across 545 batches. A subsequent 1 MiB profile measured 5.20 seconds
inside the receive call and 9.17 seconds submitting and awaiting native jobs;
4.73 seconds of the latter were native writes and synchronization. These times
include scheduling and network waits, not just Python execution. The upload
serializes receive, write, sync and acknowledgement for every 16 KiB.
Zero-delay cooperative polling increased that probe's total duration from
14.53 to 33.60 seconds, so it was discarded. A following probe combined
zero-delay polling with disabled Wi-Fi power saving; its 30.00-second result
does not isolate the effect of power saving. All timing wrappers, polling and
power settings were restored before completing another checksum-verified image.

The replacement separates receiving from storage through two 64 KiB PSRAM
buffers. Each 1 MiB request is one native job and one synchronization, while
MicroPython retains authentication, admission and progress control. Interrupted
bodies fail the transaction; start a new transaction rather than reconstructing
partial progress. Final verification reads the stored image in 64 KiB blocks.
The stable interfaces and reuse research are in [networking.md](networking.md).
Host tests exercise the production TCP receiver and storage consumer. Version
`20261016141040` installed and confirmed through OTA, then checksum-verified two
complete uploads without resetting. The observed 32.9–36.3 KiB/s is constrained
by a lossy -83 dBm link; receive-only tests were equally slow. It does not yet
prove a speed improvement. See the networking document for measurements and
the stronger-link follow-up. Espressif's
[ESP32-S3 throughput measurements](https://docs.espressif.com/projects/esp-idf/en/v5.5.4/esp32s3/api-guides/wifi.html#esp32-s3-wi-fi-throughput)
include 20 Mbit/s TCP receive in its lab, but exclude this application's SD
durability and verification work and are not an OTA performance guarantee.
Compact evidence is in `evidence/OTA/20261016-upload-speed/summary.json`.
