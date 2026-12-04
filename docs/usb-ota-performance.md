# USB OTA device performance

The next performance target is download-mode flashing speed; see the
[USB OTA boot-mode speed plan](usb-ota-boot-speed-plan.md). The measurements
below establish an intermediate improvement, not acceptance of that target.

The retained changes reduced USB-to-SD time from **79.50 s to 54.03 s** and
recovery SD-to-flash time from **60.53 s to 46.84 s** on the CoreS3. A complete
warm update reached a healthy application in **165.24 s**, down from 201.59 s.
Automatic rollback also passed a deliberate startup-failure test.

These measurements extend the [USB OTA proof of concept](usb-ota-poc.md).
The alternating SD slots, one-time initial provisioning, startup health gate,
watchdog and automatic restore policy remain in place.

## Comparison and identity

Both primary runs used the same board, USB connection and SD card, with the
coffee machine off and UART forwarding idle. Each updated to its own image
after an initial installation, so both had a warm application release cache.
The comparison has one primary sample per version; it establishes the observed
phase reductions, without estimating tail latency.

| Identity | Instrumented baseline F | Retained optimization G |
|---|---|---|
| Build version, main and recovery | `20261023230747` | `20261023232600` |
| Compiled source | `db129707f23a6fb9ef2045bb8e5bee80a711ae3d` | `a41df4c29181cc646371249c556ab2a18ff0e9d6` |
| Release ID | `b2943861ba13388beb46180f0e1820c0bf7239149d3fe7f925c52ef637a9f7dd` | `bee670e9458f7ffa48ab355ca71ccabf7aae5843c142cae173ec5035ec475932` |
| Main image bytes | 9,751,392 | 9,751,424 |

Each build started from committed, clean sources and received a fresh timestamp
commit and immutable tag before compilation. An earlier instrumentation build
failed because generated MicroPython frozen content used an obsolete QSTR
list. Its timestamp was retained; regenerating that output and staging a fresh
identity produced F. No failed build was deployed.

## Device timings

| Interval | Baseline F/F | Optimized G/G | Reduction |
|---|---:|---:|---:|
| First USB payload to completed, synchronized SD image | 79.504 s | 54.032 s | 32.0% |
| Recovery `app_main` to mounted SD and loaded record | 0.690 s | 0.690 s | — |
| SD to programmed main, including erase and streaming SHA | 60.530 s | 46.839 s | 22.6% |
| SDK image validation and boot selection | 1.238 s | 1.231 s | — |
| Application startup to committed health, from native watchdog hook | 22.881 s | 23.348 s | — |
| Host update call to two healthy application samples | **201.590 s** | **165.236 s** | **18.0%** |

The startup timer begins after `MICROPY_BOARD_STARTUP`; recovery entry begins
at recovery `app_main`. Reset, bootloader and earlier board startup time are
included in the host total, but excluded from those native intervals. Native
phase times therefore do not sum to the host total. Host orchestration also
takes about 20 s across the upload and activation REPL sessions.

## Profile-guided changes

USB reception previously yielded for one RTOS tick whenever a native USB poll
still found no bytes. The baseline recorded 26,486 yields. The POC reader now
tries at most four consecutive empty polls before yielding, resetting that
count whenever bytes arrive. It still checks the deadline on each loop and
drains available bytes directly into the native receive buffer. Ordinary
`coffee_usb.readinto` keeps its earlier cadence. The optimized run recorded
574 yields, and bulk-read time fell from 57.932 s to 32.574 s. That timer
includes host waiting and does not represent CPU execution time.

Recovery now reads, hashes and programs 16-KiB sequential blocks instead of
2-KiB blocks. This reduces outer read/write calls from 4,762 to 596. The pinned
flash driver still splits writes at its 8-KiB limit. The larger static scratch
costs 14 KiB of recovery RAM and avoids adding stack frames or buffers to the
main storage task.

