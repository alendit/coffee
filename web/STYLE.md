# Browser visual direction

Reference: the final Quiet Days mockup in the user's
[shared design conversation](https://chatgpt.com/share/6ad88516-ccb8-83ed-afa5-d67c4214ee19).

Use warm ivory surfaces, ink-blue text, sage actions, and desaturated green,
blue, peach, and lavender details. Controls have flat faces and clean edges.
Soft shadows separate surfaces sparingly; avoid bevels and inset lighting.

Desktop uses compact labelled navigation, 40-pixel buttons, native selects and
numeric inputs, clear hover states, and visible keyboard focus. Below 470 px,
buttons have a 44-pixel minimum height and navigation keeps its text labels.
Use existing system fonts and static inline line icons. No remote fonts,
decorative bitmap assets, or additional dependencies are required.

Chart traces follow the same palette: blue temperature, copper original heater
request, sage extraction intervals, lavender comparison, muted gold target.
Keep chart text dark enough to read against the light chart surface. Maintain
the existing responsive uPlot instance and extraction hooks.

Preserve controller semantics, opt-in comparison, recording details disclosure,
date filtering, and the default Valid only selection when changing appearance.
