# Raw UART capture

Raw UART diagnostic logging is **off by default**. Enable or disable it in
Settings → UART capture → Save raw UART traffic. The preference is stored in
NVS namespace `coffee_capture`, key `enabled`, and restored when UART starts.
An absent setting means off. Existing capture files remain readable.

The same setting is available through
`workspace.area('logs').uart_capture_settings()` (read), or with a boolean
argument to persist a change. The bounded dashboard route is
`GET /v1/uart-capture` or `PUT /v1/uart-capture` with `{"enabled": true|false}`.
Both are available without a workspace token.

This controls admission to the raw diagnostic log queue for mirrored,
generated and intercepted UART records. Both production record paths still
send every record to native telemetry decoding. Live readings, UART timing
histograms, control, pressure/scale acquisition and shot-history recording
continue with raw logging off.

Admission tests the flag inside the existing capture critical section; it
adds no forwarding lock, reader tracking, allocation, I/O or polling. The raw
storage ring is allocated only when capture is enabled, then retained for
subsequent toggles. Disabling clears queued raw records while preserving
cumulative diagnostic counters; a write already in progress may finish. NVS
access and ring allocation occur only in startup or the explicit settings
operation, outside the capture lock. A failed preference save leaves the
current flag and queue unchanged.

`tools.test_uart_capture` compiles the actual production loader, preference
operation and both record-admission functions with the real capture ring.
It verifies default-off behavior, persisted on/off restoration, failed-save
behavior, queue discard, and uninterrupted telemetry delivery in both modes.
NVS and allocation stubs assert that the capture lock is not held. Route and
browser tests exercise the boolean toggle through the normal settings UI.

## Installed verification, 2026-11-04

Implementation `f305086`; stamped firmware source `5294322`, tag/version
`20261104214440`. A clean temporary checkout kept concurrent test edits out
of the build. All 177 release checks and the browser suite passed. Main and
recovery images share the version. The main image is 10,022,736 bytes within
the existing 10,027,008-byte slot.

Release `5c23b44ec50dae32f013dee717e3cc878ca8591a9241397fca3a2cf500a769cc`
was activated once and confirmed GOOD, slot 1, generation 295. Main image
SHA-256: `e4ef5a204a07fb01c8ec5747d41e1bf6fd7a3902fb7aa2ee161673f1186f1fc5`.
The previous GOOD firmware remains in slot 0. The old running firmware needed
one pre-activation restart after OTA receive was rejected with an 11 KiB
largest internal free block; the reset was reconciled by exact request and
runtime identity. The first upload never reached activation. Machine power
was off during activation and restored to on afterward.

The new firmware initially reported `enabled: false, error: null`. The deployed
HTML and JavaScript include the settings control. Token-free HTTP GET/PUT
were exercised live: enabling briefly populated the raw queue and wrote raw
log bytes; disabling returned the queue to zero. Subsequent reads held raw
log bytes at 101,108,398 and drops at 933 while machine event sequence advanced
from 1,250 to 1,314 with fresh sensor data. The drops occurred during the
deliberate enabled test and remained unchanged afterward. The final saved
setting is off.

The same ready-screen/normal-machine-traffic probes used in
[the lease measurements](lease-renewal-20261104.md) were repeated with capture
off. No shot occurred and the native algorithm step count remained zero.

| Measurement | Capture on, previous firmware | Capture off |
| --- | --- | --- |
| Storage CPU, repeat without polling/display probes | 63.13% of one core over 62.800 s | 2.08% of one core over 61.442 s |
| Python display frame-start interval, mean / max | 585 / 1,455 ms, 57 intervals | 315 / 622 ms, 99 intervals |
| Sampled native waiting-cycle p99 / max | 3.330 / 4.028 ms, 344 observations | 1.674 / 3.530 ms, 785 observations |

The capture-off native observation span was 119.948 s. The requested 50 ms
Python polling interval still slipped: median 101 ms, p99 562 ms and max
912 ms. Native cycle percentiles are sampled latest-cycle values, not every
iteration or native wake-jitter measurements. Three nonzero bridge values
were observed, max 124 microseconds; no heater-owner renewal was exercised.
UART forwarded 7,400 LCC-to-GICAR and 26,640 GICAR-to-LCC records during the
capture-off window. Both native histogram deltas had p99 <=250 microseconds,
all <=500 microseconds, zero incomplete forwards and zero write-lock timeouts.
The display capture had no stale skips or errors. Shot queue drops and storage
I/O errors remained zero. The final native worker remained armed and waiting
for a shot. Display wrappers and sampler scratch were confirmed removed.

Artifacts are under `/private/tmp`: `coffee-uart-capture-toggle.log`,
`coffee-live-timings-20261104214440.json`,
`coffee-live-unwrapped-cpu-20261104214440.json`, and
`coffee-uart-capture-20261104214440-observation.json`.
