# Architecture review

This review records the baseline at `e4bce377`. The current
[architecture map](architecture.md) describes the implementation that followed.
Its pump diagram shows which observations a shot close consumes. Its recipe
diagram follows a script-defined pressure and bloom policy into native
execution. [Pump control](architecture.md#components) ·
[Runnable policy example](staged-recipes.md#script-authored-profiles)

**Use MicroPython to author brew policy and native code to execute it.**
Coffee already does this for staged recipes. Extend that path first. A C++
application owning startup and hosting the VM is a separate investment. Its
strongest justification here would be keeping stock forwarding available
while the scripting environment starts or restarts.

The immediate maintenance priority is to remove checks that block a valid
action. The previous review treated the pump's whole-snapshot check as a
strength and ranked deduplicating settings validation first. The failures
below change that ranking. This assessment covers controller source
`e4bce377` and the documentation baseline `bf8cb794`.
[Current runtime and module map](architecture.md#architecture-overview)

## What the safeguards actually do

| Case and evidence | Decision |
| --- | --- |
| **A lost settings response blocks the next edit.** In a host run of the production browser client, a write on runtime A lost its response. The client read current settings from restarted runtime B, kept A's request pending, requested further reconciliation and refused a distinct edit on B. | **Remove the block on new work.** Retire the pending request for A as outcome unknown, stop polling for its receipt, and allow an explicit new write against B's current revision. Never automatically resubmit A's write. A submitted operation and a user's next edit have different lifetimes. [Flow client](../web/app-source/control-clients.js) · [Polling](../web/app-source/dashboard.js) |
| **A new recipe draft becomes unsavable after restart.** The editor binds even a never-submitted draft to the boot where it was created. With the same controller restarted, Save is disabled and the user is told to reopen a recipe that has never been saved. A production-module host run reproduced this with zero POSTs. | **Remove boot identity from unsent draft content.** Bind the first submission to the current controller. For a draft editing an existing recipe, retain the text and compare its stored recipe revision on save. A job that was actually submitted still belongs to the original runtime. Keep controller choice explicit if the user switches machines. [Recipe editor](../web/app-source/recipe-library.js) · [Revision comparison](../firmware/native_transport/shot_store_recipe_api.inc.hpp) |
| **A generic gap inhibited weight stopping.** On an earlier firmware a 40 g target shot ended at 47.30 g. A separate probe on the same build found eight newer-than-snapshot timestamps in 45 polls with zero cursor loss. The failed shot recorded only the generic gap reason. In another fix, `e997f7fc` removed a startup-tare ID match from weight stopping. | **Keep each input check local to the decision that needs it.** A new tare receipt can matter to tare confirmation while fresh weight remains usable for the admitted shot. History write failure has no authority over the pump. The production-linked regression requests one stop at 40.00 g after startup tare and rejected history samples. [Device evidence and its limits](../evidence/control/20261026-output-stop-input/README.md) · [Cutoff regression](../tools/test_shot_output.py) |
| **A stopped owner can leave an outstanding output, and a live owner can miss a renewal.** Expiry releases a held native output in the host witness. In a recorded device failure the button lease expired after management work displaced the scheduled brew cycle. Renewal also used to wait for unrelated UART command drainage. | **Keep the wire owner's ability to release a retained override.** Delete dependencies on unrelated work, as the renewal fix did. A native-owned plan should finish or cancel through the native executor even while Python is busy. The incident supports that behavior. It supplies no calibration for a universal 500 ms lease on every kind of operation. [Incident and renewal design](lease-renewal-20261104.md) · [Native control witness](../tools/native_transport/test_control_core.c) |

Shot identity has a narrower, defensible use. A delayed preinfusion stop frame
for an old shot can reach an owner already controlling the next one.
`c0628e0c` checks the shot at that handoff. The regression exercises the
two-shot ordering. This is a reason to compare the shot ID at output
execution, independent of how often the pressure sensor publishes.
[Control core](../firmware/native_transport/control_core.c) ·
[Two-shot witness](../tools/native_transport/test_control_core.c)

### The pump commit check can discard useful work

The brew task copies shared state, calculates outside the data-plane lock,
then compares command state **and** pressure and scale measurement fields.
The existing host witness republishes the same pressure value with a new
sequence. The pending pump step is rejected and succeeds on the next attempt.
A newer manual override is a reason to discard an old drive command. An
additional pressure sample at the same value leaves the identity of the
completed shot intact. [Snapshot comparison](../firmware/native_transport/brew_observations.hpp) ·
[Commit boundary](../firmware/native_transport/data_plane_brew_api.inc.hpp) ·
[Interleaving witness](../tools/test_shot_storage_pipeline.py)

One calculation also closes the previous shot's flow-learning state. It
prepares a completion result and clears the working shot identity. Publication
of that result happens later, inside the conditional pump commit. If the
commit loses the race, the retry can complete the pump transition after the
identity needed to announce learning completion has already been consumed.
[Calculation](../firmware/native_transport/brew_pump_decision.cpp) ·
[Completed-fit consumer](../firmware/coffee_control_pump_flow.py)

**Host reproduction.** Both runs fed 32 synthetic observations through the
production learner and started shot close with a current snapshot. The
interleaved run used the existing lock-release hook to republish pressure
at 1,000 mbar with sequence 6 in place of 5 after the copy. The first commit
was rejected and the retry closed the pump state. A read of the completed
fit for the shot and revision then failed. The control run returned all 32
observations and woke the consumer once. The interleaved run produced zero
wakes. This establishes loss of a usable result under a simulated ordering.
Its frequency on the machine is unknown.

**Change the unit of commit.** Keep the completed fit and shot identity
available until the learning owner can consume them for the matching revision.
Use command ownership to decide whether to apply a proposed drive. Use the
observation a particular control decision depends on to decide whether to
recalculate it. Exercise shot end with a coincident sensor update, then retry.
Also race the drive result with manual override and stop. These cases should
have different outcomes. A bench trace can establish how often normal sample
turnover costs a cycle. The host interleaving establishes that the paths exist.

## MicroPython as a policy engine

The CoreS3 already enters through native ESP-IDF/UIFlow code, which creates the
VM task and runs frozen Python. Python reads the hardware profile, composes
the services, starts the data plane and supervises when UART forwarding starts.
Once running, native workers forward UART traffic and execute brew control.
VM soft reset currently calls native cleanup that stops forwarding and revokes
brew control. That coupling is a design choice visible in code.
[Pinned runtime](../firmware/runtime.json) · [Boot patch](../firmware/native_transport/uiflow-ota-main.patch) ·
[Python startup](../firmware/main.py) · [Reset hook](../firmware/native_transport/uiflow-machine-uart.patch) ·
[Cleanup](../firmware/native_transport/coffee_uart_system_api.inc.h)

```mermaid
flowchart TD
    subgraph Today["Current startup"]
        direction TB
        IDF["UIFlow native entry"] --> VM["MicroPython VM"]
        VM --> Main["Python application and profile"]
        Main -->|starts| Wire["Native forwarding"]
    end
    subgraph Option["Native-host option"]
        direction TB
        Host["Native application host"] --> Profile["Read hardware profile"]
        Profile -->|starts| Proxy["Native forwarding"]
        Host --> Scripting["Single MicroPython VM"]
        Scripting -->|attaches to running owner| Proxy
    end
```

**Proposed division of work.** A trusted Python function can express a recipe
using ordinary Python and return its stages, targets and exit conditions.
At save or activation, the existing compiler can pack a plan. The native
executor owns a copy for the run, reads live sensors and applies it. A script
edit affects the next activation. A manual stop goes directly to the running
owner. This lifetime is what lets native code execute a policy after the
function that defined it returns.

Giving the executor an immutable plan for one shot also removes reasons to
check things. A later library edit cannot change that copy. The stage executor
can use the admitted values throughout the shot. Ownership still matters at a
real handoff, such as a manual stop superseding an outstanding drive command.
Keep that decision where the actuator command takes effect. An interpreter
change on its own buys none of this.

```mermaid
flowchart TD
    Script["MicroPython policy function"] -->|stages, targets, exits| Compiler["Existing recipe compiler"]
    Compiler -->|once at activation| Plan["Native-owned plan for this run"]
    Plan --> Executor["Native brew executor"]
    Inputs["Pressure, scale and machine observations"] --> Executor
    Stop["Manual stop"] --> Executor
    Executor -->|duty, drive or stop| Output["UART and DimmerLink owners"]
    Executor -->|observations and results| View["Python workspace and views"]
```

| Design choice | Judgment |
| --- | --- |
| **Python returns a plan, native executes it.** | **Adopt for recipe policy.** Existing Python compiles staged definitions into a fixed-layout program. C++ interprets stage transitions and feedback against live observations. Try a trusted policy function that composes existing stages differently according to the recipe. That should require only a script edit. A genuinely new feedback algorithm or sensor still needs a native primitive. The compiled thermal plugin is a separate existing extension for native algorithms. [Compiler](../firmware/recipe_profiles.py) · [Stage executor](../firmware/native_transport/brew_profile.hpp) · [Thermal plugin](native-brew-algorithms.md) |
| **Python returns a new action each control tick.** | **Use for experiments that can tolerate late decisions.** This offers arbitrary feedback logic but makes VM scheduling part of actuator timing. On a historical ready-screen workload a requested 50 ms Python sampler interval had a 271 ms median and a 1,097 ms p99. That measured the application scheduler while the machine waited. A proposed dedicated VM task would need its own active-shot measurements before it could take over the 200 ms brew loop. [Measurement and workload](lease-renewal-20261104.md) |
| **A native application boots and owns a single MicroPython VM.** | **Defer the boot inversion until independent forwarding is a concrete requirement.** Upstream supports embedding. Coffee already pays for and integrates a VM with the CoreS3 board, networking, frozen modules and workspace. Reuse that port. Moving the entry point alone would leave soft-reset cleanup and runtime identity coupled to the machine. A second VM adds heap and binding work without helping plan execution. [Upstream embedding example](https://github.com/micropython/micropython/blob/master/examples/embedding/README.md) · [Runtime identity handling](../firmware/native_transport/data_plane_identity_api.inc.hpp) |

**What worked on the host.** A small arm64 C++ program embedded the pinned
MicroPython core, executed Coffee's production `compile_definition()` on a
two-stage recipe, and copied the 2,756-byte result into native storage. It
then deinitialized the VM. The production C++ validator accepted the copy,
and `brew_profile_step()` produced the following decisions from a synthetic
clock. This tests the lifetime and format of the handoff. Board boot, hardware
output and control timing require separate evidence.

| Elapsed | Native decision after VM shutdown |
| --- | --- |
| 0 s | Enter the first stage at 20% drive target. |
| 2 s | Ramp to 40%. |
| 4 s | Advance to the second stage at 70%. |
| 6 s | Finish the plan. |

**First integration.** Expose the existing `recipe_profile_save` operation
through the recipes workspace area. The bounded HTTP handler already reaches
that operation. The workspace currently publishes scalar create/revise
methods. A trusted script could then submit its generated definition as a
normal recipe revision and select it through the existing API. That is enough
to try editing policy without reflashing. Freezing a Python function into the
firmware would still tie edits to the release cycle. Installing persistent,
arbitrary startup scripts would be a separate feature.
[Workspace publication](../firmware/workspace.py) · [HTTP save path](../firmware/connection_routes_machine.py) ·
[Profile save adapter](../firmware/native_transport_recipes.py)

**Two independent experiments would settle the remaining questions.**

1. **Can a brewing change ship as a script edit?** Have a policy function
   produce two stages with a pressure exit and a timed bloom. Replay pressure
   and time across both transitions after the function returns. Compare the
   executed targets, phase times and manual-stop behavior against the intended
   recipe. Count the native and storage files that actually needed an edit.
   The existing browser-import-through-native test is a starting point. If
   the next useful recipe needs another native opcode for every rule, the
   current plan format is buying little extensibility. [Profile witness](../tools/test_recipe_profiles.py)
2. **Does native startup earn its cost?** Bench one concrete capability:
   continuous stock forwarding across a VM restart on a configured inline
   profile. Let a native owner start the wire from the admitted profile, keep
   its own machine lifetime and detach VM-scoped overrides on reset. Python
   can reattach to that owner with a new workspace identity. Pass native-owned
   values across this boundary so the native run holds no references into
   the old VM heap. Compare startup-to-first-forward, missing bytes,
   wire latency under traffic, and free internal RAM/largest block against the
   present build. Check the disabled profile and OTA confirmation separately.
   Continuing an active custom shot across reset is a different product
   decision. Establish stock continuity first. [UART profile and startup](../firmware/main.py) ·
   [OTA health contract](../firmware/ota_health.py)

## Local changes that still pay off

**Target-flow validation.** Consolidate defaults and Python field rules in
`coffee_control_flow_settings.py`. Parsing an external request, migrating an
old NVS record and constructing the native ABI arguments have different jobs.
Pass admitted settings between them without repeating the same checks at
every internal call. Keep errors meaningful for independently callable entry
points. The version 6 migration already exercises restoration of the missing
handoff pressure with calibration and learning intact. Fixing the browser
lockout above takes priority. [Rules](../firmware/coffee_control_flow_settings.py) ·
[NVS codec](../firmware/brew_temperature_storage.py) · [Integration tests](../tools/test_native_driver_integration.py)

### Make the recipe projection reusable inside SQLite reads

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

### Give browser shot history ownership of selection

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

Prioritize the two browser lockouts and the learning-completion race. Try
script-authored plans in the existing runtime before undertaking boot or
storage changes for that purpose. The cases above support decisions about
specific checks. Estimating the proportion worth keeping across the project
would require an inventory and evidence for the rest.
