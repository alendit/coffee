# Live CoreS3 display composition

The CoreS3 screen is rendered by the native display task. MicroPython builds a
retained layout when it is installed or edited. Edit and replace its source
through the controller workspace to change layout, text, colours, icons and
view conditions without rebooting or reflashing. The shipped composition in
[`firmware/display_ui.py`](../firmware/display_ui.py) preserves the validated
brew and steam UI.

The default installation uses CoreS3 rotation 1 in landscape (320×240), which
matches the current physical mount. The Settings tab stores a screen orientation
across restarts. Rotation numbers map to: 0 portrait (240×320), 1 landscape
(320×240), 2 portrait reversed, and 3 landscape reversed. M5Unified maps touch
coordinates through the selected rotation. The display owner pauses touch at a
gesture boundary, drains queued old-geometry events, reallocates the canvas,
and then publishes the new geometry generation. Composition and captures carry
that generation so old frames cannot be presented or mixed into a new shape.

The browser controls are available without a controller token or machine-state
gate. Changes save through the existing storage worker and apply through the
native display owner. A custom composition receives `display_geometry` in its
snapshot; use its rotation, width, height and generation when laying out a frame.
Screenshot captures stay bounded to the same maximum pixel allocation and
return their own orientation, dimensions, stride and geometry generation.

## Edit the current composition

The host helper uses the existing authenticated workspace connection and its
private `.local/workspace.json` configuration:

```sh
.venv/bin/python -m tools.workspace display-ui status
.venv/bin/python -m tools.workspace display-ui source active --output /private/tmp/coffee-display.py
```

Read or change the saved rotation through the discoverable display area:

```python
workspace.area('display').rotation_status()
workspace.area('display').rotation_request(request_id, 1, revision, runtime_id)
```

The request is fenced by the displayed revision and boot runtime. Rotation is a
presentation setting and stays outside brew-temperature validation.

Edit the downloaded Python file, then validate, save and activate it:

```sh
.venv/bin/python -m tools.workspace display-ui replace /private/tmp/coffee-display.py
.venv/bin/python -m tools.workspace display-ui wake --seconds 10
.venv/bin/python -m tools.workspace screenshot /private/tmp/coffee-display.png
```

Replacement transfers the source in bounded chunks, checks its SHA-256,
compiles it, composes a candidate frame and validates the drawing commands
before saving and selecting it. This validation preview does not present the
candidate on the screen. Commit installs the accepted layout; native bindings
read fresh values on subsequent frames. A sleeping display stays asleep; a screenshot remains the last frame
actually presented. Machine traffic or the existing local wake control wakes
the screen. `display-ui wake` requests 1–30 seconds of display time through the
native display owner, so edits can be inspected while the coffee machine is off.

Return to the shipped composition and disable the saved override:

```sh
.venv/bin/python -m tools.workspace display-ui reset
```

Saved overrides survive firmware updates and take precedence over the shipped
composition. If a new display feature is missing, compare `active_revision`
with `baseline_revision` in `status` first. When the shipped layout is wanted,
`display-ui reset` selects it persistently without restarting the controller.
Export the active source first if its customizations should be kept.

`status` reports the active, baseline and saved source revisions, current
transfer, worker errors and native freshness. If a transfer stops, inspect
status before resuming with `replace --transfer-id ID`, or discard the exact
transfer with `abort ID`. An unknown network outcome is reconciled through
request/transfer identity rather than blindly replayed.

## Build a retained layout

The editable file defines this function:

```python
def compose(snapshot, wifi_connected=False, lcc_active=False,
            gicar_active=False, firmware_version="unknown"):
    return [
        ["fillScreen", 0x1082],
        ["setTextWrap", False],
        ["setTextColor", 0xffff, 0x1082],
        ["setFont", "DejaVu18"],
        ["setTextSize", 1],
        ["drawString", "VICTORIA", 8, 6],
        ["drawValue", "temperature", "%.1f C", "--.- C", 8, 37, False],
    ]
```

`snapshot` supplies edit-time inputs, including `display_geometry` and settings
form state. It is not refreshed for each frame. Use `drawValue` for changing
readings and `when`/`endWhen` for native view conditions. Reading a temperature
from the edit-time snapshot into a literal string makes it static.
Keep the layout builder free of hardware access and long-running work.

`drawReadyGraph`, `drawTemperatureGraph` and `drawLiveGraph` draw native bounded
traces. The temperature graph retains up to four extraction windows for the
rolling minute. These mark the machine timer, not first liquid flow. Missing
telemetry closes an interrupted window without a finish line. History queries
remain event-driven Python work and publish their completed trace to native
storage; a frame never waits on the database.

## Task views

