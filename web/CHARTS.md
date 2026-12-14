# Browser charts

Monitor, capture, shot history and comparison charts use **uPlot 1.6.32**.
`chart-rendering.js` adapts controller rows to uPlot's aligned data, retaining
explicit gaps, interval steps, separate temperature and heater scales and
the live target line. Ready and Steam show the last minute. Their temperature
scale includes both the measured range and the target. A gap of two seconds
or more breaks the one-second history.
The library handles screen pixel density; a ResizeObserver sizes charts in CSS
pixels when a panel opens or the browser changes size. Axis labels use 12 px
system text rather than scaling a fixed bitmap.

The monitor's pale teal extraction bands come from prepared telemetry's
bounded `extraction_windows`. Two canvas hooks shade behind the traces and draw
start/finish boundaries above them; they reuse the existing redraw cadence and
allocate no annotation DOM nodes. Duration also appears in a text readout for
narrow bands. A missing or interrupted finish never gets a normal end marker.

## Shot inspection

`shot-profile.js` resolves recorded intervals using the shot's own recipe
revision and observed stage exits. During a shot and review, Monitor renders
only the inspector. `decodeTaskTrace` places the latest observation in each
compact bin at the bin close, clipped to the observed time. Empty bins
break a line. `recording-details.js` supplies the stored sample series for
Shot history. Pump requests step at `interval_end_us`. A missing interval
breaks the trace and an explicit 0% remains a reading.

`shot-inspector.js` defines the six traces once for Monitor and history.
Both views and PNG exports use the colors, grid and dashed target from
`app-source/config.js`. The PNG takes each trace's stroke, width, dash
pattern and step setting from the displayed series. Live measurements
use solid lines. Requests and stored interval averages use steps.
Comparison keeps the primary trace color and dashes the second recording.

`shot-profile.js` assigns cyan, violet, coral, mint, rose and gold in
recipe order, repeating after six stages. Preheat and finishing sit outside
that sequence. `shot-inspector.js` passes the same interval colors to the
strip, plots and PNG, with a deeper tint for the selected or active stage.
Zoom clips each band to the visible window.

The inspector owns the shared time window, ticks, cursor and selection.
It subtracts the request-to-start offset for shot-clock labels and adds it
back for numeric input. Each panel reads its last sample at or before the
cursor and shows that sample's time. A stale reading loses its marker.
Live pressure targets come from the sequencer. History marks reconstructed
targets as estimated and skips curves with missing anchors. A Time priority
pressure ceiling does not generate a pressure target line.

`shot-sharing-trace.js` redraws the visible window and selected panels as
a PNG using the inspector's data and axis scales. The
[screenshots and exports](../docs/shot-graphs/previews/README.md) include
the same recording at two zoom levels.

## Vendored library

The unmodified `uPlot.iife.min.js`, `uPlot.min.css` and `uPlot.LICENSE` are copied
from the official npm package, with no CDN or runtime package resolution:

- Source: https://github.com/leeoniya/uPlot/tree/1.6.32
- Package: https://registry.npmjs.org/uplot/-/uplot-1.6.32.tgz
- npm integrity: `sha512-KIMVnG68zvu5XXUbC4LQEPnhwOxBuLyW1AHtpm6IKTXImkbLgkMy+jabjLgSLMasNuGGzQm/ep3tOkyTxpiQIw==`
- JavaScript: 51,081 bytes; CSS: 1,857 bytes.

When updating, verify the downloaded archive against npm's integrity value,
copy these three files, and bump both version queries in `index.html`.
`tools/build_release_bundle.py` includes them in future releases;
`tools/update_dashboard.py` installs them through the existing workspace without
a firmware build or restart, checking that previously absent assets are absent
and removing those assets on activation rollback.
