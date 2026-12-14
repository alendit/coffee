# Browser visual direction

Follow the [shot overview](../docs/shot-graphs/overview.png) and
[ramp inspection](../docs/shot-graphs/inspect-ramp.png) mockups.
Use white surfaces on a pale blue page, navy text, slate secondary text
and blue actions. Controls have flat faces and clean edges.
Soft shadows separate surfaces sparingly; avoid bevels and inset lighting.

Desktop uses compact labelled navigation, 40-pixel buttons, native selects and
numeric inputs, clear hover states, and visible keyboard focus. Below 470 px,
buttons have a 44-pixel minimum height and navigation keeps its text labels.
Use existing system fonts and static inline line icons. No remote fonts,
decorative bitmap assets, or additional dependencies are required.

Use blue for pressure, violet for pump request, teal for cup weight,
steel blue for flow, berry for temperature and amber for heater request.
Use a dashed slate target and a thin navy cursor. Shade each observed
stage with its strip color and deepen that shade on selection. Keep the
grid, cursor and traces legible across all six colors. The chart legend,
readings, dots and [PNG exports](../docs/shot-graphs/previews/export.png)
should match their traces. Maintain the responsive uPlot instance and
extraction hooks.

Preserve controller semantics, opt-in comparison, recording details disclosure,
date filtering, and the default Valid only selection when changing appearance.
