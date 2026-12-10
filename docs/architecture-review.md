# Architecture review

Start with target-flow settings. A change to one pressure limit currently
requires agreement between three Python implementations of the same rule.
Coffee already has a module that can own it. The next two changes I would
make are to consolidate recipe reads in the shot store and give browser shot
history one owner for selection. Each can ship independently.

This review covers the source at `e4bce377`. The
[runtime diagram and module map](architecture.md#architecture-overview) show
how the controller, browser, host tools and recovery image fit together.

## What the runtime boundaries buy us

| Boundary | Architectural judgment |
| --- | --- |
| UART forwarding → telemetry | **Timing isolation.** The UART worker forwards bytes and offers a bounded capture to telemetry. When observation falls behind, capture can drop. Forwarding can proceed while Python handles HTTP or the storage worker writes a shot. Preserve that direction of dependency. [Wire worker](../firmware/native_transport/coffee_uart_native_worker.inc.h) · [Capture admission](../firmware/native_transport/data_plane_identity_api.inc.hpp) |
| Brew calculation → output execution | **Separation of responsibilities.** The data plane copies inputs under its lock, releases it for the pump calculation, then checks the inputs and command again before committing. The DimmerLink worker performs the hardware transaction. This lets a host test exercise a change to pump policy with the production calculation. [Pump calculation](../firmware/native_transport/brew_pump_decision.cpp) · [Commit checks](../firmware/native_transport/data_plane_brew_api.inc.hpp) · [Pump worker](../firmware/native_transport/data_plane_pump_owner.inc.hpp) |
| Live shot → durable recording | **Single writer.** Telemetry owns the live recorder. The native storage worker consumes queued events, spools an unfinished shot and commits the completed recording to SQLite. Admission to a queue and commit to history have different meanings. Keeping that distinction lets storage and history evolve independently of live control. [Recorder](../firmware/native_transport/shot_recorder.cpp) · [Storage worker](../firmware/native_transport/data_plane_storage_worker.inc.hpp) · [Recording contract](shot-recording.md) |
| HTTP, workspaces and display → controller services | **Shared authority.** Startup passes the same service instances to the interfaces. A dashboard user and a workspace caller can change settings through different entry points and still encounter the same revision checks. The host adapter handles connection and execution identity, while the browser Worker owns analysis. These are useful places to add a client without duplicating machine policy. [Startup](../firmware/main.py) · [Workspace adapter](workspace-adapter.md) · [Browser Worker](../web/analysis-worker.js) |

## 1. Give target-flow settings one Python definition

A browser update to `/v1/auto-flow` and a workspace call to
`pump.configure_flow` reach the same control owner. It validates the settings,
applies them through the native adapter, then asks controller preferences to
persist them. Today the control module, Python native adapter and NVS adapter
each implement the 500–12,000 mbar range for `handoff_pressure_mbar`.
Defaults also live in both control and temperature configuration. Preferences
calls private normalization methods on the NVS class even when supplied with
another storage implementation. Application policy therefore depends on a
specific storage class. [Control rules](../firmware/coffee_control_flow_settings.py) ·
[Native adapter](../firmware/native_transport_recipes.py) ·
[Preferences](../firmware/controller_preferences.py) · [NVS codec](../firmware/brew_temperature_storage.py)

**Proposed dependency direction.** Arrows mean “uses.” The shared module can
be exercised with ordinary Python values.

```mermaid
flowchart TD
    Control["PumpFlowControl"] --> Bridge["Native transport adapter"]
    Control --> Prefs["ControllerPreferences"]
    Prefs --> Codec["NVS storage adapter"]
    Control --> Rules["coffee_control_flow_settings.py"]
    Bridge --> Rules
    Prefs --> Rules
    Codec --> Rules
    Bridge --> Driver["Native driver"]
    Codec --> Flash["Versioned NVS records"]
```

Move the shared defaults, field bounds and learning-state rules into
`coffee_control_flow_settings.py`. Let adapters retain their boundary-specific
work. The native bridge translates arguments and errors. The NVS codec upgrades
older records before validating current values. Specify how each entry point
handles extra fields in learning state. The control normalizer accepts a native
snapshot with additional fields, while the write adapter expects an exact set.
Keep validation on submission and restore. The brew loop continues consuming
admitted settings. [Control update](../firmware/coffee_control_pump_flow.py) ·
[Configuration defaults](../firmware/brew_temperature_config.py)

**Acceptance.** Changing a shared bound should require one Python rule edit.
The [browser form](../web/app-source/control-renderers.js) and
[native admission checks](../firmware/native_transport/pump_strength_status.h)
still enforce their own interface contracts.
Restoring a version 6 record should supply the missing handoff pressure and
preserve both calibration tables and learning. A failed or uncertain save must
still report the earlier native acceptance and preserve request deduplication.
The existing tests exercise these cases. [Native driver integration](../tools/test_native_driver_integration.py) ·
[NVS round trip](../tools/test_brew_temperature.py)

## 2. Make the recipe projection reusable inside SQLite reads

Adding pressurized bloom in `335b6c08` changed 41 files including tests and
documentation. The diagram follows the new Victoria recipe field. Each branch
has a legitimate reason to know its meaning. The expensive part is remembering
the field's position in several representations.

```mermaid
flowchart TD
    Editor["Recipe editor"] -->|named JSON fields| Route["HTTP recipe route"]
    Route -->|ordered arguments| API["Python recipe create or revise"]
    Workspace["Recipes workspace area"] --> API
    API -->|positional native call| Binding["MicroPython binding"]
    Binding -->|queued recipe write| Revision["SQLite recipe revision"]
    Revision -->|selected recipe snapshot| Brew["Native brew and pump policy"]
    Revision -->|join on captured revision| History["Shot history read and JSON"]
    Revision -->|recipe detail| View["Recipe presentation"]
```

The HTTP route constructs an ordered argument list. The native binding reads
offsets from it. In storage, recipe revision and recipe list reads pass column
numbers to `read_recipe`. Shot detail decodes recipe fields again inside
`select_shot_row`, with pressurized-bloom duration at column 43. The new
44-column projection exceeded a configured limit of 43. The repository
restored history reads (`264542df`), then removed that local limit
(`865f94c0`). The remaining maintenance cost is the positional mapping.
[HTTP route](../firmware/connection_routes_machine.py) ·
[Binding](../firmware/native_transport/coffee_uart_recipe_api.inc.h) ·
[Recipe revision read](../firmware/native_transport/shot_store_recipe_revision.inc.hpp) ·
[Shot read](../firmware/native_transport/shot_store_shot_reads.inc.hpp)

**First cut.** Give the store one ordered fragment of SQL for recipe fields
and a matching row decoder. Use that pair in the recipe library reads and in
the shot-detail join, passing a starting column when necessary. Keep each
query's choice of revision explicit. This change is private to the storage
owner and can ship with the current HTTP, workspace and native call signatures.

**Acceptance.** Save a Victoria recipe, record a shot, revise the bloom
duration, then read the old shot and the new recipe. Each should return its
own duration. Exercise a migrated database, list and detail reads, and the
existing storage budgets. The real SQLite witness already checks that a shot
keeps its 2.5-second duration after a revision changes it to 1.5 seconds.
The staged-recipe compiler and native pump
tests cover a separate concern and can evolve independently. [Store witness](../tools/native_transport/test_shot_store.cpp) ·
[Host runner](../tools/test_shot_store.py) · [Staged profile witness](../tools/test_recipe_profiles.py)

## 3. Give browser shot history ownership of selection

Opening a bookmarked shot illustrates where the browser's module boundaries
leak. Routing writes the linked and selected IDs and advances request
generations. The shot picker and date filter also change selection. Leaving
the view invalidates outstanding work, and the comparison loader checks those
same generations before painting. The URL-routing change (`59d49f52`) had
to edit the router, dashboard, shot history and recipe/wake navigation.
[Dashboard wiring](../web/app-source/dashboard.js) · [History](../web/app-source/shot-history.js) ·
[View navigation](../web/app-source/recipe-wake-view.js) · [Comparison](../web/app-source/recording-comparison.js)

Let the existing shot-history owner perform the transitions for opening a
link, selecting a shot, changing the filter and leaving history. Each transition
updates the IDs and invalidates the appropriate outstanding reads together.
The router translates URLs, the picker handles input, and the loaders ask
history whether their result is still current. This puts the rule “which shot
may this response paint?” in one place. Exercise an older bookmark outside the
date filter, back/forward navigation and a late comparison response after the
user leaves the view. [Browser integration scenarios](../tools/test_browser_app.js)

## Where to go next

| When working on… | Bounded improvement and how to verify it |
| --- | --- |
| Native telemetry | `data_plane.cpp` includes 50 private implementation files. They improve navigation, but share the translation unit and its state. One concrete seam is Gicar egress framing. Today it takes all of `TelemetryState`, and the host witness assembles C++ by slicing between named neighboring functions. Give frame assembly and reset a fixed-size parser state. Let telemetry apply the resulting frame or gap to the recorder and cleaning logic. Compile the parser into the existing edge/gap witness, keeping the same task, queue and lock. [Parser](../firmware/native_transport/data_plane_gicar_egress.inc.hpp) · [Gap effects](../firmware/native_transport/data_plane_telemetry_cleaning_edges.inc.hpp) · [Witness](../tools/test_shot_storage_pipeline.py) |
| Workspace discovery | `Workspace._build_framework` declares twelve areas, including conditional ones, in the same Python module as the code worker and request journal. Move a related group such as recipes and shots, including their descriptions and source references, into a publication module. The root can register it with the services present at startup. Verify discovery, execution identity and bounded source inspection with the advertised references. The raw checkout's 72,045-byte `workspace.py` exceeds the 65,536-byte reader limit even for a one-character slice. Its 54,258-byte release source fits after build-time indentation compaction. [Area declarations](../firmware/workspace.py) · [Reader](../firmware/workspace_framework.py) · [Packaging](../tools/build_release_bundle.py) |

The first three changes affect settings admission, stored reads and browser
navigation respectively. They can be judged by behavior at those interfaces.
The telemetry change also touches a recurring native path. Use the existing
host edge/gap scenarios and compare matched device workloads before drawing a
timing conclusion. This review used source, Git history and focused host
witnesses. Hardware timing and physical shot behavior remain outside its evidence.
