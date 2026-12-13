# Architecture

## Project Overview

Coffee runs an M5Stack CoreS3 proxy between a Lelit Victoria's LCC interface
and Gicar power/I/O board. It forwards machine communication, records shots,
and can intervene through bounded heater, pump and button controls. The original
machine electronics remain part of the control system. Software pass-through
requires the CoreS3 to run; it is not an electrical bypass.

The product has a native data/control runtime, a MicroPython application, a local
touchscreen, and a browser workspace for monitoring and analysis. SD holds
recordings, recipes and update images; NVS and internal flash hold configuration
and release state. This map describes checked-in source, not the firmware
currently running on a particular board or its physical acceptance.

Use the [project overview](project-summary.md) for hardware context and
[project vocabulary](vocabulary.md) for workspace terminology. A **workspace**
is an interactive runtime environment; an **area** groups its functionality.
Neither term implies a separate process or a Python module.

The [architecture review](architecture-review.md) records the reproduced
failures and the alternatives considered for executing script-authored policy.

## Contents

- [Architecture overview](#architecture-overview)
- [Boundaries and invariants](#boundaries-and-invariants)
- [Repository mapping](#repository-mapping)
- [Components](#components)
- [Data and control flow](#data-and-control-flow)
- [Public surfaces](#public-surfaces)
- [Extension points](#extension-points)
- [Testing and verification](#testing-and-verification)
- [Change management](#change-management)
- [Architecture discussion](#architecture-discussion)

## Architecture Overview

One main firmware image combines the native FreeRTOS owners with the pinned
UIFlow MicroPython runtime. Native UART workers forward independently of
Python. Native telemetry decodes observations and publishes machine and shot
state. Native control consumes qualified inputs and executes bounded output
handoffs. A storage worker handles SD work, while a display worker presents
frames. Python composes these services and exposes their bounded operations.

[Worker startup](../firmware/native_transport/data_plane_startup.inc.hpp)
reserves queue buffers and task state before starting the storage worker.
If startup fails, it releases only resources that no running worker owns.
Sensor producers can see the telemetry queue only after that handoff.

The browser connects directly to the controller over HTTP. Its page renders
prepared state and charts; a Web Worker owns analysis and shared JavaScript
code execution. A host MCP adapter offers generic connection and code execution
against the controller and browser. A separate recovery application installs
and restores the main firmware.

```mermaid
flowchart TD
    Browser["Browser page and analysis Worker"] <-->|HTTP| Python["MicroPython services"]
    Agent["Host workspace adapter"] <-->|controller workspace| Python
    Agent <--> Browser
    Python <-->|operations and snapshots| Native["Native runtime"]
    LCC["Factory LCC"] <--> UART["Native UART forwarding"]
    UART <--> Gicar["Gicar board"]
    UART -->|bounded capture| Native
    Native -->|claims and commands| UART
    Sensors["BLE scale and Port-A pressure input"] --> Native
    Native -->|requested drive| Pump["DimmerLink"]
    Native --> Screen["CoreS3 display"]
    Native <-->|storage worker| SD["microSD"]
    Recovery["Separate recovery image"] <-->|staged firmware| SD
```

The arrows show principal control and data relationships. The UART workers run
in the main image alongside the other native owners. Recovery boots separately
and mounts the card itself.
Native components share an address space, and Python code is trusted. The
boundaries provide ownership and scheduling separation, not memory isolation.
Runtime pins and build features live in [runtime.json](../firmware/runtime.json).

## Boundaries And Invariants

These are contracts of the current implementation. Some serve different
callers and lifetimes. See the [safeguard assessment](architecture-review.md#what-the-safeguards-actually-do)
before carrying a check over to a new owner.

- **Forwarding owns the wire.** Python never forwards bytes or supplies a
  per-frame callback. Observation overload drops and counts capture data rather
  than blocking forwarding. Generated commands and overrides still share native
  UART arbitration; independence from Python does not mean zero added latency.
  See [transport acceptance](transport-budget.md) and
  [control extension](python-control-extension.md).
- **Signal authority expires.** Native claims, runtime/epoch identity, input
  freshness and finite leases constrain intervention. Calculation and execution
  are separate: a retained heater duty executes on outgoing command candidates
  between sensor updates. Cancellation or expiry clears the claimed signal
  override; a DimmerLink setting has its separate pump-owner lifecycle.
- **Storage has one runtime owner.** Native SD work and SQLite belong to the
  storage worker. Forwarding, Python HTTP handlers and display composition do
  not issue shot SQL. Queue admission is not durable completion. Recording loss
  can discard history while live control continues with its own input checks.
  [Completed-shot contracts](completed-shot-transactions-plan.md) and
  [coherent stop inputs](output-stop-input-plan.md) own those behavioral rules.
- **Views consume owned state.** Browser and touchscreen use prepared machine
  and task-view state. They submit operations to services rather than creating
  another machine, recipe or actuator authority. Ordinary browser operations
  require no token entry; recipe editing remains available during shots.
- **Code execution has explicit identity.** Controller Python and browser
  JavaScript each have one shared default context. Request journals and result
  handles are bounded and volatile. A lost response requires reconciliation of
  the exact request; an unknown outcome never authorizes automatic replay.
  Disconnect does not undo effects, and neither runtime promises hard cancel.
- **Configuration and releases have distinct identities.** Configuration
  revisions fence stale updates; runtime identity fences reboot-sensitive
  objects. A release identity binds native firmware to embedded Python and
  browser assets. Editable extracted sources can subsequently differ from the
  original bundle. Credentials remain outside public release payloads.
- **The supported target is narrow.** Board profiles and the pinned CoreS3
  runtime define available UARTs, pins and native features. The checked-in
  [hardware profile](../firmware/hardware.json) is executable configuration,
  not proof of electrical compatibility. Recovery and firmware installation
  interrupt software forwarding; they provide no machine-command service.

## Repository Mapping

Paths below describe current placement. Dependency constraints summarize the
ownership rules above; they do not prescribe one file per workspace area.
The [source navigation guide](source-layout.md) maps the private native units,
Python service modules and authored browser sections to their responsibilities.

| Source boundary | Responsibility and dependency direction |
| --- | --- |
| [firmware/native_transport/](../firmware/native_transport/) | Native wire, control, telemetry, BLE, storage and rendering owners. Timing-sensitive paths stay independent of Python, HTTP and browser work. |
| [firmware/main.py](../firmware/main.py) and application Python modules | Compose native owners, manage configuration and jobs, and prepare interfaces. Use the native adapter rather than opening a second machine or SD owner. |
| [firmware/native_transport.py](../firmware/native_transport.py) | Typed Python bridge to native operations, snapshots and receipts. |
| [firmware/connection.py](../firmware/connection.py), [http_server.py](../firmware/http_server.py), [workspace.py](../firmware/workspace.py) | HTTP admission/routing, controller code execution and domain workspace facade. Domain meaning remains in application/native services. |
| [web/app.js](../web/app.js), [app-source/](../web/app-source/), [analysis-worker.js](../web/analysis-worker.js) | The page entry imports feature modules. Views own editing and presentation state. The analysis Worker runs code and queries the controller. |
| [tools/workspace_mcp.py](../tools/workspace_mcp.py), [workspace_client.py](../tools/workspace_client.py), [browser_workspace.py](../tools/browser_workspace.py) | Host connection and execution adapters. Discover areas through code rather than adding domain MCP tools. |
| [firmware/recovery/](../firmware/recovery/), [firmware/ota/](../firmware/ota/) | Separate native installer and stable Python release loader. Neither implements normal machine policy. |
| [tools/](../tools/) | Build, deployment, diagnostics, fixtures and host witnesses. These adapt or verify production boundaries; they are not runtime control owners. |
| [docs/](./) | Design, contracts, and setup guides. |

## Components

### Native machine and control runtime

The wire owner and control core preserve traffic and arbitrate interventions.
Their public joins are bounded commands, claims, snapshots and receipts, rather
than Python callbacks. Protocol framing and signal meaning live beside native
execution; Python protocol helpers support inspection and experiments.
The concrete boundaries are [coffee_uart.c](../firmware/native_transport/coffee_uart.c),
[transport_core.c](../firmware/native_transport/transport_core.c) and
[control_core.c](../firmware/native_transport/control_core.c).
The MicroPython bindings translate arguments and return values. The
[native UART control service](../firmware/native_transport/coffee_uart_control_native.inc.h)
performs each authority or ledger operation and copies its result while the
relevant native state is locked.

The [brew task](../firmware/native_transport/brew_runtime.c) owns the loaded
algorithm and its state. Its trusted native plugin
computes PID/feedforward output; the native executor applies the retained duty.
The native runtime applies the optional heat schedule around the ABI v1 plugin
step; the plugin configuration bytes stay unchanged. Python manages schedule
settings and plugin lifecycle. Replacement occurs between calls and leaves
control disarmed. A plugin is not sandboxed: an expired lease can release output
authority, but cannot make arbitrary native code safe.
See [native algorithm lifecycle](native-brew-algorithms.md) and
[temperature control](brew-temperature-control.md) for the interfaces and model.

Pump strength has one native DimmerLink hardware owner in
[data_plane.cpp](../firmware/native_transport/data_plane.cpp) (`pump_strength_task`), with state,
flow calculation and SET/ACK transactions factored into
[pump_strength_state.hpp](../firmware/native_transport/pump_strength_state.hpp),
[pump_flow_controller.hpp](../firmware/native_transport/pump_flow_controller.hpp),
[pump_flow_model.hpp](../firmware/native_transport/pump_flow_model.hpp)
and [pump_strength_transaction.hpp](../firmware/native_transport/pump_strength_transaction.hpp).
Every 200 ms the brew task passes one observation snapshot and its reusable
PSRAM scratch to the [pump calculation](../firmware/native_transport/brew_pump_decision.cpp).
The calculation runs outside the data-plane lock. The commit checks the pump
command generation, desired generation, override, shot identity and settings
revisions under the lock. A live drive decision also checks its sensor inputs.
Closing a shot checks the shot lifecycle, brew inputs and stop handoff.
Pressure or scale updates can arrive during close without delaying publication
of the completed fit. The commit preserves worker acknowledgements and edits
to the next recipe. The recorder and display read the resulting
[shot progress](../firmware/native_transport/shot_progress.hpp).

```mermaid
flowchart TD
    Snapshot["Copy observations and pump state under lock"] --> Decision["Calculate outside lock"]
    Decision --> Fit["Hold fit for completed shot and revisions"]
    Decision --> Check{"Command and inputs current?"}
    Check -->|No| Retry["Recalculate pump transition"]
    Check -->|Yes| Apply["Apply pump transition"]
    Apply -->|matching shot ends| Publish["Publish fit and wake learner once"]
    Fit --> Publish
```

A single [observation owner](../firmware/native_transport/brew_observations.hpp)
publishes the brew inputs, pump measurements and stop-run snapshot. The
live shot summary stays in the native status record. Display, sound and
pump-control readers obtain their fields under the same data-plane lock.

Native code collects eligible observations during the shot. Afterward,
[PumpFlowControl](../firmware/coffee_control_pump_flow.py) fits drive response,
pressure attenuation and scale delay over a bounded history via
[flow_learning.py](../firmware/flow_learning.py). The native owner checks
the shot identity and settings revision before accepting the result.
See [calibrated pump flow control](pump-flow-control.md) for the model,
calibration actions and tuning points.
Routine adjustment sends the latest desired level and consumes its ACK; it
does not require a GET readback. After a missing SET acknowledgement, the same
worker automatically retries the latest target with bounded backoff while
keeping output uncertainty visible until an ACK. Retries do not reset the
dimmer or energize the pump relay. Desired/reported levels are not measured
pump power.

### Observations, recipes and shot persistence

Native telemetry in [data_plane.cpp](../firmware/native_transport/data_plane.cpp)
(`telemetry_task`) derives machine transitions, owns the
[live recorder](../firmware/native_transport/shot_recorder.cpp), and
combines machine, scale and pressure observations. BOOKOO BLE acquisition
supplies timestamped readings and connection-generation information. The
SEN0257/Unit ADC reader is scheduled through the existing native Port-A I2C
owner, shares its I2C_NUM_0 handle with DimmerLink, and submits bounded pressure
events to telemetry. It suspends when UART owns GPIO1/2. Receive time,
measurement freshness, shot membership and persistence completion have
different meanings; they must not be inferred from an HTTP polling instant.
Recorded heat describes outgoing requests admitted to the UART FIFO, not
measured electrical heater power.

The Gicar egress parser retains at most one reply frame across UART chunks.
Telemetry consumes its frame and gap events and owns their effects on the shot
timer, recorder and cleaning cycle. [Gicar framing](../firmware/native_transport/gicar_egress_parser.hpp) ·
[Telemetry handoff](../firmware/native_transport/data_plane_gicar_egress.inc.hpp)

Recipes have immutable revisions. For a staged recipe,
[recipe_profiles.py](../firmware/recipe_profiles.py) validates the definition
and packs a bounded program at save time. The
[pump decision](../firmware/native_transport/brew_pump_decision.cpp) interprets
its stages during a native brew request. A draft can retain its imported
source for review. [ShotRecipes](../firmware/native_transport/shot_recipes.hpp)
keeps the editable selection separate from the revision pinned at request time.
Starting the recorder consumes that pending request while the controller keeps
its execution identity. A factory-initiated shot observed with a staged recipe selected is
recorded as Unspecified. See [staged recipes](staged-recipes.md) and the
[shot-start owner](../firmware/native_transport/data_plane_shot_state.inc.hpp).

A trusted workspace script can submit its stage definition through
`workspace.area("recipes").profile_save(...)`. The compiler runs when the
revision is saved. A brew request captures the selected revision, and the
pump owner takes its program when execution starts.

```mermaid
flowchart TD
    Script["MicroPython workspace script"] -->|recipes.profile_save| Compile["Validate and pack stages"]
    Compile --> Revision["Stored recipe revision"]
    Revision -->|selected at brew request| Run["Native pump decision"]
    Sensors["Pressure, scale and clock"] --> Run
    Stop["Manual stop"] --> Run
```

The script example uses a pressure exit followed by a timed bloom. The
workspace pilot replays the resulting program through the native decision code.
[Script example](staged-recipes.md#script-authored-profiles) ·
[Workspace pilot](../tools/test_workspace_recipe_pilot.py)

Library, selected-recipe and shot-detail reads share the ordered recipe fields
and row decoder. Each query chooses its revision. History joins the revision
captured by the shot, including after a recipe is revised or archived.
[Recipe projection](../firmware/native_transport/shot_store_recipe_projection.inc.hpp) ·
[Shot reads](../firmware/native_transport/shot_store_shot_reads.inc.hpp)

The [storage worker](../firmware/native_transport/data_plane_storage_worker.inc.hpp)
owns the [database handle and query buffers](../firmware/native_transport/shot_storage.hpp).
Queries, recipe loading and thermal fitting run serially in one PSRAM workspace.
The worker uses
[shot_store.cpp](../firmware/native_transport/shot_store.cpp)
to spool machine, scale and pressure events during a shot and import a qualified
completed recording in one SQLite transaction after closure, including any
scale tail. Pressure remains bounded to the machine interval and uses its own
typed SQLite event table and page; it does not change machine or scale quality.
It does not hold a shot SQL transaction across brewing. Unfinished spool
contents are not reboot-replayed. Raw UART JSONL is a separate diagnostic
record and cannot reconstruct the complete recipe/scale/pressure shot.

See [shot recording](shot-recording.md), [scale recording](scale-recording.md)
and [pressure recording](pressure-recording.md) for stored meaning and
adaptation constraints, plus [temperature learning](temperature-learning.md).

### Python supervision and configuration

[main.py](../firmware/main.py) is the composition root. It initializes the native
transport, control and machine-data services, installs initial configuration
before starting the data plane, and starts management, UI and networking.
Display initialization failure does not prevent UART/controller startup.

Startup passes the same service instances to the HTTP routes and the controller
Workspace. [ControlService](../firmware/coffee_control.py) owns the worker and
queue for manual commands, flow calibration and output-stop settings changes.
[ManualControl](../firmware/coffee_control_manual.py) owns sessions, signal
claims, leases and manual request receipts.

The target-flow settings module owns defaults, field admission and posterior
validation. The control queue owns a validated copy of each submitted edit.
The consumer checks the runtime and expected revision when it applies the edit.
NVS adds version migration and readback reconciliation. The native
adapter packs admitted values in ABI order. [Flow settings](../firmware/coffee_control_flow_settings.py) ·
[NVS storage](../firmware/brew_temperature_storage.py)

[PumpFlowControl](../firmware/coffee_control_pump_flow.py) owns flow learning,
active settings and calibration sessions. Both use the control worker's API
lock. For an output-stop settings update, the worker matches the completed
save to its pending token and revision before applying it. The
[OutputStopPolicy](../firmware/shot_output.py) admits each shot's frozen runout,
delay and learned correction, retains learning provenance, and observes native
results for display and completed-shot learning. The brew task reads coherent
stop inputs and current scale state, computes the existing prediction in
[C++](../firmware/native_transport/brew_output_stop_decision.cpp), and makes the
stop decision at its 200 ms cadence. It repeats the input read at a threshold
crossing, then uses the existing native weight-stop executor and authority
checks. Python polling neither calculates the live threshold nor requests the
automatic stop. Disabling the setting disables the admitted native decision;
reenabling waits for fresh idle before admitting another shot.
Python does not run the production brew PID. The trusted workspace code worker
is separate from this control worker and from the HTTP event loop.

[BrewTemperatureService](../firmware/brew_temperature.py) owns versioned NVS
brew, steam and preheat settings and manages the native algorithm.
[ControllerPreferences](../firmware/controller_preferences.py) owns the display
rotation, graph, output-stop and target-flow preferences and their save receipts.
Both use one storage worker. It checks for pending changes under the existing
lock before sleeping and writes the NVS records outside the control
owner's locks.

```mermaid
flowchart LR
    Interfaces["HTTP and Workspace"] --> Control["ControlService"]
    Control --> Manual["ManualControl"]
    Control --> Flow["PumpFlowControl"]
    Control --> Stop["OutputStopPolicy"]
    Interfaces --> Preferences["ControllerPreferences"]
    Display["Display UI"] --> Preferences
    Flow --> Preferences
    Control -->|save output-stop settings| Preferences
    Preferences --> Storage["Settings storage worker"]
    Thermal["BrewTemperatureService"] --> Storage
```

The native brew task owns the shared heater claim and selects
the shot plugin or raw-target steam PID from fresh mode inputs; Python does not
run either production PID. Telemetry resets the idle drive to 100% on steam
entry through the DimmerLink worker. The native UART path handles the
held-water pump and valve commands during steam.
Persisted preferences are distinct from active authority: restoring an enabled
preference does not restore a stale claim or bypass native freshness checks.
The module also retains compatibility Python controller code; production
bootstrap requires the native algorithm path.
The shared native module loader reads embedded image assets or custom SD files
and uses the same ELF relocation, symbol lookup and unload lifecycle for both.
The brew algorithm defaults to `controller/brew/algorithm.so` in the running
image on every boot and ordinary reload. A custom `/sd/modules/brew/algorithm.so`
is loaded only by an explicit management request and is active until reboot or
replacement. Reflash therefore restores the image module. Staged SD files do
not influence startup, and source selection is never persisted. There is no
image-to-SD materialization or firmware cache purge.

The settings storage worker persists target-flow settings and learning data in
NVS. Settings include the measured flow and pressure tables, model parameters,
scale response delay, handoff pressure and maximum pressure. Versioned reads
migrate older records. Saved preferences restore before machine forwarding starts.
The control owner runs each calibration only on its explicit browser action and
replaces the corresponding completed result column. It queues learned parameter
persistence once after a matching shot ends, guarded against newer settings.
Native flow settings apply before the asynchronous save, so status distinguishes
pending, saved, failed and unknown persistence outcomes.

[MachineDataService](../firmware/machine_data.py) projects native snapshots and
event cursors into detached Python state/subscriptions. It is not the decoder
or recorder owner. [ScaleService](../firmware/scale_service.py) adapts native
scale operations and owns remembered-device preferences. The pressure status
adapter reads the native cached measurement; workspace callers discover it at
`workspace.area('pressure').status()` and do not open a second I2C owner.

[ResourceHistorySampler](../firmware/resource_history.py) prepares diagnostic
records for native storage admission. [WakeService](../firmware/wake_service.py)
owns a separate external side effect: a one-shot POST to a configured local
HTTP webhook, typically Home Assistant. It stores configuration in NVS, redacts
the URL from public status, and retains bounded request receipts. A lost reply
after sending produces an unknown outcome rather than an automatic retry.

### Human interfaces and programmable workspaces

The touchscreen and browser are separate presentations of controller state.
The touchscreen layout is editable Python, compiled to retained commands on
installation or edit. The native display task owns telemetry bindings,
live/result state, bounded traces, canvas and presentation
(`data_plane.cpp::display_task`, `display_model.h`). Python does no recurring
rendering or snapshot preparation. [TaskView](../firmware/task_view.py) owns
navigation, history queries and recipe-selection application;
[DisplayUIRuntime](../firmware/display_ui_runtime.py) installs layouts outside
its state lock and checks the source revision before publication. Browser
views own their drafts and interactions. Dashboard startup connects the views
to controller and Workspace operations. The page forwards analysis and
JavaScript evaluations to its Worker. User and
agent selections can differ while sharing results and explicit presentation.

When a controller restarts, the target-flow client retires unresolved writes
with an unknown outcome. A new edit uses the current runtime and revision.
An unsent recipe draft belongs to the controller URL and retains the revision
it was based on. A submitted recipe job belongs to the runtime that accepted
it. [Flow client](../web/app-source/control-clients.js) ·
[Recipe editor](../web/app-source/recipe-library.js)

Shot history owns bookmark and picker selection, date filters and pending
reads. Leaving the view retires its outstanding requests. A comparison that
finishes after Back has reopened history cannot paint the new view.
[History transitions](../web/app-source/shot-history.js) ·
[Recording and comparison](../web/app-source/recording-comparison.js)

The HTTP dispatcher tries the bounded dashboard handlers first. A single
bearer check precedes workspace execution, OTA and privileged configuration
operations. Each handler matches the method and path it serves.
[HTTP dispatcher](../firmware/connection.py)

Controller workspace areas expose services through objects. The common framework
provides progressive descriptions and registered source references in each
runtime's language. The host adapter supplies connection, execution, bounded
inspection and reconciliation, without interpreting area results. See
[workspace adapter](workspace-adapter.md) and [live display](live-display-ui.md).

The recipes and shots publication module owns their operations, descriptions
and registered sources. [Recipes and shots](../firmware/workspace_recipes.py)

### Release installation and recovery

For dashboard updates to a filesystem-based controller, the destination
release declares when updated Python takes effect. The updater reads
`dashboard_python_activation` from release metadata. Browser-only patches
can activate immediately. [Release metadata](../firmware/runtime.json) ·
[Dashboard updater](../tools/update_dashboard.py)

[build_release_bundle.py](../tools/build_release_bundle.py) freezes application
Python as MicroPython bytecode in the native image. The native entry runs frozen
`coffee_boot.py` and `coffee_main.py`; frozen imports take precedence over
filesystem modules. App-only OTA therefore replaces executable Python together
with the native runtime, without a boot-time extraction to `/flash/releases`.
Browser assets stream directly from the embedded payload through
`coffee_release.open()`. Compressed source in the same payload is decompressed
on demand for workspace inspection and display editing. Saved display overrides
remain in `/flash/user-ui`. The shared native loader reads the default brew
algorithm directly from the image; SD modules require explicit hotloading.
Legacy filesystem launchers are retained as files; the frozen application does
not execute them. The previous full flash backup can restore the older layout
and its extracted releases.
The compact layout removes `/system`, expands main to 14 MiB, and keeps 312 KiB
for writable configuration. Moving from the older layout requires the USB
[partition migration](firmware-ota.md#migrating-the-previous-layout), including
re-provisioning the SD OTA image identity; an ordinary app update cannot do it.
Personalization supplies private network credentials and configuration outside
that payload. Build version tags and release content identities serve different
purposes; [firmware_version.py](../tools/firmware_version.py) enforces build
stamping, while payload hashes identify embedded contents.

HTTP and USB can stage images through the native storage owner. Provisioned
dual-slot SD authority uses [usb_ota_poc.c](../firmware/native_transport/usb_ota_poc.c)
and its NVS record; the `poc` filename persists in the active implementation.
Recovery selects that authority when present. Only an absent record permits
the legacy [OTA transaction](../firmware/native_transport/ota_transaction.c)
and [journal](../firmware/native_transport/ota_journal.c) path; corruption or
unavailability fails closed. These SD slots are distinct from the main and
recovery flash partitions.

[recovery_main.c](../firmware/recovery/main/recovery_main.c) owns copying and
validation before selecting the main application. Healthy startup confirmation
and a native pending-image watchdog govern acceptance or restoration. SD loss
can leave recovery available without a usable firmware backup. See
[firmware OTA](firmware-ota.md) and [build layout](firmware-build.md) for the
transaction-specific rules and installation constraints.

## Data And Control Flow

1. **Machine observation:** UART receive/forward work publishes bounded capture
   observations. Native telemetry decodes frames, updates machine/recorder state,
   and publishes snapshots for control and views. SD capture, display and HTTP
   can lag without becoming forwarding prerequisites.
2. **Intervention:** A management request admits configuration or a command.
   Native brew/pump policy computes output under current input and authority
   checks; the wire owner executes heater handoffs and button pulses, while
   the pump worker owns DimmerLink. Python admits frozen output-stop settings
   and learning metadata once per shot; the native brew loop reads target,
   weight and machine state and executes the weight stop. Receipts distinguish
   admission from a completed effect.
3. **Durability:** The live recorder captures recipe identity and emits events.
   The storage owner appends the scratch spool, then commits a qualifying shot
   after terminal/tail closure. History queries return bounded pages through
   storage jobs; neither browser nor Python reconstructs durable truth from
   the live graph.
4. **Interactive code:** The host binds a workspace runtime/context and assigns
   request identity before submission. The controller queues trusted Python on
   its code worker; the browser queues JavaScript in its Worker. Results can be
   inspected by handle. A runtime change invalidates old bindings; missing
   journal entries leave effects uncertain.
5. **Update:** A declared image identity and offset enter native staging.
   Activation checks the selected authority and machine-idle conditions, then
   restarts into recovery. Recovery installs or restores; main startup confirms
   the matching release before old extracted releases become cleanup candidates.

## Public Surfaces

| Surface | Architectural role and owning reference |
| --- | --- |
| Board-hosted dashboard, or local static launcher | Human monitoring, recipe/settings operations and browser workspace. [Browser app](browser-workspace.md), [task views](task-views.md), [live state](dashboard-live-state.md). |
| Controller `/v1/` HTTP | Bounded typed state, configuration, recipes, shots, control, captures and update operations; authenticated workspace execution is a separate surface. [Router](../firmware/connection.py) is authoritative for route/auth admission; [protocol guide](workspace-protocols.md) supplies protocol context. |
| Controller and browser `workspace` roots | Dynamic area discovery, operation descriptions, code execution context and source inspection. [Controller facade](../firmware/workspace.py), [framework](../firmware/workspace_framework.py), [browser Worker](../web/analysis-worker.js). |
| Generic MCP and host CLI | Connect, execute, inspect results, reconcile and open a configured UI. [Host setup](bring-up.md#configure-the-host-workspace), [adapter contract](workspace-adapter.md). |
| CoreS3 display and capture | Editable composition plus native frame presentation/capture. [Display contract](live-display-ui.md). |
| Release bundles and OTA receipts | Image/source identities, installation authority and boot outcome. [Build](firmware-build.md), [OTA](firmware-ota.md). |

## Extension Points

Established seams include registered workspace areas, native algorithm ABI,
validated display compositions and board profiles. Changes use each seam's
existing admission and ownership rules. An area can span Python modules and
native files; adding one does not require a new MCP tool.

[Federated workspaces](federated-workspaces.md) is the accepted interaction
direction: explicit connections, inspectable public objects, shared browser
results and area-owned self-description. Complete self-description and a
separate display workspace are not established runtime features. Staged recipes
already support pressure targets through the native pump decision. The broader
physical performance and factory-interface objectives are described in [goals.md](goals.md).

## Testing And Verification

Host witnesses compile production native cores or exercise Python adapters with
controlled drivers. Browser fixtures exercise the production page and prepared
state contract. These are different from device timing, electrical tests or
physical shot acceptance.

| Boundary | Existing verification entry points |
| --- | --- |
| Wire fidelity, bounded capture and command/control arbitration | [test_native_transport.py](../tools/test_native_transport.py), [test_coffee_control.py](../tools/test_coffee_control.py), [native witnesses](../tools/native_transport/). |
| Brew lifecycle, output-stop and pump policy | [test_brew_native.py](../tools/test_brew_native.py), [test_shot_output.py](../tools/test_shot_output.py), [test_pump_strength.py](../tools/test_pump_strength.py). |
| Recording, SQLite, scale and pressure input | [test_shot_store.py](../tools/test_shot_store.py), [test_shot_storage_pipeline.py](../tools/test_shot_storage_pipeline.py), [test_pressure_sensor.py](../tools/test_pressure_sensor.py), [test_bookoo_owner_seams.py](../tools/test_bookoo_owner_seams.py). |
| HTTP, shared execution and unknown outcomes | [test_http_server.py](../tools/test_http_server.py), [test_code_worker.py](../tools/test_code_worker.py), [test_workspace_client.py](../tools/test_workspace_client.py), [test_workspace_mcp.py](../tools/test_workspace_mcp.py). |
| Display and browser | [test_display_ui.py](../tools/test_display_ui.py), [test_browser_app.js](../tools/test_browser_app.js), [test_analysis_worker.js](../tools/test_analysis_worker.js), [browser fixture](browser-task-view-fixture.md). |
| Image identity, authority and recovery | [test_atomic_release.py](../tools/test_atomic_release.py), [test_ota_update.py](../tools/test_ota_update.py), [test_recovery_image_verifier.py](../tools/test_recovery_image_verifier.py), [test_ota_health.py](../tools/test_ota_health.py). |

Use [runtime profiling](runtime-profiling.md) for matched device workloads and
whole-owner-cycle measurements before claiming a performance improvement.
Source/host checks alone establish neither forwarding latency nor live output
behavior. This document's verification is source and navigation review; it does
not certify that every linked witness currently passes.

## Change Management

Update this map when changing an actuator/storage owner, native/Python handoff,
workspace identity or authentication boundary, durable schema/recipe semantics,
or firmware installation authority. Keep exhaustive route/field inventories
and feature acceptance rules with their owning code and linked contracts.

## Architecture Discussion

The current runtime follows the repository's central policy: forwarding, heater
calculation and wire execution remain native, side effects have explicit owners,
and Python/UI work uses bounded joins. Shared native memory and trusted evaluators limit isolation;
the architecture relies on authority checks and disciplined ownership rather
than process containment.

| Concern | Behavioral preservation evidence | Physical decomposition and direction |
| --- | --- | --- |
| Wire/control boundary | Production-linked capture, control and lease witnesses target the critical handoffs. Their existence is not device performance evidence. | `coffee_uart.c`, `transport_core.c` and `control_core.c` expose recoverable owners; policy must not introduce Python or SD waits into forwarding. |
| Telemetry, storage and UI integration | Recorder, storage and UI witnesses exercise their handoffs. A host test compiles the pump decision directly. | `data_plane.cpp` owns task coordination and the lock. `brew_observations.hpp` owns the coherent observation operations. `brew_pump_decision.cpp` calculates from a detached snapshot. |
| Workspace/domain separation | Host and runtime tests cover execution identities, bounded results and reconciliation. | Generic host adapters stay separate from domain facades. An area is a semantic boundary, not a promised module boundary. |
| Source discovery | Registered references and slices support progressive inspection for admitted sources. | Python facades and extracted owners are published through the controller catalog. Browser source discovery includes the bounded authored `app-source/` units; the assembled app can still exceed the reader's whole-source cap. Full area-owned self-description remains a separate direction. |
| Browser identity | Page and Worker share a reload lifetime, and execution tests cover their adapters. | The page adapter and Worker framework generate separate runtime IDs. MCP binds the page identity while code-level identity describes the Worker. The older single-browser-runtime description does not explain these layers. |
| Documentation authority | Current code/configuration determines runtime behavior. | Older summaries contain stale claims: `project-summary.md` describes the saved target as display-only; `workspace-protocols.md` describes off-board-only hosting and earlier browser authentication rules. Use the linked current owners for those boundaries. Historical deployment notes remain scoped to their recorded identity. |

The design goals include a reversible machine proxy and inspectable
workspaces. Staged recipes already combine Python policy definition with
native execution. The [policy-engine proposal](architecture-review.md#micropython-as-a-policy-engine)
examines how far that model can extend, and what moving machine startup into
a native host would buy.
