# BOOKOO scale integration

The controller reads live weight and flow from a compatible BOOKOO Themis Ultra, records scale samples with each shot, and synchronizes the scale timer with normal brewing.

Start Bluetooth from the dashboard, scan, and select your scale. With an empty cup, use manual tare and compare the reported grams with the scale display. The firmware keeps machine brew time and cup time separate. See the [scale workspace API](scale-workspace-api.md).

## Protocol and source authority

Use the [manufacturer's Ultra protocol](https://github.com/BooKooCode/OpenSource/blob/main/bookoo_ultra_scale/protocols.md)
(September 18, 2026 revision, checked October 21) as the contract. The
[GaggiMate BOOKOO implementation](https://github.com/gaggimate/esp-arduino-ble-scales/blob/4e214ca7f34691a149b30ec6dd90b185af36f44b/src/scales/bookoo.cpp)
is useful implementation evidence, rather than the authority for every field.
In particular, that implementation reverses the protocol's display-unit codes
and uses tare-plus-start-timer. Neither behavior should be copied here.

| Item | Contract |
| --- | --- |
| Service | `0x0FFE` |
| Weight notifications | `0xFF11` |
| Commands | `0xFF12` |
| Weight frame | 20 bytes, header `03 0B`, final byte XOR of preceding bytes |
| Scale timer | Bytes 2–4, unsigned big-endian milliseconds; can reset independently |
| Weight | ASCII sign at byte 6; unsigned magnitude at 7–9, grams × 100 |
| Reported flow | ASCII sign at byte 10; unsigned magnitude at 11–12, g/s × 100 |
| Display unit | Byte 5: 1 = grams, 2 = ounces; transmitted weight remains grams |
| Battery | Byte 13, percent |
| Other fields | Standby at 14–15 (minutes × 10), buzzer at 16, smoothing at 17; retain byte 18 without interpreting it |
| Plain tare | `03 0A 01 00 00 08` |
| Timer reset | `03 0A 06 00 00 0F` |
| Timer start | `03 0A 04 00 00 0D` |
| Timer stop | `03 0A 05 00 00 0C` |
| Keep awake | Command `0x25`, firmware 4.0.1+; resets countdown without changing the configured shutdown duration |

Validate framing, header, length, XOR, signs and admitted ranges before publishing
a measurement. Decode a whole packet into one coherent snapshot: weight, flow,
timer and battery must refer to the same notification. Preserve unknown packet
types and raw bytes in bench fixtures. The manufacturer defines a complete
20-byte measurement notification; reject other lengths rather than inventing
stream reassembly. Never treat unrecognized notifications as zero weight.

Plain tare can be unavailable in automatic running/done modes and while charging.
A successful GATT write confirms transport, not that the scale zeroed; observe
subsequent measurements and report uncertainty. A subsequent zero cannot prove
the command caused it when the scale was already zero. Do not retry a tare with
an unknown outcome. Do not send calibration, mode, timer or persistent-settings
commands during discovery. Keep-awake support is gated by the user-reported
firmware until device-version discovery is established. Do not copy GaggiMate's
settings-changing fallback for older firmware.

For a scale connection ready before shot start, the Bluetooth owner sends one
plain tare followed by timer reset once the shot passes cleaning qualification.
This happens during preinfusion when enabled. For a native
shot, the Brew release resolves the gesture and the confirmed pump start
qualifies the timer. Timer commands wait for the matching pump owner to
publish the recipe's preinfusion phase.
It sends timer start only at the normal machine brew phase: at shot start when
preinfusion is disabled, and at the committed end of bloom when enabled. The
reset ATT completion gates the start write; no-preinfusion reset and start are
queued in the same service cycle. For a stock shot, reset and any otherwise-ready
start wait until Brew is released or the one-second cleaning window expires.
If the machine ends before qualification or the recorder classifies the cycle
as cleaning, the timer remains idle. A qualified shot that ends before normal
brew sends no start. Once start may have reached the scale, timer stop is sent
at machine end, before scale-tail recording finishes. Timer commands do not
tare weight or change settings or mode. They are effective only when the scale
is already in timing or ratio mode. Never send them during discovery.

The phase event is accepted only for the currently ready connection and is
bound to its selected address, connection generation, shot ID and lifecycle
epoch. A late startup or midshot connection, reconnect, stale event or changed
device does not replay reset/start or redirect the stop. Timer writes are
serialized with tare and diagnostic GATT operations. The `brew_timer` status
separates reset/start/stop ATT transport completion from physical confirmation;
the physical effect remains unconfirmed because the protocol has no timer
acknowledgement. An uncertain write is not retried.

## Firmware boundaries

The native scale owner exposes acquisition and manual tare through the
[scale workspace area](scale-workspace-api.md). Production-linked host witnesses
cover decoding, discovery/subscription, startup expiry, reconnect scheduling,
sample invalidation and tare disposition. Firmware compilation and target
admission are separate gates. Recording now includes native scale data and
derived timing, with browser connection controls and shot traces.

Reserve the existing ESP-IDF NimBLE host exclusively for native Coffee scale
acquisition. Coffee builds disable MicroPython's Bluetooth bindings; there are
no in-tree consumers requiring them. The current build pins ESP-IDF 5.5.4;
UIFlow's MicroPython adapter otherwise installs global host callbacks and owns
the lifecycle. Do not add a second host implementation. The
[ESP-IDF NimBLE lifecycle documentation](https://docs.espressif.com/projects/esp-idf/en/v5.5.4/esp32s3/api-reference/bluetooth/nimble/index.html)
describes the underlying lifecycle. Check the final generated build config:
one connection, central/observer roles, an explicit 6,144-byte host task stack
and external host allocation. Controller allocations still consume internal
RAM. The current capacity trial uses two controller activities while retaining
one NimBLE connection. ESP-IDF counts connection, scan, sync and advertising
activities toward this limit. The accepted one-activity artifact started BLE
and found the selected device but then reported HCI status `0x207` at connection
initiation. The application already waits for scan completion; the new setting
is a controller-capacity hypothesis, not proof of the failure's cause. Target
retest remains pending.

BLE starts disabled at boot during implementation and hardware admission.
An explicit start returns promptly; a native owner performs initialization and
publishes its stage, errors and resource observations. Check initialization and
task-creation results. A startup timeout or uncertain cleanup leaves BLE
unavailable until a controlled reboot. Do not automatically reset the machine,
retry initialization, or expose a live stop/restart loop: the pinned SDK's stop
path can wait indefinitely, and some rollback results are unchecked. Reconnect
the selected scale using the running host after an ordinary disconnect.

Native code owns scanning, connection, GATT discovery/subscription, packet
decoding, signal filtering, first-liquid detection and event construction. BLE
callbacks copy into bounded buffers and wake consumers; they do not write SQLite,
call Python or wait for its GIL. Keep UART forwarding independent of BLE work.
Python owns configuration and workspace presentation. Expose live snapshot,
connection health, device selection and manual tare through a discoverable scale
workspace area shared by the browser and agent clients.

Remember one selected device and reconnect with bounded backoff. Discover service,
characteristics and the correct CCCD rather than assuming handle numbers. Do not
silently choose a different nearby scale. Verify address stability across power
cycles before choosing the persisted identifier: the Mac's CoreBluetooth UUID is
host-local and is not an ESP32 Bluetooth address. Publish connecting, ready,
disconnected and stale states with sample age and failure counters.

Record a performance baseline before enabling BLE. Internal RAM and its largest
block are acceptance constraints alongside total heap. Measure matched workloads
with Wi-Fi, SD recording, display and active UART traffic after integration; report
UART gaps/drops, queues, CPU, sample latency and tail latency. A successful scan
or host replay does not establish that the controller can sustain this workload.

## Recording and timing

Keep the existing temperature/heat samples every five qualified Gicar cycles
(about 540 ms), with their actual interval timestamps. Store timestamped scale
measurements at their observed native cadence in a separate SQLite child table
linked to the shot. The Mac idle capture observed about 10 notifications per
second; controller receive timing remains unmeasured. Do not reduce the only
stored scale stream to the temperature interval when deriving first-liquid time.

Each scale sample carries controller monotonic receive time, connection generation,
sequence, signed weight, reported flow, scale timer and quality. Preserve the
scale's smoothing flag and the algorithm revision for any derived flow or onset.
The scale timer is supplementary; controller timestamps align samples with machine
events. Receive time is an observation timestamp, not a claim about exact physical
measurement time.

Maintain separate machine-start, machine-stop, confirmed cup-onset and scale-tail
completion fields. Cup onset means sustained weight gain reaching the cup. Confirm
it over multiple fresh readings and retain the first candidate's timestamp; choose
thresholds from the bench capture and validate with an actual shot. It cannot
identify when water first enters the puck or exits the group.

Machine stop closes the existing machine brew duration immediately. A separate,
bounded tail phase continues scale acquisition until stable or timed out. Choose
the stability rule and maximum tail from captured drips; a new brew must not attach
one scale sample to two shots. Store why the tail ended, its last valid time and
whether final yield is complete or only the last observed value. Keep recipe
references pinned to the immutable revision already associated with the shot.

Treat stale data, disconnects, queue loss, cup removal and tare as explicit quality
events. Preserve signed raw weight for diagnosis; do not interpret a negative
cup-removal jump as negative beverage output. Use a stable pre-brew baseline for
yield. A tare during brewing changes that baseline and must invalidate or segment
derived yield explicitly. Never interpolate over a gap or report missing flow as
zero. Migration and reopen must preserve existing temperature/heat-only shots;
they have absent scale data, not zero output. SQLite writes remain owned by the
existing native SD storage worker, independently of capture-log rotation.

## Bench helper

`tools/bookoo_bench.py` is a host-only diagnostic, not production firmware. It
uses Bleak 3.0.2 in the attempted environment. Install Bleak in a temporary virtual
environment, then discover devices:

```sh
python tools/bookoo_bench.py
python tools/bookoo_bench.py --device DISCOVERED_ID --output NEW_CAPTURE.jsonl
```

The second command requires an exact discovered device and a new output file.
It records GATT discovery, raw notifications, host timestamps, decoded weight
frames, disconnects and operator markers. Send `status`, `mark empty-cup`, `tare`,
`mark pouring`, `mark settled`, `mark cup-removed`, or `quit` through stdin.
Within this host-only helper, only an explicit `tare` command writes to the
scale. The helper never changes smoothing or automatically starts its timer;
it does not exercise the controller's automatic brew-timer path. Routine packet output is suppressed
after the first frame; `status` returns the latest reading while the full stream
continues into the capture file. A disconnect ends capture; run a
new capture to verify reconnection. Save the two sessions together with model,
firmware, mode, observed display readings and operator actions. Decoder tests use
both synthetic protocol frames and the captured idle frames. They do not validate
nonzero output or physical flow accuracy.

## Implementation status

The automatic brew-timer contract above is a later source change than the
historical integrated build described below. That artifact does not contain the
timer synchronization change, and its build or device-acceptance results do not
cover this behavior.

The native acquisition and explicit-tare package is implemented and passes
production-linked host tests, including the decoder, GATT ranges, lifecycle,
reconnect decisions and workspace facade. The integrated firmware build
`20261021174629` comes from clean stamped source `cc1f502`. It includes native
acquisition, SQLite scale recording, onset/tail policy and browser controls.
Its emitted configuration has one
native NimBLE owner, external host allocation, a 6,144-byte host stack, one
connection and one controller activity; the competing MicroPython Bluetooth
module is disabled. Both main and recovery images fit their partitions. See
the integrated build acceptance record.

This is source, host-test and artifact acceptance. The accepted build was
installed and boot-confirmed. Device testing confirmed native startup, discovery
and explicit selection, but connect initiation returned HCI status `0x207` before
a connection generation or samples appeared. A separate Mac capture confirmed
plain tare and a `13.50 g` pour matched the scale display; it does not establish
controller connectivity. The two-activity build is a capacity trial; successful
native telemetry, memory admission, coexistence and reconnect remain unverified.
Bluetooth stays off at boot;
the [scale workspace API](scale-workspace-api.md) provides explicit startup,
discovery, selection and tare.

Scale recording and native onset/tail policy pass source/host acceptance at
`35b571e`. Schema v5 stores per-notification scale rows, quality/loss ranges,
the observed baseline, cup onset and a separate tail disposition. Machine end
is persisted immediately. Replays cover idle tare/reconnect recovery, nonzero
baselines, onset during final drips, tail-only loss, overlapping brews and stale
machine input. The parent independently passed 90 focused tests and the real
SQLite codec/recorder/store/JSON/VFS witness under ASan/UBSan. The bounded
`shots.scale_events()` page and HTTP route remain separate from machine samples;
`shots.live_summary()` reads the native published summary without querying
SQLite. These changes are included in the integrated artifact and have not been
deployed. See the [recording contract](scale-recording.md).

The browser package passes source/host acceptance at `9724ce8`. It provides
explicit startup, scan, identity-bound selection and manual tare, signed live
weight/flow with freshness, separate machine/cup timing, and bounded stored
scale traces. An ambiguous action response is reconciled by its scale request
identity without automatically repeating the action. Open tails remain mutable
after machine completion. Delayed HTTP snapshots remain stale and cannot enable
tare. The parent passed 48 Python tests, browser app/workspace tests and rendered
desktop/mobile fixture checks; see the UI acceptance record.
The fixture makes no hardware calls. Build preflight `127b60d` additionally
corrects the reload status message and fixture timing arithmetic. The parent
reran browser checks and 31 integration/fixture regressions on the final build
source. Source and artifact gates are accepted; target startup, performance and
physical measurement gates remain open.

## Ordered delivery and acceptance

1. Finish the bench capture and establish BLE lifecycle ownership/internal-RAM
   feasibility on the controller. Preserve actual packets as replay fixtures.
2. Add native acquisition, coherent snapshots, health, remembered selection,
   reconnection and explicit tare. Test corruption, wrong lengths, disconnect,
   negative weight, stale samples and ambiguous command outcomes using production
   decoder code. Validate live weight and tare on the dedicated scale.
3. Add the SQLite migration, timestamped scale samples, quality events, cup onset
   and independent tail lifecycle. Exercise the actual storage engine for reopen,
   migration, queue overflow, interrupted shots and overlapping tail/new-brew cases.
4. Add browser telemetry, tare and both timing views, followed by real-shot
   acceptance and matched controller performance checks. Automatic pump stopping
   remains a future release.

Commit bounded packages and use the project's stamped release workflow before
compiling firmware. Firmware build acceptance, bench protocol acceptance and
physical shot acceptance remain separate outcomes. The unresolved workspace
connection/reconciliation failures above are a concrete diagnostic follow-up;
they are not evidence to redesign the BLE protocol.
