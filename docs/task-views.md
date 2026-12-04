# CoreS3 task views

The controller prepares one task view for the CoreS3 display and browser Monitor.
`firmware/task_view.py` owns navigation and recipe selection. The native display
owner reads the machine and frozen shot results through the layout installed by
`display_ui.compose`. Storage queries and wake requests run outside rendering
and native control.

## Interaction

An off machine shows standby. A press on the center touch button wakes a
sleeping display. Press and release again with standby visible to turn the
machine on. With the machine ready, hold for at least one second and release to
turn it off. The button uses the Shelly configured in the browser power
settings. Ready shows temperature, recipe details, the current temperature status, and the
persisted temperature-override preference, which defaults to enabled. Bluetooth
starts when the controller observes the machine turn on.

`OVR ON`/`OVR OFF` shows that temperature-override preference, independently of
pump or target-flow settings. An explicit saved Off choice survives reboot;
enabling Temperature override saves On for subsequent boots.

A right swipe opens History, a left swipe opens Recipes, and a downward swipe
opens Plan. Up and down browse recipes or recorded shots. In Plan, swipe left or
right to page through the selected revision and swipe up to return to Ready.
These gestures work on the LCD and its extended touch strip. A new brew takes priority
over navigation and steam. Its chart combines
temperature, heater demand, and flow. The horizontal range starts at recipe
duration plus ten seconds and doubles when necessary to cover longer shots;
flow is fixed at 0–2.5 g/s. A row of thermometer, droplet and heat-wave icons
above the live chart shows current temperature, flow and heater request (%).
The metrics show total duration,
coffee-flow duration, and average flow since confirmed coffee onset.
History replaces the live readings with temperature min/max over recorded
interval means, average flow, and average heat request weighted by recorded
heater observations. The timestamp sits below the chart.

At the end of a qualifying shot, the result freezes at the machine end event.
The middle button returns to ready, as does a 60-second timeout. A new brew
starts a new result immediately. Shots shorter than five seconds never enter
durable shot storage; earlier short recordings are retained.

The idle status follows the current displayed temperature. More than 2 °C
below target shows Preheating, and more than 2 °C above target shows Cooling
down. The full interval from target − 2 °C to target + 2 °C shows Ready.
Temperature and target changes can move the machine back out of Ready.

Ready keeps the four-number summary for Victoria recipes. Swipe down to see
how the current settings turn that recipe into a shot plan. For imported and
custom staged recipes, Plan shows the selected revision's pump targets,
limits, temperatures and exits. See [Victoria staged recipes](staged-recipes.md).

Victoria recipe revisions own dose, target output, target duration, and optional target
temperature. Existing revisions with no temperature keep that value unknown.
The optional output-stop control uses the shot recipe's output target. The
Target-flow enablement and its phase control remain visible in ready and active
shots; detailed delay and ramp/hold tuning live in browser Settings. The target
uses selected recipe output divided by duration. Settings persist in NVS across
shots and restarts. Defaults are On, 1000 ms delay, 2 percentage points/s ramp,
95% target handover, 5 percentage points/(g/s)/s hold gain, 5 percentage
points/s hold rate limit, 500 ms filter, deadband max(5% of target, 0.05 g/s),
and pressure ceiling off. Legacy enable/delay preferences load with these
tuning defaults. Startup restores settings before machine forwarding. Tuning
changes apply next shot; disabling stops automatic control immediately. Status
shows the ramp or hold phase, current target and observed flow, desired and
acknowledged pump drive, latched shot tuning, pressure inhibition, and manual
or scale-quality pauses. Bluetooth owns scale connectivity, samples, and tare.

The CoreS3 FLOW badge sits to the right of OUT at DOSE height on ready and
above the graph during brewing. OFF is disabled, ARM is enabled for next shot,
WAIT is waiting for onset, delay or fresh flow, and RAMP shows upward ramp.
Green HOLD means flow feedback is holding; amber HOLD means control is paused
or the dimmer link is uncertain. LIM reports a pump limit. Missing status shows
--. During a shot the badge uses latched enablement and current phase, so
next-shot tuning cannot misrepresent current control. History and result views
do not show live flow-control state.

## Automatic power-off

Power settings are available in the browser Settings view. The controller stores
the enabled choice, local Shelly host, expected device ID, and two idle limits
in the `coffee` NVS namespace. Defaults are 60 minutes from observed switch-on
when no shot has occurred and 15 minutes after the last interaction once a shot
has completed. The browser and on-device task view report user actions; state
polling does not extend either timer.

Before requesting power-off, the controller verifies the configured Shelly
identity and switch output, then reads the lifecycle-fenced native machine
snapshot and current manual leases. A running shot, cleaning cycle, steam mode,
brew/steam/hot-water button, active manual lease, stale input, or unknown status
blocks cutoff. A completed-shot sequence is latched without relying on a
browser sample. On controller restart, an already-on switch starts a new
conservative timer at the first observation. An uncertain off result is
reconciled through switch status before another request; the operation always
uses explicit `on: false`, never toggle.