The baseline `display_ui.py` builds at most 320 retained drawing commands.
`display_model.h` owns readiness, active shot traces and frozen results inside
the native display task. Python `TaskView` handles navigation, recipe selection
and asynchronous history queries; its API reads the native live model on demand.

Fresh Gicar timer telemetry determines whether the machine is inferred on. An
off or stale interval shows standby. With fresh data, the idle display shows
PREHEATING below target − 2 °C, COOLING DOWN above target + 2 °C, and
READY inside that band, including both boundaries.
The temperature-override preference is stored
independently from PID settings; a missing choice defaults on. A selected
recipe temperature is applied while idle, and changes during a shot wait until
that machine shot ends.

Standby shows today's totals beside the monthly totals in both
[landscape](screenshots/standby.png) and
[portrait](screenshots/standby-portrait.png). The bars below count shots
from the first of the month through today. Today's date and bar are mint.
Dates with zero shots have an empty slot.

`TaskView` groups the completed statistics scan by shot start date in
Europe/Berlin. The daily counts supply both totals and the Monday-based
weeks on the Statistics screen. A shot with an unknown dose still counts.
An asterisk marks a partial coffee estimate. The native Standby renderer
reads at most 31 counts from the display frame.

The top right of each default view shows Wi-Fi, the Bluetooth scale, the pump, the pressure
sensor and a single proxy symbol. The upper arrow points right for messages
from the LCC. The lower arrow points left for messages from the Gicar. Each
arrow dims independently after one second without traffic. The full firmware
version fits directly below the 74-pixel icon row. When connected and ready,
the scale, pump and pressure icons match the mint, lilac and cyan chart traces.

The remembered scale starts on the first observed machine-on transition.
The native scale owner handles decoding and tare.
From Ready, swipe right for History, left for Recipes and
down for the selected recipe's Plan. Swipe up or down to move through Recipes
or History. Swipe right from Recipes or left from History to return to Ready.
In Plan, swipe left for the next page, right for the previous page and up for
Ready.

Use the glass or the touch strip below it. M5GFX rotates the strip coordinates
with the LCD, so it can report points outside the visible canvas. M5Unified
derives the center button from a contact on that strip. The contact is routed
as a swipe, a center press or a tap when it ends. The first touch on a sleeping
display wakes it. Another center press in Standby turns on the machine. With
the machine ready, hold the center button for at least one second and release
to turn it off. A new shot takes priority over other views.

### Temperature screens

Ready, Preheating, Cooling down, Steam, Brewing, Result and History use
the chart in `firmware/native_transport/display_chart.h`. It draws the grid,
axes, solid measurements, stepped requests, dashed targets and live end
markers. The chart takes timestamped readings in their original units.

`ready_graph.h` supplies up to 60 samples on a rolling minute, with the
newest sample at the right. Temperature and heater request share the full
chart height. The cyan scale on the left follows the temperature readings
and the dashed target. The amber scale on the right runs from 0% at the
bottom to 100% at the top.

With both traces enabled, time labels are 15 seconds apart in landscape
and 20 seconds apart in portrait. Extraction markers use the same time
axis as the samples. Hiding a trace frees space on its side of the chart.
A gap in one trace leaves the other visible and keeps the time axis fixed.

The main temperature uses DejaVu56 and the target uses DejaVu24.
The target moves below the reading in portrait. Steam has its own timer.
The footer shows the heater request on the left. On Ready, Preheating
and Cooling down the selected recipe appears on the right. Amber warnings
take priority there, including a disconnected selected scale. In either
orientation the Ready tap area starts at the divider below the time labels.
Monitor shows the brew override checkbox. Custom layouts can still bind
`thermal_override` to display the brew or steam override state.
Swipe up from Standby or Ready at temperature for the full statistics screen.

The native graphs use the RGB565 palette in
`firmware/native_transport/display_palette.h`. Keep the retained layout's
base colors in `firmware/display_ui.py` in sync so labels blend into the canvas.

### Brewing and review

The native display model keeps the recipe selected at shot start and
the observed sequencer transitions. During Heat loading the native brew
owner publishes the same temperature projection it uses to start the shot.
The display matches it to the request and measures progress from the first
fresh projection to the entry temperature target. The temperature trace
shows measurements. A missing projection leaves progress unknown.

The display takes one stage from the pinned program at each transition.
`display_stage_targets.hpp` translates its goals to the shot clock.
Stage time starts at observed entry. Shot time starts at machine start.
Time priority deducts the observed durations of the earlier stages selected
by `count_time_from`. Simple recipes start their extraction budget after
observed preinfusion. `display_shot_plot.hpp` adds the request-to-start
offset once when placing the goals and stage bands alongside the readings.

