# CoreS3 task views

The controller prepares one task view for the CoreS3 display and browser Monitor.
`firmware/task_view.py` owns navigation and recipe selection. The native display
owner reads the machine and frozen shot results through the layout installed by
`display_ui.compose`. Storage queries and wake requests run outside rendering
and native control.

## Interaction

When the machine is off, [Standby](screenshots/standby.png) shows shot
counts and estimated coffee use for today and the current month. Each bar
shows how many shots started on that date in Berlin. Today's bar and date
are mint. Days without shots keep their place on the axis.

The center touch button wakes a sleeping display. Press and release again
with Standby visible to turn the machine on. With the machine ready, hold
for at least one second and release to turn it off. The button uses the
Shelly configured in the browser power settings. Bluetooth starts when the
controller observes the machine turn on.

Ready, Preheating and Cooling down show the selected recipe, temperature,
target and the last minute of temperature and heater requests. Steam uses
its own target and elapsed time. The bottom row shows the heater request
on the left. A warning takes priority over the recipe name on the right.
Tap the footer below the time axis on Ready to change the brew temperature
override. The time labels are outside the tap area in both orientations.
The **Temp override** checkbox in the browser's Monitor shows the saved
setting. It defaults to enabled and survives a restart. Pump and target-flow
settings are separate.

Swipe right for History, left for Recipes or down for Plan. Swipe up for
Statistics from Standby or when the machine is at Ready temperature.
This view groups the month's shots by week. Swipe down to return.

In Recipes or History, swipe up or down to change recipes or recorded shots.
In Plan, swipe left or right to page through the selected revision and swipe
up to return to Ready. These gestures work on the LCD and the extended touch
strip.

A new brew takes priority over navigation and steam. The stage bar follows
the recipe revision selected at admission. The main reading and graph
follow the active objective. Sensor-driven stages can advance early, so
the bar changes stages only when the sequencer advances.

On Result or History, tap a strip segment to highlight the same interval
on the pressure and cup weight plots. Tap it again to clear the selection.
Tap **Details** for the secondary readings and **Graphs** to return.
The arrows in History also move between shots. See the [illustrated
guide](shot-graphs/guide.md) for stage, sample and interruption examples.

At the end of a qualifying shot, the result freezes at the machine end event.
The middle button returns to Ready, as does a 60-second timeout. A new brew
replaces the result immediately. The controller skips storage for shots
shorter than five seconds and keeps older short recordings.

The idle status follows the current displayed temperature. More than 2 °C
below target shows Preheating, and more than 2 °C above target shows Cooling
down. The full interval from target − 2 °C to target + 2 °C shows Ready.
Temperature and target changes can move the machine back out of Ready.

The Recipes screen shows dose, yield, time and temperature. Swipe down from
Ready to see how those settings turn into a shot plan. For imported and
custom staged recipes, Plan shows the selected revision's pump targets,
limits, temperatures and exits. See [Victoria staged recipes](staged-recipes.md).

Victoria recipe revisions own dose, target output, target duration, and optional target
temperature. Existing revisions with no temperature keep that value unknown.
The optional output-stop control uses the shot recipe's output target. The
browser shows target-flow status and provides delay and ramp/hold tuning in
Settings. The target uses selected recipe output divided by duration.
Settings persist in NVS across shots and restarts.
Defaults are On, 1000 ms delay, 2 percentage points/s ramp,
95% target handover, 5 percentage points/(g/s)/s hold gain, 5 percentage
points/s hold rate limit, 500 ms filter, deadband max(5% of target, 0.05 g/s),
and pressure ceiling off. Legacy enable/delay preferences load with these
tuning defaults. Startup restores settings before machine forwarding. Tuning
changes apply next shot; disabling stops automatic control immediately. Status
shows the ramp or hold phase, current target and observed flow, desired and
acknowledged pump drive, latched shot tuning, pressure inhibition, and manual
or scale-quality pauses. Bluetooth owns scale connectivity, samples, and tare.

The CoreS3 shows **Flow hold** when target-flow control is enabled and
the controller detects a link problem or an uncertain acknowledgement.
The browser has the detailed control state.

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

The browser Settings view saves a local HTTP POST URL through
`PUT /v1/wake`. Reads return redacted status. The controller stores configuration
in NVS and never returns the URL through its read API. Each wake request has a
runtime and request identity; an unknown outcome must be reconciled rather than
retried automatically.

Configure a local Home Assistant POST webhook for your machine plug. Store the webhook URL only in the controller settings.

## Build and verification, 2026-10-24

The October verification used firmware **20261024225537**, source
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
