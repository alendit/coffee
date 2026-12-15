# Shot graph previews

The [illustrated guide](../guide.md) shows how to use these views. The
full [desktop](../../screenshots/browser-shot-history.png) and
[phone](../../screenshots/browser-shot-history-phone.png) screenshots
include dashboard navigation, the selected recording and graph preferences.

Chrome rendered the [desktop](../../screenshots/browser-shot-review.png)
and [phone](../../screenshots/browser-shot-review-phone.png) reviews using
the minified dashboard and a local controller fixture. The header shows
simulated connections. The shot data comes from the 08:29 Cremina Level
Kimbo recording on 12 December 2026.

The [desktop](desktop.png), [phone](phone.png) and [zoomed phone](phone-zoom.png)
captures show the selected ramp in coral from 15.199 to 25.399 seconds.
At the 16.650 s cursor the pressure, pump and cup readings have different
sample times. The dashed target is an estimate.

**Share** produced the [overview PNG](export-overview.png) and the
[six-trace PNG](export.png). The latter uses **Zoom to stage** and all the
options under **More traces**. Both files include the recording quality
warning. The browser download and the file passed to the intercepted share
request matched byte for byte for the same view. No file was sent.

The CoreS3 images are host renders using the display code, RGB565 palette
and bitmap fonts. The live ramp, timed extraction and Flow hold previews
pair the updated footer with the renderer from `20261214114127`. The
other shot views use `20261213140419`, the temperature screens use
`20261213133512` and Standby uses `20261213114805`.
The top right shows the renderer version and simulated connections.
The host approximates the display's antialiasing.
[History](mcu-history.png), [stage inspection](mcu-selected.png) and
[details](mcu-details.png) use the recording.
[Heat loading](mcu-heat-loading.png) and [portrait Heat loading](mcu-heat-loading-portrait.png)
use a simulated projection of 89 °C against a 92 °C target.
The [live ramp](mcu-live.png), [portrait ramp](mcu-live-portrait.png),
[timed extraction](mcu-timed.png), [portrait extraction](mcu-timed-portrait.png)
and [result](mcu-result.png) frames simulate those states with replay data.
The ramp's changing command is reconstructed. The straight guides use the
recorded recipe revision. Its ten-second ramp reaches its planned endpoint
at 25.199 s and the observed transition is at 25.399 s.
The [Flow hold](mcu-flow-hold.png) example
uses a simple recipe with a simulated pump link fault and the brew
override enabled.
The [interrupted](mcu-interrupted.png) and
[recovered](mcu-recovered.png) cases truncate the recording. In the recovered
case there is no stop timestamp, so the duration reads `-- s` and the dotted
strip marks the interval without stage evidence.

[Standby](../../screenshots/standby.png) and
[portrait Standby](../../screenshots/standby-portrait.png) show 50 shots
over the first 13 days of December. The last bar highlights today's three
shots in mint.
The [Preheating](../../screenshots/preheating.png),
[Ready](../../screenshots/controller.png),
[Cooling down](../../screenshots/cooling-down.png) and
[Steam](../../screenshots/steam.png) images use the production layout,
native graph code and CoreS3 fonts with simulated temperature and heater
readings. The portrait examples show [Preheating](../../screenshots/preheating-portrait.png),
[Ready](../../screenshots/ready-portrait.png) and
[Steam](../../screenshots/steam-portrait.png). These screens and the shot
views use the same chart. With identical readings, the default graphs look
the same with the overrides enabled or disabled.
These host renders demonstrate layout. Physical readability, touch and
redraw timing still need a device check.

Run `node tools/test_shot_layout.cjs` with Chrome installed and Playwright
on the Node module path. It serves the checkout in a local browser test,
checks stage labels and axis alignment across four widths, compares the
rendered line styles across Ready, Steam and Brewing, and decodes the
exported image to check the gap next to a zero pump request. Run
`python3 -m unittest tools.test_task_view` for the parallel history and
navigation checks. Neither test needs a controller.
