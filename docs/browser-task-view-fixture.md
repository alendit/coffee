# Browser task-view fixture

Run the production dashboard against the hardware-free task and scale fixture:

```sh
python3 tools/serve_scale_ui_fixture.py --port 8765
```

Open [http://127.0.0.1:8765/](http://127.0.0.1:8765/). The initial `off` scenario
shows standby. View actions and recipe editing work without token entry.
The Recipes tab supports paged reads, revision edits, staged import review and
explicit next-shot selection. The process keeps its recipe changes in memory.
Try the profiles in `tools/fixtures/recipe_profiles`. The local wake URL is
configured under **Settings → Wake**.

Set a scenario from another terminal with `curl`, leaving the dashboard open:

```sh
curl 'http://127.0.0.1:8765/__fixture/scenario?name=ready'
```

The scenario endpoint accepts `off`, `standby`, `ready`, `cold`, `recipes`,
`brew`, `result`, `history`, `steam`, `steam-shot`, `legacy`, `trace-gaps`, and `multibyte`.
The page picks up changes through its normal live-state poll. `trace-gaps` leaves
recorded bins missing, `legacy` has unknown recipe fields, and `multibyte` uses a
long UTF-8 recipe name. `result` and `history` use the same frozen chart metrics.

The fixture emits the controller's prepared `task_view` contract and records
bounded action metadata. The wake form accepts local HTTP test URLs but keeps
only a configured flag; no wake request reaches Home Assistant. Target-flow
enablement, scale response delay, prediction/learning settings, drive slew,
maximum pressure and calibration table display use the fixture's revision-fenced,
current-session `/v1/auto-flow` endpoint. The fixture does not run calibration
sweeps; status is simulated and never actuates hardware.
