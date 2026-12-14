# Read a shot on the CoreS3 and in the browser

## Check the temperature

![Preheating at 50.5 °C with a 100% heater request](../screenshots/preheating.png)
![Ready at 91.8 °C with a 6% heater request](../screenshots/controller.png)

The top right shows Wi-Fi, the Bluetooth scale, the pump, the pressure
sensor and a pair of arrows for the proxy. The upper arrow lights for
traffic from the LCC and the lower one for traffic from the Gicar.
Each dims after a second without a message. The number below the icons is
the controller's firmware version.

The large number is the current temperature. The chart shows the last minute,
with the newest reading on the right. Read the cyan temperature line against
the left scale and the amber heater steps against the right scale. Both use
the full height of the chart. The dashed line marks the temperature target.
A gap means the controller has no reading for that part of the minute.

In the Preheating example, the heater request reaches 100% at the top of
the chart while the temperature is still rising toward 91.5 °C.

![Steam at 132.9 C with 19.3 seconds elapsed](../screenshots/steam.png)
![Cooling down after steaming](../screenshots/cooling-down.png)

**Steam** uses the steam target and its own timer. After steaming, look
for **Cooling down** and then **Ready** as the temperature returns to
within 2 °C of the brew target.

The footer shows the heater request on the left. On Preheating, Ready and
Cooling down, the recipe name on the right gives way to any active warning.
On Ready, tap below the divider to toggle the brew temperature override.
Check **Temp override** in the
browser's Monitor to see the saved setting.

Swipe down for the selected recipe's plan, left
for Recipes or right for History. [Standby](../screenshots/standby.png)
shows today's shot count and estimated coffee use beside the monthly totals.
The bars count shots per day from the first of the month through today.
Look for today's date in mint. Swipe up from Standby or Ready at temperature
for weekly totals and details about the coffee estimates.

## Follow the shot

![Heat loading at 77 percent, with a measured 87.6 °C and projected 89 °C](previews/mcu-heat-loading.png)

**Heat loading** can appear after you press Brew. The large number and
blue line show measured temperature. The controller projects the temperature
at the end of the heater delay. The gold bar tracks that projection
from its first reading toward the target. Here it has moved from 79 °C to
89 °C on the way to 92 °C. If the projection is unavailable, the percentage
disappears. The shot clock resets to zero at machine start.

![Live pressure ramp with guides at 9 bar and 25.2 seconds](previews/mcu-live.png)
![Timed extraction with guides at 36 grams and 50 seconds](previews/mcu-timed.png)

Read the live bar from left to right. The six colors repeat from stage
seven. Each segment shares its color with the background behind that
stage's readings. Completed segments are bright and upcoming ones are dim.
The active segment fills as a measurable ramp or timer progresses. A
pressure or weight threshold can end a stage early. The bar moves to the
next segment only when the machine advances.

The straight dashed lines mark the stage goal and, when known, its time on
the shot clock. The axes leave room beyond both and expand if the readings go
further. During a ramp the short, changing dashed trace follows the
pressure command. In the first example, the ten-second ramp starts at
15.199 s, so its 9 bar goal is at 25.2 s. In the second, the recipe counts
all three preceding stages toward the 50 s budget for 36 g.

For a custom recipe, **3 / 4** means stage three of four. Warnings have
priority in this part of the screen. On a simple recipe with target-flow
control, [Flow hold](previews/mcu-flow-hold.png) can indicate a pump
link problem or an unconfirmed request. The bar stays visible.

The large reading follows the active objective. Pressure uses bar, pump
drive uses percent and estimated inlet flow uses mL/s. **Time priority**
shows cup weight against the total yield goal. With the pump off, pressure
may take time to fall.

Once brewing starts, the bottom bar shows the scale’s current cup flow in
g/s. The examples show **0.06 g/s** during the ramp and **1.35 g/s** during
timed extraction. A measured zero reads **0.00 g/s**. Missing or stale
readings show **-- g/s**. A disconnected scale shows **Scale off**.

