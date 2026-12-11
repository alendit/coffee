# Victoria staged recipes

A staged recipe revision carries its definition, source text, and any adaptations. The controller publishes it to the selectable library after it can compile the definition and every adaptation has been accepted. A draft appears in browser Recipes with its source and reasons. Opening or saving a revision leaves the next-shot selection as it was. A shot uses the selected revision captured at its brew request.

## Definition version 1

Each definition has `version: 1`, an ordered `stages` array and an ordered `finish` array. A stage has a `name`, one `pump` objective, optional `limit` and `temperature_c`, and an ordered `exits` array.

The compiled program carries up to 16 stages, six alternative exits per stage, and six whole-shot exits. The stored profile document, including original text and adaptations, is limited to 24,000 UTF-8 bytes. Pressure requests use the pump owner's existing 12 bar configuration range. Inlet flow values use the native finite float representation. Available flow depends on the calibrated pump and the pressure guard.

| Pump objective | Unit | Optional limit |
| --- | --- | --- |
| `off` | Zero drive with the brew valve held open | None |
| `drive` | Drive percent | None |
| `water_flow` | Estimated inlet water in mL/s | Pressure in bar |
| `pressure` | Measured brew pressure in bar | Estimated inlet water in mL/s |
| `time` | Cup output schedule in grams over seconds | Pressure in bar |

The `off`, `drive`, `water_flow`, and `pressure` objectives use `target` and `end`. A held value can omit the curve or set `curve: "hold"`. Set `end` to `{"source": "actual"}` to hold the value captured at stage entry. For `linear`, quadratic `ease_out`, or cubic `ease_in_out`, also specify `start`, `axis`, and a positive `span`. Starts use `{"source": "literal", "value": number}`, `{"source": "actual"}`, or `{"source": "previous_command"}`. Actual values use acknowledged drive, fresh pressure, or a calibrated inlet estimate. If the entry value is unavailable, the objective awaits the first valid capture. A previous command uses the preceding stage's target for the same objective. The ramp fraction starts at the axis origin and holds the endpoint after its span.

To pace a shot to 36 g in 30 s, use one stage with `{"target": "time", "output_g": 36, "duration_s": 30}`. Both quantities must be positive. The first stage measures output from the start of the shot. A later stage measures additional grams from its own entry weight and time. If the scale is unavailable at entry, the first fresh weight becomes that stage’s baseline. The clock still runs from stage entry.

A Time objective may add `"count_time_from": [0, 2]` to include the actual elapsed durations of earlier stages 1 and 3. References are unique, zero-based, and must point before the Time stage; any earlier objective, including pump-off, is eligible. The current Time stage is always counted. With no extra references, existing timing behavior is unchanged. Reordering keeps references attached to their stages. A selected stage moved after the Time stage or deleted leaves a flagged reference that must be restored or cleared before saving.

Recipe definitions remain version 1. The compiled native program is version 2; existing version 1 SQLite programs are normalized in memory when read and are not rewritten.

The controller divides the remaining cup grams by the remaining seconds. Halfway through the 36 g example, a cup holding 12 g calls for 1.6 g/s. A cup holding 24 g calls for 0.8 g/s. While the scale is unavailable, the controller uses the nominal 1.2 g/s. If the deadline passes with weight still to deliver, it requests the maximum flow the calibrated pump can provide at the measured pressure. Once the scale confirms the yield, the automatic flow request stays at zero for the rest of the stage.

The machine pressure limiter takes precedence throughout. A stage can specify a tighter pressure ceiling in bar. Manual pump control and recipe exit rules keep their usual roles. To finish the shot by weight, use a whole-shot `cup_weight` finish rule.

| Axis | Unit | Origin or source |
| --- | --- | --- |
| `stage_time` | s | Start of this stage |
| `shot_time` | s | Start of the shot |
| `stage_water` | mL | Start of this stage |
| `shot_water` | mL | Start of the shot |
| `water_from_stage` | mL | Entry to the zero-based `from_stage` |
| `pressure` | bar | Fresh measured brew pressure |
| `water_flow` | mL/s | Calibrated inlet estimate |
| `cup_weight` | g | Fresh tared scale weight |
| `cup_flow` | g/s | Fresh scale-reported cup flow |

Ramps use the first four axes. Exit rules use `axis`, `op` (`gte`, `lte`, `gt`, or `lt`), `value`, and `action` (`advance`, `finish`, or `abort`). A `water_from_stage` exit also specifies `from_stage`. A whole-shot cup-weight rule is one positive `gte` finish and uses the existing predictive output stop. A matching admitted predictive exit takes priority. The controller then checks other whole-shot rules in order, followed by the stage exits in order. An advance from the final stage completes the shot. The staged recipe's declared yield applies independently of the Victoria auto-stop preference. Once the stop owner admits a staged yield, changes to its prediction estimate apply to future shots. Recipe target time and target output summary fields describe the expected result. A staged automatic stop requires an exit rule.

