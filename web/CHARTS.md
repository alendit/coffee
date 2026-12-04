# Browser charts

Monitor, capture, shot history and comparison charts use **uPlot 1.6.32**.
`app.js` adapts controller rows to uPlot's aligned data, retaining explicit gaps,
interval steps, separate temperature/heater scales and the live target line.
The library handles screen pixel density; a ResizeObserver sizes charts in CSS
pixels when a panel opens or the browser changes size. Axis labels use 12 px
system text rather than scaling a fixed bitmap.

The monitor's muted sage extraction bands come from prepared telemetry's
bounded `extraction_windows`. Two canvas hooks shade behind the traces and draw
start/finish boundaries above them; they reuse the existing redraw cadence and
allocate no annotation DOM nodes. Duration also appears in a text readout for
narrow bands. A missing or interrupted finish never gets a normal end marker.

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