You can edit or select another recipe during a shot. The current shot keeps
its original recipe revision. Simple Lelit and Victoria recipes show the
observed phases, including preinfusion when enabled.

## Review on the CoreS3

![The ramp selected in history with its observed duration of 10.2 seconds](previews/mcu-selected.png)

On the result or a stored shot, the strip shows **time spent** in each
stage. Tap a segment to see its name and duration and highlight the same
time in the cyan pressure and mint cup weight graphs. Tap again to clear it. Tap
**Details** for temperature range, average flow, heat, pump request range,
cup time and dose. **Graphs** returns to the plots.

![Secondary readings for the selected shot](previews/mcu-details.png)
![A recovered recording with no known stop time](previews/mcu-recovered.png)

Swipe up or down in History, or tap the arrows, to change shots. Swipe
left to return to Ready. A dotted span means the controller cannot confirm
which stage ran. **Partial** marks an incomplete yield. **Interrupted**
refers to recording loss. A missing stop time leaves the duration unknown.

## Inspect a recording in the browser

Read the stage strip from left to right. Each segment shades the same
time interval on every plot. Selecting the ramp in this example deepens
the coral shading from 15.199 to 25.399 seconds. The six colors repeat
in recipe order. Diagonal stripes mark an unobserved interval in the strip.

Pressure is blue, pump request is violet and cup weight is teal. The
dashed slate line shows the pressure target. The PNG keeps the stage
colors, visible traces, line styles, cursor and zoom level.

Monitor uses the same colors for each signal as Shot history. Ready and
Steam show a rolling minute. The temperature scale includes the measured
temperature and the target, even during warm-up. When a shot starts,
Monitor switches to the shot clock and the observed stages.

1. Open **Shot history** and choose a recording. Select a segment or open
   **All stages** to pick a named stage, including one too short to tap.
2. Open **More traces** to add pump request, reported flow, temperature
   or heater request. Check **Graph preferences** if a trace is hidden.
3. Hover, tap or type seconds into **Cursor**. The vertical line marks
   the same time in every panel. Each dot marks the sample used for that
   reading. Look at its timestamp to see how far it is from the cursor.
4. Choose **Zoom to stage** or drag horizontally across any plot.
   **Earlier** and **Later** move all plots together. **Reset view** restores
   the full recording. **Compare with another shot** opens a separate comparison.

![The selected ramp on a phone](previews/phone.png)
![The ramp zoomed in on a phone](previews/phone-zoom.png)

### What happened at 16.650 seconds?

In this [desktop recording](../screenshots/browser-shot-history.png) of
Cremina Level Kimbo, the ramp started at 15.199 s and ended at 25.399 s.
At the cursor, 1.451 s of the ten-second ramp had elapsed. The dashed
pressure target is an estimate of 2.77 bar. In the next stage, 9 bar is a
ceiling for Time priority.

| Sample time | Reading |
| ---: | --- |
| 15.034 s | Pump request 0% |
| 15.571 s | Pump request 71% |
| 16.589 s | Cup weight 0.20 g |
| 16.623 s | Pressure 6.474 bar |
| 16.647 s | Pump request 28% |

The pump trace steps at the end of each recording interval. These times
establish the order of the stored samples. They cannot establish exactly
when the pump changed speed. A blank span indicates missing data. A stale
value shows its timestamp without presenting the old reading as current.

## Share a PNG

Save the tasting review first if you want to include it. **Share** uses
the visible plots, zoom, selected stage, cursor readings and recording
warnings. Check the notes before sending. The browser offers a share sheet
when available or downloads the PNG.

Compare the [whole shot](previews/export-overview.png) with the
[zoomed six-trace export](previews/export.png). The [preview notes](previews/README.md)
identify the controller captures and the CoreS3 host renders.