Estimated inlet volume integrates the calibrated pump-water mass flow using approximately 1 g of water per mL. It excludes periods without a usable sample and is shown separately from the scale's cup weight and cup flow. It is an estimate of water delivered to the brew path. Stage traces label time requests as cup g/s and `water_flow` requests as estimated inlet mL/s. A stage temperature requests the Victoria brew temperature reference when the existing heat owner is enabled. The stored heat setting and control arbitration still apply. If the controller only observes a stock shot while a staged recipe is selected, it records that shot as Unspecified. The staged recipe remains selected for the next native brew request.

## Script-authored profiles

The public `recipes.profile_save` operation lets a workspace script build a profile with ordinary Python, then submit it through the same compiler and native storage path as other staged recipes. Revision `0` creates a recipe; a positive revision compare-and-revises that exact version. Saving queues a job and leaves the current selection unchanged. After the job commits, select its returned revision for a future shot. Native code owns and runs the compiled plan after the script returns, so a later script edit cannot change an active shot; the native machine owner still handles manual stop.

This example enters a pump-off bloom when measured pressure reaches 3 bar, then continues extraction after four seconds:

```python
def pressure_bloom(pressure_bar=3.0, bloom_s=4.0):
    return {
        "origin": "workspace-script",
        "definition": {
            "version": 1,
            "finish": [],
            "stages": [
                {"name": "Pressure acquisition",
                 "pump": {"target": "pressure", "end": pressure_bar},
                 "exits": [{"axis": "pressure", "op": "gte",
                            "value": pressure_bar, "action": "advance"}]},
                {"name": "Bloom", "pump": {"target": "off", "end": 0},
                 "exits": [{"axis": "stage_time", "op": "gte",
                            "value": bloom_s, "action": "advance"}]},
                {"name": "Extraction", "pump": {"target": "drive", "end": 55},
                 "exits": [{"axis": "stage_time", "op": "gte",
                            "value": 20, "action": "finish"}]},
            ],
        },
    }

recipes = workspace.area("recipes")
save_job = recipes.profile_save(
    "pressure-bloom", 0, "Pressure bloom", 18, 36, 25, 94,
    pressure_bloom())
print(save_job["job_id"])
```

Poll `recipes.job(save_job["job_id"])` until the save finishes, then select the committed recipe ID and revision. Use the same function with a positive expected revision to edit an existing recipe while preserving its prior revision.

## Adaptations

Use `origin` and `original` to retain the imported format and exact source text. `adaptations` contains `message`, `accepted`, and an optional zero-based `stage`. Permanent limitations use `draft_reasons`. A draft can retain a partial definition while the source is reviewed. A named sensor or separately selectable water path needs an explicit interpretation with an accepted substitution, or remains a draft. The controller supports only the Victoria brew temperature reference and the normal brew valve path. The Gaggiuino Blooming reference uses a calibrated stage-water estimate for its fill exit and a five-second quadratic ease-out for its 0–2 mL/s ramp.

- The Decent v2 adapter uses a linear ramp from the controlled value at entry for smooth transitions. It proposes the Victoria brew reference for Decent sensor choices and a fixed ceiling for a limiter band. The Gentle profile retains both its 36 g predicted yield and 36 mL water exit. Water counting starts after Decent zero-based frame 2, at entry to Victoria stage 4. Separate tank preheat and legacy Tcl stay available for source review. [Decent v2 format](https://github.com/jeffsf/pyDE1/blob/stable/docs/profile_json.d.ts) · [Decent-compatible pour accounting](https://github.com/jeffsf/pyDE1/blob/stable/src/pyDE1/de1/de1.py)
- The GaggiMate adapter uses the calibrated inlet estimate for inlet targets and comparisons. The Gagné profile retains its final held entry capture, 9 bar ceiling, measured 36 g stage exit, and 30 s cap. The review calls out using measured cup weight for GaggiMate's predictive phase-level comparison, and applying Victoria's ceiling for a soft limiter. Special valve paths, captured secondary limits, and unmapped ramp axes stay in a source draft. [GaggiMate profile schema](https://github.com/jniebuhr/gaggimate/blob/master/schema/profile.json) · [GaggiMate phase execution](https://github.com/jniebuhr/gaggimate/blob/master/src/display/core/process/BrewProcess.h)

## Dashboard operations

`GET /v1/recipes?runtime_id=…&offset=0&limit=8` queues a page, including drafts. For detail, pass `recipe_id` and `revision` instead. Revision zero reads the current library revision. `selected=1` reads the current selection directly.

`POST /v1/recipes` takes the runtime ID, action, ID, name and profile with optional summary quantities. Revision saves include `expected_revision`. Poll the returned job at `GET /v1/recipes/jobs/{job_id}?runtime_id=…`. Add `effective=1` on a Victoria detail job to include its current settings-derived plan. An explicit `select_recipe` task action takes the ID and revision to use on the next shot.
