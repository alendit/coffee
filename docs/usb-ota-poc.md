# Native USB OTA proof of concept

For subsequent profile-guided USB and recovery speed improvements, see
[USB OTA device performance](usb-ota-performance.md). The measurements below
describe the original accepted prototype.

Physical acceptance passed on a CoreS3 on 23 October 2026. Both main and
recovery are build **20261023220240**, source commit
`1c86442729d3169caeb6f0221a24cc8e7e894754`, immutable version tag
`20261023220240`. The coffee machine stayed off throughout. Existing WiFi and
legacy USB optimization work was paused for this prototype.

The final successful update took **215.33 s** from the host update call to two
healthy application observations. A deliberate startup failure then restored
that known-good firmware automatically in **435.73 s**, without an operator
reset or a repeated activation. The measured records and image digests are in
acceptance.json.

## Transfer and recovery

Two fixed SD images, `/sd/coffee-ota/slot0.bin` and `slot1.bin`, alternate roles.
Initial healthy build `20261023205850` was provisioned into slot 0 once. Normal
updates never copy running flash into a new backup.

The host enters the USB REPL for orchestration, then invokes the native receiver
once. C reads binary USB data into a bounded 16 KiB buffer. The existing native
storage worker writes sequential 16 KiB blocks and updates SHA-256 while
consuming them. Python does not move payload blocks through loopback TCP.
Acknowledgements mean the buffer has been consumed; they are not durability
barriers. After the complete image, one `fflush`/`fsync`, close and digest
comparison precede the durable `READY` record.

The authoritative state is a 292-byte CRC-protected NVS record with slot sizes,
digests, release IDs, generation, known-good slot and installation state. ESP-IDF
boot selection and rollback state remain authoritative for booting. Separate
small timing diagnostics support this bench experiment.

| State | Meaning and next action |
|---|---|
| `GOOD` | One slot matches the application that passed startup health. Begin upload into the other slot, invalidating its old authority before truncating its file. |
| `READY` | The candidate is complete and synchronized. Select recovery and reboot. |
| `PENDING` | Recovery committed this before erasing main. Install the candidate, then boot it unconfirmed. A later recovery entry restores known-good. |
| `ROLLBACK` | Restore known-good; retain this state across failed restore attempts. Healthy restored main clears the failed candidate and returns to `GOOD`. |

When this authority is present, the authenticated `/v1/ota/uploads`, chunk,
complete, status and activate routes use the same alternate-slot writer and
recovery record. The HTTP begin requires `machine_off: true`; status returns the
image SHA-256 transaction ID, candidate slot and current generation. Activation
supplies the expected generation and image tuple, which the storage owner checks
again before selecting recovery. Each complete HTTP request is synchronized
before its durable offset is acknowledged. USB's 16 KiB consumption ACK cadence
and final-only sync stay unchanged. With no POC record, the existing legacy HTTP
path remains available; corrupt POC authority fails closed.

Recovery reads SD, hashes and programs main in one pass using its existing
2 KiB scratch buffer. It performs no project-level whole-image flash reread or
embedded release-identity scan. `esp_ota_set_boot_partition` retains the SDK's
image validation before selection; it is the single explicit SDK validation at
that boundary. Main compares its compiled release ID during confirmation.

The existing application health gate requires ready workspace, server, transport
and storage, followed by five stable seconds. Successful confirmation promotes
the candidate slot and marks the SDK image valid. The existing native pending
image watchdog restarts an unconfirmed image after its configured 150 s deadline.
Recovery itself remains available while main is erased or incomplete. Invalid
metadata fails closed rather than inventing a known-good image.

## Final device measurements

The successful case updated known-good B in slot 1 to final build E in slot 0.
The next case uploaded A into slot 1 with the deliberate startup-failure flag;
the native hook held it before Python application startup. Recovery restored E
from slot 0. These are separate single observations on the same device and SD.

| Measured interval | Successful update | Failed startup and automatic restore |
|---|---:|---:|
| First USB payload to completed, synchronized SD image | 79.709 s | 80.882 s |
| SD write and SHA time within that upload | 17.794 s | 18.077 s |
| Final upload sync within that upload | 0.0118 s | 0.0112 s |
| Recovery `app_main` entry to mounted SD and loaded slot record | 0.680 s | 0.670 s, restore pass |
| SD to programmed main, including erase and streaming SHA | 60.531 s | 60.549 s, restore pass |
| SDK main image validation and boot selection | 1.235 s | 1.235 s, restore pass |
| Application startup to committed health, from native watchdog hook | 37.675 s | 21.523 s, restored E with cached files |
| Host update call to healthy application | **215.327 s** | **435.729 s** |

The startup timer starts after `MICROPY_BOARD_STARTUP`, immediately before the
watchdog and deliberate-failure hook, rather than at the first boot instruction.
Recovery entry timing starts at recovery `app_main`; it excludes reset and
bootloader time. Component intervals therefore do not sum to total elapsed
time. Total includes approximately 20 s of host REPL orchestration, platform
startup gaps and HTTP observation latency. Health acceptance uses two consecutive
matching `GOOD` observations about a second apart. The recovery diagnostics keep
the last copy, so the failure column does not retain the first candidate copy's
individual duration.