| Recovery operation | Baseline | Optimized |
|---|---:|---:|
| Erase main | 12.921 s | 12.897 s |
| Read SD | 19.702 s | 19.575 s |
| Streaming SHA | 0.383 s | 0.139 s |
| Program flash | 26.472 s | 13.487 s |
| Existing periodic yields | 1.013 s | 0.737 s |

Main SD writes still use 16-KiB blocks: `fwrite` took 17.886 s before and
17.971 s after. Final upload synchronization took 12.5 ms and 13.1 ms.
The storage-owner wait counter overlaps writing and hashing; it must not be
added to those times.

The completed candidate becomes installable only after its final sync and
durable metadata commit. Hashing remains in the transfer and flash passes;
there are no new image rereads, identity scans, per-block durability barriers
or Python payload bridge. The durable slot record and recovery transitions
are unchanged.

A separate host ACK batching experiment produced 54.097 s USB-to-SD versus
54.032 s with the retained parser. It was reverted because it showed no
measurable benefit. Its 163.625 s total is recorded as an experiment, rather
than substituted for the retained implementation's comparison above.

## Automatic rollback and final state

After a successful G update, the bench uploaded build `20261023205850` into
the other SD slot with the deliberate startup-failure flag. The existing native
failure hook prevented startup health confirmation. Recovery restored known-good
G automatically, without an operator reset or repeated activation.

The failed-startup case took **363.301 s** from the update call to healthy
restored G. Upload took 53.808 s; the restore pass took 47.050 s for SD to
programmed flash, followed by 1.233 s SDK validation/selection and 22.542 s
application health startup. The total includes the failed attempt and watchdog
wait. This run used the subsequently reverted host ACK parser; the installed
main/recovery images and autonomous restore path were unchanged.

Final state is `GOOD`, generation **49**, known-good **slot 1**, release G.
Slot 0's failed-candidate metadata is empty and the failure flag is cleared.
The recovery profile identifies generation 47 as the unconfirmed source before
`ROLLBACK` generation 48 and healthy `GOOD` generation 49. Host activation
receipts were reconciled through HTTP state; no unknown activation was replayed.

The final device check found no supervision error, 2,104 bytes of storage-task
stack free, 52,359 bytes of internal heap free and a 30,720-byte largest free
internal block. The machine's power switch remained off throughout.

## Verification and remaining limits

The native USB and recovery witnesses exercise production code, including
short reads, timeout accounting, one-pass copy/hash behavior, failed reads and
flash writes, and profile persistence. The final retained implementation passed
132 focused native, host, health, stack and legacy USB tests. The compiled main
ELF passed the existing
stack guard with a 2,384-byte conservative reserve, above the required 2,048.
Actual storage-task low-water marks ranged from 2,060 to 2,112 bytes during the
successful instrumented runs, so the main stack remains close to its reserve.
Idle CPU snapshots were captured with `tools/profile_runtime.py` for E, F and G;
they support workload identity, without a claim of reduced control-loop CPU use.

The pinned SDSPI path still transfers individual 512-byte sectors within its
multi-sector read operation. Recovery retains its 10-MHz setting. Larger
application reads did not reduce its approximately 19.6-s SD read time; a higher
clock needs a separate card/board experiment. Erase still costs about 12.9 s.
USB remains stop-and-wait at each 16-KiB SD block, and SD writes still take about
18 s. These are concrete remaining throughput limits.

The bench did not cut power during flashing or test active machine traffic.
Automatic startup rollback was exercised physically; interrupted-write behavior
continues to rely on the existing durable-state ordering and host fault
witnesses. Passive serial captures were empty, so no console trace is claimed
as evidence of watchdog timing.

Sanitized identities, receipts, phase counters, final health/resource state and
all bootstrap/experimental runs are in
measurements.json.
Raw samples and build logs remain under
`/private/tmp/coffee-usb-speed-20261023` on the bench host.