### Delivery checklist

- [x] Persist revisioned power settings and expose typed read, save, and activity routes.
- [x] Use native shot, cleaning, steam, physical-button, and manual-control state for safety.
- [x] Keep settings sections collapsed and report deliberate browser interaction separately from polling.
- [x] Add the controller module to the staged release payload.

## Browser wake configuration

The browser Settings view saves a local HTTP POST URL through authenticated
`PUT /v1/wake`. Reads return redacted status. The controller stores configuration
in NVS and never returns the URL through its read API. Each wake request has a
runtime and request identity; an unknown outcome must be reconciled rather than
retried automatically.

Configure a local Home Assistant POST webhook for your machine plug. Store the webhook URL only in the controller settings.

## Build and verification, 2026-10-24

The current release is firmware **20261024225537**, source
`f9186067e8b5ae756bd51da3ddf07a37459dde15`, release
`ed43f7273142207daeb0cb88519cf28a1f2803883739145f3b4c65d271ad9ffb`.
Main and recovery images carry the same version. The bundle is at
`/private/tmp/coffee-bookoo-native-build-20261021/artifact-wifi-dual-slot-ota`.

The task-view 327-test host gate and both browser suites passed before the OTA
addition. The OTA integration passed a 321-test combined host gate, followed by
31 focused stack-checker tests and 16 bundle tests. Both final images compiled;
the exact compiled storage paths retain 2400 bytes of stack reserve under
unchanged limits. Browser inspection covered standby, ready, recipe cycling,
combined shot/history charts, steam,
missing trace intervals, and long names. The production-HTML ID witness catches
missing elements that a permissive synthetic DOM previously concealed.

The release source body is 1,067,634 bytes. Its host build cap is now 1280 KiB;
installation still streams bounded chunks, and app/VFS partition limits remain
unchanged. Build tools disable bytecode generation before source admission.

Firmware **20261024215250** was installed over USB on 2026-10-24 and confirmed
healthy at generation 61, good slot 0. The update took 176.4 seconds through the
already-provisioned dual-slot updater, retaining the existing recovery image.
The new release routes Wi-Fi uploads through the existing native dual-slot
writer and recovery record. It
adds no storage task, partition change, second image copy, or whole-image
verification pass. The earlier Wi-Fi attempt was rejected before staging; no
activation occurred during that rejected attempt.

Live checks confirmed the standby screen, default enabled recipe override,
healthy supervision and the `dual_slot` Wi-Fi backend. The Shelly wake setting
was saved in NVS using Home Assistant's verified LAN HTTP endpoint. The Shelly
remained off; wake was not triggered. Subsequent Wi-Fi updates use
[firmware-ota.md](firmware-ota.md#wi-fi-uploads-with-dual-slot-recovery).
The release and host-verification record is in
verification.json.
USB installation evidence is in
usb-installation.json.

### Bluetooth startup watchdog correction

The first installed task-view release reset when Bluetooth initialized from the
full application. A direct `coffee_ble.start()` with the machine off reproduced
the reset in about nine seconds. The retained panic identified a CPU0 interrupt
watchdog in the BT controller's ROM assertion path. Starting BLE before the app
workers succeeded, but starting the rest of the app afterward left only 3859
internal bytes, so changing initialization order alone was insufficient.

`WakeService` now creates a worker for an admitted request and lets it exit after
the attempt. Startup reserves no idle wake thread. This recovered about 5 KiB:
the comparable pre-BLE snapshot rose from 34979 to 39759 internal bytes. On
firmware **20261024225537**, live BLE startup reached scanning/reconnecting with
error code zero and retained the same boot ID for at least 109.7 seconds. The
post-start snapshot had 9151 internal bytes and a 7680-byte largest block; the
prior panic record was unchanged. The focused 58-test host gate and final
compiled-stack check passed. The release was installed over USB and confirmed
`GOOD`, generation 66.

A Wi-Fi upload attempt before that USB installation began receiving but stalled
with durable offset zero. It never attempted activation; its incomplete receive
was cleared by restarting the confirmed application. End-to-end Wi-Fi transfer
remains unaccepted. Large health/discovery responses were also unreliable during
diagnosis; small task-view, wake and OTA-status reads succeeded after restoring
normal standby. These transport observations are separate from the verified BLE
watchdog correction. Compact evidence is in
standby-watchdog-fix.json.

Physical brewing, gestures, the 60-second result return, warm/cold readiness,
BLE startup, Shelly wake, Wi-Fi transfer, rollback after this change, and matched device performance remain
unverified. The saved idle baseline is not evidence of a performance improvement.
Compact evidence and the browser
fixture image are in `evidence/task-views/20261024/`; fixture instructions are in
[browser-task-view-fixture.md](browser-task-view-fixture.md).
