# Browser happy-path cleanup

Source commit `8dce775` removes routine success feedback from Monitor and
Shot history. Recording counts, baseline, capture status and sensor diagnostics
are available in collapsed Recording details. The main shot view keeps four
stats and the two aligned graphs; point readouts appear during inspection.
Graph-choice success and healthy dimmer telemetry are hidden. Loading,
calibration, uncertain output, failed saves and incomplete traces remain visible.

The browser integration suite passed against the source and the pinned
release-minified app. The committed revision was separately minified and checked
with its own committed tests to exclude concurrent steam-control edits.
Existing witnesses cover recording pagination and failures; added checks cover
quiet chart readouts, quiet healthy pump telemetry, visible calibration and
incomplete-trace feedback, and removal of internal history indexes.

Applied through workspace runtime `80456b4e21a0-3621`, activation request
`host-d80ba82ac60045c095e0c99da39d03f6:93`. The previous app hash was checked
before activation, and both replacement assets were hash-verified before a
single asset-map handoff. The server remained ready.

| Asset | Active SHA-256 |
| --- | --- |
| app.js | `476062ad98ccb0ff61b69124df1a7e402d9d5e224b87f027dbe4ff5ececb5c06` |
| index.html | `7fce05533a030e9a1e0c5ad11ca48eca469ae6bca7c1f99826c5b678e64771c2` |

After reload, the real browser loaded the latest shot, with four stats, no
routine notice, no graph-save status and closed recording details. DOM inspection
confirmed all five recording diagnostics reside inside those details. Inspecting
a graph point displayed its time and four signal values. The 390-pixel mobile
rendering was checked visually and saved as
`mobile-clean.png`.

This is a RAM asset override until controller reboot. No firmware was built or
flashed. The committed source will be included in the next firmware build.
Rollback in this runtime is
`connection._release_assets._shot_split_bytes = _happy_path_prior`.
