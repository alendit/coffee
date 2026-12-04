# USB OTA at boot-mode flashing speed

Status: planned; no implementation or performance acceptance claimed.

USB-connected updates should approach the speed of flashing the same image
through the ESP32-S3 download-mode flasher. The previous OTA optimization is an
intermediate improvement, not the completion criterion. Preserve automatic
recovery while removing unnecessary transfer and storage passes.

## Evidence and target

The 29 October 2026 download-mode flash of build `20261029073707`, source
`af5eb55c928a3260a0bd4feb36eb4ce5b6c68d36`, reported:

| Component | Image bytes | Compressed bytes sent | Reported write interval |
| --- | ---: | ---: | ---: |
| Main | 9,911,216 | 5,656,722 | 32.6 s |
| Recovery | 377,984 | 211,327 | 1.2 s |

Both components subsequently passed the flasher's hash verification. Main
SHA-256 is `266e737527a50babdd09606869920af4c611de222784113e41813d8c453cf0b0`.
The original local log is `/private/tmp/coffee-worker-stacks-flash.log`; these
figures are transcribed here because temporary logs are not durable evidence.

The [23 October OTA measurements](usb-ota-performance.md) used a different,
9,751,424-byte image: 54.032 s USB-to-synchronized-SD, 46.839 s recovery
installation, and 165.236 s from the host update call to healthy application.
SD writing took about 18 s and the subsequent SD reading about 19.6 s.
The comparison suggests a roughly threefold installation gap, but is not a
matched-image benchmark. The flasher's reported write interval also excludes
its subsequent hash verification, connection setup, and application startup.

Use **35–40 seconds for main transfer, installation, and validation** as the
initial target for an image of this size and compressibility. Rebaseline that
target against a matched boot-mode run before implementation acceptance.
Measure total user-visible update time separately; do not hide recovery entry,
USB reconnection, health confirmation, or deferred persistence outside the total.

## 1. Establish a matched baseline

First resolve the controller's spontaneous resets being investigated separately.
A successful flash or a few healthy queries cannot establish reliable startup.
This plan does not authorize interrupting that investigation or deploying changes.

Extend the existing OTA profiling tools and evidence format rather than creating
a separate benchmark framework. Compare boot-mode flashing and USB OTA using the
same candidate image, board, cable, host, and SD card. Record source/build IDs,
image hashes, compression settings, bytes on the wire, flash configuration,
buffer sizes, and warm/cold release-cache conditions. Keep the machine off and
the UART workload identical. Every measured update must really write the image;
exclude no-op or cached-success shortcuts.

Record three intervals with explicit start/end events:

1. First payload byte to fully installed and validated main image. OTA includes
   every required candidate persistence barrier in this interval; report flasher
   verification separately from its built-in write timer, then include both.
2. Host update invocation to durable healthy confirmation, including entry into
   recovery/download mode, reconnects, and all orchestration. Report manual
   button time separately when the reference requires it.
3. Reset to the same application health criterion, with warm and cold extraction
   reported separately. Do not count boot-mode installation as rollback-tested
   simply because the application becomes reachable.

Measure receive/decompress/hash, SD write/sync/read, flash erase/program/validate,
and host waits. Mark overlapping timers; do not sum them as serial work. Capture
at least five successful warm runs per path and report median, maximum, failures,
and sample count. Measure cold startup separately without claiming a tail
distribution from a small sample.

## 2. Prove the expensive assumptions before redesigning

Run bounded device experiments in this order, using the same payload:

1. Compressed native USB reception and decompression to a discard/hash sink.
   Establish achievable wire throughput, CPU cost, output digest, and bounded
   memory use independently of SD and flash.
2. Native recovery reception that streams decompressed blocks into main flash.
   Compare with the existing flasher's compression and erase/program strategy.
   Test whether reusing established flasher mechanisms is smaller and faster
   than adding a new protocol. Never erase the executing main application.
3. Add durable candidate storage to that measured path and quantify its marginal
   cost. Test storing the compressed stream concurrently with flash installation,
   using bounded queues and backpressure, instead of completing an SD upload and
   then reading the entire candidate back before programming.

The preferred hypothesis is one native compressed stream into recovery, with
flash installation and required candidate persistence overlapping. It is not
an accepted architecture until timing and recovery experiments support it.
If storage still dominates, measure its driver/clock limits before tuning it.
Do not spend another optimization cycle on polling or ACK cadence unless the
profile identifies those waits as the limiting stage.

## 3. Preserve recovery authority

The current [USB OTA recovery contract](usb-ota-poc.md#transfer-and-recovery)
retains two SD slots and a durable known-good image. Keep that guarantee:

- Preserve the previous known-good image until the candidate is fully persisted,
  validated, and confirmed healthy. Do not copy running flash into a fresh backup
  on every update, or promote a candidate whose SD copy is still pending.
- Commit installation intent before the first destructive main-flash operation.
  A disconnect, reset, invalid stream, or timeout during installation must leave
  recovery able to restore the previous known-good image without the host.
- Validate exact image size, uncompressed digest, release identity, partition
  bounds, and SDK boot eligibility. Bound decompression output and reject corrupt,
  truncated, oversized, and trailing data according to an explicit format.
- Specify compressed-slot metadata and migration before changing the durable
  format. Recovery must still restore existing uncompressed known-good slots.
  Upgrade recovery compatibly before creating slots that require its new decoder.
- Define the state transition and power-loss outcome for each persistence barrier,
  including candidate sync, boot selection, health confirmation, and promotion.
  Reconcile uncertain activation by transaction identity; never blindly replay it.

Keep payload handling native with bounded buffers. Python may orchestrate entry
and inspect status, but must not copy each payload block or gate flash throughput.
Account for internal RAM, largest free block, actual compiled stack frames, and
the recovery partition size before accepting the implementation.

## 4. Implement and accept one complete path

Choose the smallest experiment that meets the speed target with the recovery
contract intact. Integrate it into existing update/status tooling, retain a
compatible fallback, and remove temporary instrumentation after collecting
reusable phase measurements. Leave Wi-Fi transport optimization for a separate
package; share an installation engine only where the measured design warrants it.

Use production-linked host tests for format bounds, state transitions, corruption,
and interrupted transfers. On the device, exercise USB disconnect during receive
and programming, failed candidate startup, and controlled power interruption at
the destructive-installation and promotion boundaries. Verify autonomous restore,
matching known-good identity, and healthy operation. Physical fault tests require
an explicitly arranged bench; host simulation alone is not physical acceptance.

Commit firmware and build-tool changes before staging each fresh build; main and
recovery artifacts must carry the same immutable build version. Preserve the
working recovery path until the replacement passes its failure cases.

Completion requires the matched main installation median to be within 25% of
boot-mode flashing, with approximately 40 s as the initial absolute budget for
the current image class. Report the maximum and every failure, not just the best
run. Target no more than 5 s of orchestration overhead beyond measured installation
and equivalent reset-to-health time; count all waits in the end-to-end result.
If either budget is missed, identify the measured remaining cost and keep the
performance goal open. Publish exact artifacts, phase timings, recovery outcomes,
and warm/cold totals in the repository evidence alongside the comparison.
