# Shot graphs and stage progress

Start with the [illustrated guide](guide.md) for the current CoreS3 and
browser screens. The [previews and PNG exports](previews/README.md) show
the implemented views. The two images below are the original design mockups.

Design brief for the browser and CoreS3. The second mockup refines the first.
The images illustrate hierarchy and interaction. Use recorded values, actual
stage boundaries and the rules below for the implementation.

![Live and historical CoreS3 views and correlated browser plots](inspect-ramp.png)

![Browser overview and first live concept](overview.png)

## What the user should be able to tell

During brewing, show which stage is active, what it is trying to do and how
the machine is responding. In history, show the result and where the shot
departed from the recipe. In the browser, make it easy to compare the timing
of a pump request, pressure response and first liquid.

## One timeline for progress and highlights

Use the same stage identity, boundaries and clock for the bar, labels,
highlighted graph regions, cursor and target. Keep the two renderers
independent. Give them a small shared data contract and common test cases.

* **Custom recipes.** Pin the recipe ID and revision at shot admission.
  Resolve names, order, pump objectives, units, curves, limits and exit rules
  from that revision. Identify each stage by index within the revision.
  Support 1–16 stages, repeated objectives, duplicate or long names, imported
  profiles, pump-off stages and recipes with no target duration. Show a
  numbered fallback for missing labels. A recipe edit or selection during
  brewing must leave the active shot and its history unchanged.
* **Live.** The native sequencer owns the active stage, actual transition
  times and current target. Expose bounded snapshots of that information
  through the existing display and task-view paths. A slow client joining
  mid-shot must see earlier boundaries too. Never infer them from polling,
  pump changes or a list of familiar stage names.
* **History.** Use the stored `stage_trace` and matching recipe revision.
  Stage 0 starts at shot execution. The initial `entered` and `pump_on`
  observations do not add stages. An advancing `stage_exit` names the
  outgoing stage. At its `elapsed_ms`, close that interval and open the next.
  Finish, abort, predictive yield, manual stop and interruption never create
  another stage. Keep unobserved intervals visibly unknown. A truncated
  trace must not imply that planned stages ran.
* **Simple Lelit/Victoria recipes.** Keep the existing phase calculation
  as the adapter for scalar recipes. Preserve preheat, optional preinfusion,
  brew and finishing where observed. For staged recipes, pre-shot loading
  and post-shot drips may occupy distinct timeline regions outside the
  stage sequence. A missing custom trace is not a scalar recipe.
* **Clock.** Anchor stage times at `start_monotonic_us`. Translate into the
  displayed time axis exactly once if it includes time before shot start.
  Use the same transform for traces, stage bands and cursor. Keep Time
  priority's selected-stage budget separate from elapsed shot time.

### Progress semantics

Live segments show order, completed stages, the active stage and upcoming
stages. Show a fraction only for a meaningful measurable span. For a timed
ramp use its own axis and span. For a shot-time deadline subtract elapsed
time at entry from the deadline. Sensor-driven exits or competing conditions
can have unpredictable durations. Highlight the stage and show elapsed time
or the relevant reading without guessing completion. A completed curve may
hold its target while waiting for an exit. Only an observed transition moves
the bar forward.

Graph bands always use actual elapsed time. In history, size the stage strip
by observed duration and align its boundaries with the plots. Preserve brief
stages as markers when pixels are scarce. Show the selected stage's name
and duration on inspection. Avoid labeling every segment on a small screen.

### A custom recipe example

For the 08:29 Cremina Level Kimbo recording on 12 December 2026, the
reference boundaries in seconds from shot start are as follows.

| Interval | Stage | What to show |
|---|---|---|
| 0–2.599 | Preinfusion | 1.5 bar, pressure-triggered exit |
| 2.599–15.199 | Pressurized soak | Separate stage at the same pressure, shot-time deadline |
| 15.199–25.399 | Ramp to 9 bar | Ten-second ramp from actual entry pressure, then hold until advance |
| 25.399–48.400 | Timed extraction | Time priority, 36 g total cup goal and 9 bar ceiling |