Live segments show order. Six hues repeat by stage index, with darker
shades for the observed graph bands. Straight dashed lines mark the final
objective and any known time goal or timed exit. Sensor exits have no
predicted time. The axes include the goals with headroom and retain
measured overshoot. The dashed pressure command can reach its endpoint
and hold until the sequencer advances. The large reading follows pressure,
drive, estimated inlet flow in mL/s or total cup weight in grams.

The live shot reserves space for the stage number and count or a warning.
Preinfusion errors, pressure faults and flow holds take priority. Changing
the brew override setting leaves this part of the display unchanged.

The result freezes at machine end for up to 60 seconds. History uses the
stored revision and stage trace. Both reviews show elapsed time, yield,
stop evidence, and separate pressure and cup weight plots. Tap a segment
to highlight its observed interval and show its name and duration. Tap
again to clear it. A dotted strip marks missing stage evidence. A lost
recording can leave the stop time unknown.

Tap **Details** to see the temperature range, average flow, average heater
request, pump request range, cup time and dose. The whole header accepts
the tap in its top 42 pixels. History uses stored
interval means for temperature extrema and weights heater percentages
by observation count. Missing readings stay unavailable. Tap **Graphs**
to return. Use either the arrows or vertical swipes to change shots.

The CoreS3 keeps 76 bins per trace. Live bins coarsen as the shot outgrows
the initial span. Stored intervals and live observations have different
cadences. For sample-level timing, use the [browser inspector](shot-graphs/guide.md#inspect-a-recording-in-the-browser).

### Controller routes

The dashboard uses `GET /v1/task-view` and `POST /v1/task-view/actions`
without a workspace token. Recipe pages and history detail use bounded
native jobs. Rendering never waits on SQLite. `GET` and `PUT /v1/wake` plus
`POST /v1/wake` configure and request the wake action. Configuration accepts a
local HTTP URL and POST method, is stored in NVS, and only exposes whether it
is configured. HTTPS is rejected until a trusted certificate source is part
of the controller contract. The outbound worker adds no Authorization header,
follows no redirect, and does not retry an uncertain request. Status and
diagnostics never return the URL.

### Retained drawing commands

Each frame contains 1–320 ordered commands and begins with `fillScreen`.
Colours are RGB565 integers. Drawing coordinates stay within the active
240×320 portrait or 320×240 landscape frame; validation checks the geometry
generation that the compositor used. Supported operations are `fillScreen`, `setTextWrap`, `setTextColor`,
`setFont`, `setTextSize`, `drawString`, `drawRightString`, `drawLine`,
`drawSmoothLine`, `drawCircle`, `fillCircle` and `drawArc`.
`drawSmoothLine` takes the same endpoints and color as `drawLine` and
antialiases the stroke. The status icons use it. Fonts are `Font0`, `DejaVu9`,
`DejaVu12`, `DejaVu18`, `DejaVu24`, `DejaVu40` and `DejaVu56`.
Each command can hold up to 23 UTF-8 bytes of text.

- `drawValue(field, format, missing, x, y, right)`: one `%f` conversion for a
  numeric value or `%s` for a named label; `missing` holds at most seven bytes.
- `when(field, enabled)` / `endWhen()`: include a group when a native boolean
  field matches. Groups may nest. A condition on `thermal_warning` is true
  when its label is nonempty.
- `drawReadyGraph()`, `drawTemperatureGraph()`, `drawLiveGraph()`.
- `drawPlan()` draws the current page of the selected recipe's Plan when open.
- A colour argument may be `[field, true_colour, false_colour]` or `[field]`
  for native palette fields such as `pump_color`.

These are command lists, as in the example, rather than Python function calls.
Available names are defined by `COFFEE_DISPLAY_FIELDS` in
[`display_model.h`](../firmware/native_transport/display_model.h); the shipped
layout demonstrates the view conditions and labels. The native binding checks
arguments and geometry before installing a layout in its mailbox.

Source files contain at most 20480 UTF-8 bytes. Source writes contain at most
1024 bytes; source reads return at most 512 characters per slice. The host
helper handles chunking and verifies the exported file hash.

## Workspace interface and ownership

Discover the same operations directly through code:

```python
display = workspace.area("display")
display.describe("index")
display.describe("edit_begin")
display.ui_status()
display.ui_source("active", 0, 256)
display.ui_wake(expected_runtime, seconds=10)
```

The area publishes `edit_begin`, `edit_write`, `edit_status`, `edit_preview`,
`edit_commit`, `edit_abort` and `ui_reset`. Edits carry the expected runtime and
active source revision to reject changes based on obsolete state. Screenshot
operations retain their existing names and identities.

The native display task observes telemetry on a 200 ms schedule, resolves the
installed bindings, draws and presents changed pixels. There is no Python
render worker or recurring Python snapshot builder. UI handlers wake for
actions, completion events, settings deadlines and native view transitions.
They rebuild layouts only for edits, settings-form changes or geometry changes.
The native task exclusively owns the canvas, bus, sleep/wake and captures.
UART forwarding never waits for Python or rendering.

The live Brew view, elapsed timer and start cue follow native brew admission,
when Heat loading begins. The graph starts sampling at admission and keeps
the press as its time origin. Extraction duration starts at the recorded
machine start. A held flush displays Flushing while the runtime owns the
open flush path.

Display power and freshness decisions use a snapshot whose activity timestamps
and clock sample are copied under the same native lock. The frame-start clock
is used only for performance measurements. UART activity uses the native
observation clock; delayed records cannot rewind the idle timer, and their
original RX timestamps remain unchanged in captures. The display sleeps after
30 seconds without UART activity unless a bounded manual wake, an OTA screen,
or restoration of that screen keeps it awake.

The [mailbox](../firmware/native_transport/display_layout.hpp) holds one parser
buffer and one published layout. The display task copies a changed layout
and its graph into its own storage under the mailbox mutex. It releases the
mutex before resolving values, drawing or transferring pixels. A busy mailbox
leaves the previous frame on screen. Unchanged resolved commands
and graphs skip drawing and presentation. OTA restoration and panel wake still
require a complete canvas.

Native health reports `display_power_reason` (`uart`, `manual`, `ota`,
`restoring_ui`, or `uart_idle`), sleep/wake transition counts, their most recent
timestamps, and UART age at the last sleep. `display_uart_activity_us` and
`display_sampled_at_us` come from the same health snapshot. The browser health
section shows the power reason, transition counts, and UART age at sleep so
real power transitions can be distinguished from rendering failures.

The bounded native command buffers are allocated once in PSRAM. They do not
consume the internal RAM needed by UART drivers, networking and task stacks.
An allocation failure leaves the UI unavailable and reports an error while
controller startup remains independent.

An installed layout has no heartbeat expiry. Native fields apply their sensor
freshness rules and display unavailable readings as dashes. Source revision
checks prevent an obsolete edit from replacing a newer one. Source is trusted
Python: its edit-time execution has no hard timeout, and validation is not a
sandbox. UI CLI errors and unknown outcomes return a nonzero exit status with
diagnostic identities.

Measure native cadence, actual presentations, draw/transfer timings and CPU:

```sh
.venv/bin/python -m tools.profile_runtime display --wait 30 --output /private/tmp/display-profile.json
```

The report separates scheduled cycles from actual presented frames and includes
5 ms histogram bounds for median, p95 and p99 intervals. CPU shares use one
core as 100%. Static screens can present less often while retaining a 5 Hz
native observation schedule.

## Persistence and firmware identity

The baseline belongs to the immutable firmware release. Saved user source and
its selection markers live under `/flash/user-ui`, outside the release
directory, and carry their own SHA-256 revision. Reboot and application OTA
preserve these files. Incompatible saved source falls back to the shipped
baseline and remains inspectable for diagnosis. Reset selects the baseline and
disables the saved override.

Source cleanup retains only files referenced by the two selection markers or
the current transfer. An older marker's source may remain after reset for
fallback; it is pruned when the marker is replaced. Cleanup failures are
reported separately from a successfully saved selection.

Controller startup loads saved bytes and identities without executing user
source. The editor installs the baseline first, then validates saved
source. `load_state` distinguishes pending validation,
loading, an active override and failure. Exceptions in user code leave the
baseline or last good frame available; they do not stop controller startup.

A full USB/bootstrap filesystem replacement can remove user source. Export an
override before that operation if it must be retained. Native drawing backend
changes still require firmware compilation and OTA; ordinary composition edits
use the workspace replacement path above.

### Flow-control badge, 2 November 2026

Commit `c649881` adds the ready/brew `FLOW` state indicator. It passed 41 host
display tests. The workspace activated and persisted the same helper in the
existing L/G-corrected composition on runtime `0200000000a1-16839`, retaining
the existing source and checking its revision before activation. The override
revision is `10a56da882154cdee655a380768c62c3f66a2788cf29857beb3d63f021938989`.
It skips its extra badge when the shipped task compositor already provides it.

Native preview and 26 device ready/brew composition cases passed. The worker
continued publishing with zero native UI errors and no stale status. A native
capture at presented generation 772 confirmed the ready-screen placement and
current `OFF` state; see the captured crop.
No flow setting was changed and no physical shot was run for this validation.
The firmware version remains `20261101232340`; this was a workspace update.