Success advanced durable generation 17 (`READY`) to 19 (`GOOD`), promoted slot 0
and preserved B in slot 1. The deliberate failure advanced generation 21
(`READY`) to 24 (`GOOD`), retained E in slot 0 and cleared slot 1's authority.
Both final observations matched E's release ID and had no supervision error.

## Corrections found through use

An earlier candidate exhausted the 3.9 MiB application filesystem during release
extraction. Automatic recovery restored B. The prototype now connects the
existing post-confirmation release-cache retention to the new slot authority:
only matching `GOOD` metadata permits pruning, retaining both valid slot caches
or just current when the alternate is empty. Before testing the correction,
74 stale cache files (1,800,072 bytes) were backed up off-device with per-file
SHA-256 and synchronized before removal; the running B cache was preserved.
Final success and restored E both reported cache cleanup complete.

Live startup also exposed insufficient storage stack reserve. Moving temporary
POC NVS loading into a separate returning native helper recovered headroom
without increasing the stack allocation. Final measured minimum free storage
stack was **2,068 B** on both cases, against the required 2,048 B. After restore,
internal heap free/minimum/largest block were 52,659 / 43,599 / 30,720 B. These
measurements cover this idle, machine-off workload; the stack margin above the
required reserve is only 20 B. The compiled guard passed with 2,400 B static
headroom under its explicit filesystem/NVS allowances.

## Using the USB updater

Install a matching prototype main/recovery pair through the existing bootstrap
procedure first. On a confirmed healthy main, provision its exact bundle once:

```sh
python3 tools/ota_usb_poc.py provision /path/to/matching-bundle \
  --port /dev/cu.usbmodem2101 --machine-off --state-dir /path/to/host-state
```

This bench is already provisioned. For subsequent updates:

```sh
python3 tools/ota_usb_poc.py update /path/to/new-bundle \
  --port /dev/cu.usbmodem2101 --machine-off --state-dir /path/to/host-state
```

Verify the coffee machine is off before using `--machine-off`; the flag is an
explicit assertion, not a power switch. `upload` and `activate` are available
separately. Activation records host intent before sending its command. A queued
or unknown activation response must be reconciled, never blindly repeated.
While a candidate is booting, observe the existing HTTP state endpoint; entering
the USB REPL can interrupt startup health:

```sh
python3 tools/ota_usb_poc.py status --port /dev/cu.usbmodem2101 \
  --url http://CONTROLLER:PORT --token-file /path/to/private-token-file \
  --state-dir /path/to/host-state
```

A later matching `GOOD` generation reconciles the host intent, whether candidate
promotion or automatic restoration succeeded. The diagnostic
`--fail-startup` option deliberately prevents candidate startup for the watchdog
recovery test; use it only when testing recovery.

For repeatable measurements, use the retained bench probe instead of collecting
the phase fields manually:

```sh
python3 tools/profile_usb_ota_poc.py --bundle /path/to/new-bundle \
  --port /dev/cu.usbmodem2101 --expected-release NEW_RELEASE_ID \
  --output /path/to/fresh-results --state-dir /path/to/host-state --machine-off
```

Use the same host-state directory across runs. The output directory must be new.
For a deliberate failure, add `--fail-startup`, supply the test candidate bundle,
and set `--expected-release` to the current known-good release that must return.
The probe performs one update, observes two newer healthy `GOOD` samples, and
records the separate phase timings. It stops early on an unexpected successful
restoration and never retries an uncertain activation. Physical runs here used
its private precursor; the retained command has separate host validation.

## Verification and limits

The final pre-build suite passed 82 focused host tests, including native compiled
state/ownership witnesses, USB orchestration, cache retention, startup diagnostics
and the storage stack guard. Main and recovery were built from committed clean
source after a fresh `tools/build_release_bundle.py stage`; the compiled guard
passed on that exact ELF. Both final physical acceptance cases passed. Unrelated
working-tree changes were preserved.

After retaining the host profiler, the combined focused suite passed 92 tests.
Its CLI help, read-only preflight against the final healthy device and summary
rendering against the captured successful run also passed. No additional flash
was needed for these host-only changes.

This is a bounded prototype: a single 16 KiB stop-and-wait receive buffer, no
partial-upload resume, existing 10 MHz SD SPI configuration, existing 2 KiB
recovery writes, existing Python application extraction, and SDK boot validation.
Measured USB throughput is about 0.12 MB/s; this does not establish maximum USB
or SD throughput. No WiFi speed claim is made. Legacy/WiFi and other conflicting
writers are fenced once the prototype owns the slots.

Physical power-cut acceptance and corrupt/missing known-good SD media are not
covered by these runs. Host fault witnesses cover interrupted state transitions;
actual deliberate startup failure proves the watchdog-to-recovery-to-known-good
path. Recovery cannot manufacture an image when SD or authoritative metadata is
lost. There is no latency distribution or active coffee-machine workload claim.

Private bench artifacts are under `/private/tmp/coffee-usb-poc-20261023/`;
the final bundle is under
`/private/tmp/coffee-bookoo-native-build-20261021/artifact-usb-poc-20261023220240`.