At 16.65 s, the active stage is 3 of 4 and its ten-second ramp is about
15% complete. Draw the measured pressure separately from the dashed target.
Once extraction starts, 9 bar is a ceiling. Do not extend the pressure
trajectory as a commanded 9 bar hold. Label reconstructed targets as
estimated when the exact anchor or samples are unavailable. Omit a target
line if its inputs are unknown.

## CoreS3

* **Brewing.** Keep stage name, stage progress and elapsed time prominent.
  Give the active objective one large reading, its target and one legible
  plot. Keep cup weight, temperature and pump request glanceable. Pressure
  stages show pressure. Drive shows requested percent. Inlet flow uses
  estimated mL/s, distinct from scale flow in g/s. Time priority emphasizes
  total cup weight and yield goal. An off stage can show residual pressure
  and elapsed time. Preserve fault, override and disconnected-scale states.
* **Result and history.** Show recipe, timestamp, yield, elapsed time,
  stage strip, aligned pressure and cup-weight plots, and stop reason.
  Preserve up/down shot navigation and return gestures. Keep temperature
  range, average flow, heat, pump and other secondary readings accessible
  in a detail view. Mark partial yield and recording gaps. Distinguish an
  interrupted recording from a confirmed brew stop. For old shots with
  missing evidence show an unavailable value.
* **Space.** Reclaim the permanent branding, firmware version, healthy
  connection indicators and duplicate phase labels on shot screens. Keep
  diagnostic information accessible. Retain the dark background and use
  blue for pressure, teal for weight and a muted dashed target. Verify
  320 × 240 and 240 × 320, including long names and 16 stages.

## Browser

* Default to aligned pressure and cup weight panels with a shared stage
  strip. Add independently visible pump request, reported flow, temperature
  and heater request panels. Keep separate scales and units. Let the user
  place the stepped pump plot directly below pressure. Preserve existing
  graph preferences, history navigation, comparisons and sharing.
* Synchronize hover, touch selection, zoom, pan and reset across visible
  panels. Selecting a stage should highlight its full observed interval in
  every panel. A single cursor reports the time, stage, target and sample
  values without implying simultaneous acquisition. Keep missing spans
  blank and distinguish a stale sample from a zero reading.
* **Pump timing matters.** A stored pump request is a sample at interval
  close. Plot it at `interval_end_us`. Earlier versions assigned it to
  the preceding interval too. In the example, 0% was recorded at 15.034 s,
  71% at 15.571 s and 28% at 16.647 s. Filtered pressure reached 6.474 bar
  at 16.623 s. A shared cursor must let users see the order and inspect
  sample times. These readings cannot establish exact command or actuator
  timing. A recording gap alone does not establish a zero pump request.

## Implementation sequence and checks

1. Trace the existing owners before changing them. Start at
   `firmware/native_transport/brew_profile.hpp`, `brew_pump_decision.cpp`,
   `firmware/rust/storage/json.rs`, `display_model.h`, `display_render.hpp` and
   `firmware/task_view.py`. Check what stage history and weight samples
   reach each renderer. Add only missing bounded data to existing handoffs.
   Keep recipe lookup, allocation, storage access and rendering out of
   control and forwarding. Leave brew behavior, timing and stop policy alone.
2. Verify timeline semantics through production owners before rendering.
   Exercise simple recipes with and without preinfusion, the example above,
   an imported Blooming profile with off and flow stages, and a renamed,
   reordered custom recipe with repeated objectives. Cover a mid-shot
   attach, early advance, global finish, abort, missing data, interrupted
   history and editing a later revision. Run the same boundary cases for
   the MCU and browser.
3. Implement browser views through the controller workspace. Start with
   `web/app-source/shot-profile.js`, `task-view.js`, `recording-details.js`,
   `chart-rendering.js` and `chart-overlays.js`. Check desktop and phone
   layouts, cursor alignment, pump timestamps, zoom and discontinuities.
4. Implement CoreS3 composition using `firmware/display_ui.py`, the native
   display model, `display_graph_layout.h`, `display_render.hpp` and
   `data_plane_display_helpers.inc.hpp`. Verify navigation, readability,
   available trace resolution, bounded memory and redraw costs. Capture
   host previews of live, result, history and interrupted states.
5. Commit verified work packages per the repository instructions. Report
   host, browser and device evidence separately. No flash, power operation
   or physical shot is part of this design handoff.
