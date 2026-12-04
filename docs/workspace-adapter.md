# Workspace adapter boundary

Implementation contract, 2026-10-12. The project-scoped MCP server and common
Python/JavaScript framework are implemented. Host acceptance uses real MCP stdio,
the firmware protocol on loopback, and a headed browser. Physical-board acceptance
is pending recovery after an app-deployment reboot made the board unreachable;
see deployment evidence.

## MCP: connection and remote code mode

The adapter exposes generic interaction with a named runtime. It knows about
workspace, runtime, session, execution-context, request, and result identities.
It has no knowledge of display, recording, transport, analysis, or other areas.

| Operation | Responsibility |
|---|---|
| `list_workspaces()` | List configured workspace endpoints and UI entry points; availability is not probed implicitly |
| `connect(workspace_id)` | Authenticate, establish a session/context, and return bootstrap information |
| `execute(session_id, code)` | Execute code in that context's language and return a bounded result envelope |
| `inspect_result(session_id, handle, max_chars=512)` | Inspect a retained execution result using generic runtime inspection |
| `reconcile(workspace_id, runtime_id, request_id)` | Recover a recorded request outcome without executing it again |
| `disconnect(session_id)` | Close the connection without implicitly undoing effects or cancelling running code |
| `open_ui(workspace_id, ui_id="default")` | Open or activate a configured human interface through its provider |

The configured workspace ID selects an endpoint, such as `controller` or
`browser`. The remote workspace ID is returned separately, alongside its runtime
ID. `connect` binds the runtime's existing shared default execution context; it
does not create an isolated context. Disconnect leaves context values, tasks,
and effects intact. Session IDs belong to this adapter process, while contexts
and result handles belong to the remote runtime.

The controller's shared Python namespace survives a host connection closing and
ends on board reboot. A dedicated `_thread` worker executes code from a bounded
queue; the HTTP event loop only submits and polls jobs. The browser's shared
JavaScript workspace lives in its Web Worker and ends on page reload. Its runtime
ID is distinct from the controller's. The page owns user-visible selections and
presentation, and publishes updates to the Worker. Neither runtime promises
persistence of arbitrary execution state or request results across a restart.

Bootstrap information contains workspace/runtime/session/context identities,
language and runtime details, code-mode capabilities and limits, a framework
identifier/version, the framework's code-level entry point, and workspace-authored
general instructions. The entry point is supplied by the workspace; `workspace`
is the proposed conventional binding. Instructions guide work in that workspace
within the agent's existing instruction hierarchy.

Every execution is bound to its expected runtime and shared default context. The
adapter assigns and retains a request identity before sending code and makes
that identity available for reconciliation. Controller submission returns a job
ID immediately; MCP `execute` polls the job and returns a bounded result envelope.
Results separate output, bounded value/type information, retained handles,
errors, and completion status. A transport timeout has an unknown execution
outcome and triggers no automatic replay. The returned unknown-outcome envelope
includes the identities needed by `reconcile`. Runtime changes invalidate old
handles and context bindings. Neither runtime claims hard cancellation: a
controller script may occupy the code worker, and a browser script may delay
subsequent Worker jobs while the page remains responsive.

Every tool returns a structured envelope with `status` and a trace identity.
Execution results also identify workspace, runtime, session, context, and request,
and preserve the runtime's completion, output, value, truncation, handle, and
error fields. Inspection returns a bounded representation; larger content is
queried or sliced through code. Reconciliation queries the specified runtime's
retained request journal and distinguishes a known result, a pending request,
an unavailable or expired journal entry, and a changed runtime. It never executes
the original code.

Request journals and result handles are bounded and volatile. A missing entry
cannot establish whether an effect occurred. Changing the runtime, losing a
journal entry, or disconnecting never authorizes automatic replay.

## Opening the human interface

UI entry points are connection metadata, independent of areas. Each has an ID,
title, provider kind, and provider-specific target configuration. `open_ui`
selects a locally configured entry point and dispatches to that provider. It
returns the provider and opened or activated target identity. An unsupported
provider returns an explicit error rather than falling back to another route.

The provider starts the host's tested static dashboard launcher and opens or
activates a headed browser tab in the project's dedicated Chrome profile, with
its debugging endpoint bound to loopback. It reuses a unique matching page;
ambiguous matches require an explicit configured target. Controller credentials
stay in mode-0600 local files, never URLs or process arguments. Connecting to a
browser runtime requires its UI to be open; a failed connection can advertise
`open_ui` as the next action without opening it implicitly.

A future `tui-over-ssh` provider can implement the same action contract. This
version does not implement SSH or accept executable commands supplied by a
remote workspace.

MCP tools do not enumerate areas, fetch area source, or interpret domain results.
The adapter returns the result of executing code without assigning meaning to
its contents. Adding or changing an area requires no MCP schema or tool change.

## Workspace framework: shared structure inside each runtime

MicroPython and JavaScript implementations provide a common semantic structure
in their own languages. Framework identity and version let the agent recognize
that structure and locate its documentation. This agreement covers publication,
description, navigation, instructions, and source references; it does not require
identical language syntax or identical domain APIs.

The framework owns the root object and the conventions for discovering areas,
their public objects and operations, examples, constraints, lifetimes, and
source/revision information. Areas supply their own meanings and behavior.
Ordinary language introspection can support these descriptions; private globals
and implementation helpers are not automatically published as workspace content.
Area boundaries remain independent of Python module/file boundaries.

The current framework is `coffee-workspace` version `1.0.0`. Bootstrap identifies
the `workspace` binding and its code-level documentation reference. The compact
root description indexes areas and methods; progressive descriptions provide
details within the runtime's 512-character result limit.
The documentation reference is `workspace.describe('api')`, which publishes
root method signatures, valid description sections, and source slice limits.

For example, the controller's native-backed data areas can be explored through:

```python
workspace.describe('api')
workspace.areas()
workspace.area("configuration").describe()
```

```javascript
workspace.describe('api')
workspace.areas()
workspace.area("presentation").describe()
```

These are framework APIs reached through `execute`, not MCP tools. The agent
discovers subsequent calls from the returned public API descriptions. Source
access, typed data areas, browser selections, and presentation remain code-level
workspace operations. Framework API spelling and versioning
are separate from the MCP operation schema.

The controller's `display` area also publishes editable MicroPython composition
source, staged replacement, revision status and reset. The existing generic
code transport carries these operations; see [live display composition](live-display-ui.md)
for the editing workflow and persistence boundaries.

## Interaction evidence

The adapter automatically records generic interaction evidence in a local JSONL
trace: identities, duration, outcome, transfer sizes, and truncation. It persists
the request identity before sending code. Code, returned values, output,
arbitrary exception text, and credentials are excluded from automatic traces.
The framework can supply
semantic observations about code-level operations. Neither requires the MCP
adapter to recognize area names or interpret application objects. Diagnostics,
remediation, and verification use this evidence; collecting it alone does not
establish an efficiency improvement. Credentials and private configuration are
excluded from traces.

## Acceptance scenario

Connect through MCP, inspect the runtime's `workspace` root, and discover the
machine, configuration, health, logs, and command areas from their published
descriptions and source references. Queue a target update or generated command,
inspect its receipt, and reconcile an uncertain request without replay. Then
connect to the browser runtime, inspect its capture/analysis/presentation areas,
develop Worker analysis code, and present an agent selection without changing
the user's current selection. Both runtimes use the same seven MCP operations;
the adapter requires no domain-specific schema or client-side area knowledge.
