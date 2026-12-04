# Federated workspaces

**Status:** Agreed design direction, 2026-10-11. P1/P2 software is deployed and
independently accepted on the CoreS3 and shared Chrome tab using synthetic
observations. Transport and machine acceptance remain open; see the
[implementation milestones](implementation-milestones.md).

This document describes how people and agents develop and use the system
together. [goals.md](goals.md) defines the machine functions and commissioning
requirements; this document owns the workspace and interaction design.
[Project vocabulary](vocabulary.md) defines the preferred terms.

[Implementation milestones](implementation-milestones.md) turn this design and
M1 into ordered, independently verifiable work packages, starting with network
access to the physical board. Concrete initial implementation choices live in
that plan; the contracts here remain independent of those choices.

## Purpose

Using, inspecting, and extending the system should form a continuous activity.
Both application code and interfaces remain open to interactive development.
Workspaces can offer different degrees of cooperative development without
requiring every backend area to have a graphical interface.

A **workspace** is an environment with its own code, state, and interaction
model. A **federation window** is an explicit code-level connection from one
workspace into another qualified runtime. It is a programming facility, not
necessarily a literal window on screen.

Workspace boundaries express ownership. They do not, by themselves, imply
separate processes, interpreters, or failure isolation.

## Workspaces and ownership

| Workspace | Owns | Human and agent interaction |
|---|---|---|
| CoreS3 backend | Machine I/O, local control execution, observations, and signal recordings | Programmable access for agents; human access can be textual diagnostics and agent summaries |
| Browser | Investigations, charts, selections, analyses, and experiments | Primary visual workspace for user-agent cooperation |
| Display, optionally separate | Screen composition and touchscreen interaction | Physical display and programmable access; separate workspace only when useful |

MicroPython is the selected CoreS3 runtime direction. Jank is not a prerequisite
for the backend. The browser runtime, concrete firmware distribution, and any
separate display runtime remain implementation choices.

The browser's shot tracker is an application using backend areas. It is
not a required visual projection of a backend area. Likewise, the touchscreen
can provide its own interface without sharing the browser's rendering model.

## Initial topology: direct network connections

```mermaid
flowchart TB
    U[User] <--> B[Browser workspace]
    A[Agent] <--> C[Code-mode client]
    C <--> L[Workspace connection layer]
    L <-->|Browser-specific connection| B
    L <-->|Direct network connection| K[CoreS3 backend workspace]
    B <-->|Federation window: direct network connection| K
    K <--> IO[Machine I/O]
    B -. Optional federation connection .-> D[Display workspace]
    K -. Optional local integration .-> D
```

Both agent-to-backend and browser-to-backend connectivity use the network.
Indirect routes, relays through the agent machine, and automatic route fallback
are outside the initial scope. USB provisioning or diagnostics do not constitute
a federation route in this design.

The agent-to-browser connection may use a browser-specific adapter. The exact
mechanism is not selected here. HTTP and WebSocket are candidates for backend
network access, not yet prescribed wire protocols.

## Separate connection and code-mode protocols

The two contracts remain independent even if an implementation serves both
through the same endpoint.

| Contract | Responsibilities |
|---|---|
| Connection protocol | Identify the workspace and runtime instance; establish access and sessions; discover supported capabilities; deliver messages; report connection loss and reconnect |
| Code-mode protocol | Specify execution context and language; evaluate code; return values, output, and errors; inspect results; follow evaluations or jobs; cancel only where supported |
| Workspace areas | Domain operations such as recording signals, querying data, analysing shots, and controlling a display |

The code-mode client targets a qualified workspace rather than embedding a
transport choice in each operation. A connection adapter handles reaching that
workspace. Unsupported execution capabilities remain explicit; a common
envelope does not imply identical languages or runtime features.

The intended first-class agent entry point is an MCP adapter for connection and
remote code mode. Its bootstrap identifies the workspace framework, language,
code-mode capabilities, and general workspace instructions. A shared framework
implemented in MicroPython and JavaScript provides recognizable workspace
structure inside each runtime. Area discovery, public object inspection, source
access, and domain operations are reached dynamically through code. MCP tools
remain independent of workspace content. See the
[adapter boundary](workspace-adapter.md) for the proposed interface and current
implementation limits.

Federation connections can also carry discovery, data transfer, and
subscriptions. Evaluation is one capability of a connection, not its definition.
Remote execution and data movement stay visible in code; remote resources are
not presented as ordinary shared-memory objects.

If a connection drops during an effectful operation, its outcome may be unknown.
Reconnection must reconcile that outcome rather than automatically repeating the
operation. A client timeout is not proof that remote evaluation stopped.

## Cooperation in the browser

The browser provides shared, inspectable representations of work: a selected
espresso shot, a database query and its results, or a recording timeline with
selected frames. The user can act on these representations and the agent can
inspect or manipulate their corresponding workspace objects through code.

User and agent share the objects, but can retain separate selections. The agent's
current work can be shown without continually replacing the user's view. Either
participant can explicitly hand a selection or result to the other.

For example:

1. The browser connects to the CoreS3 workspace and requests a recording.
2. The backend owns that recording and publishes observations.
3. The browser subscribes and constructs a timeline in its own workspace.
4. The user selects frames; the agent develops an analysis of that selection.
5. The analysis appears in the browser without changing the backend recorder.

An agent may also work directly in the backend. Text results and summaries are
sufficient there. When joint visual exploration is useful, the agent explicitly
presents relevant data in the browser. Existing browser subscriptions reflect
backend changes regardless of which participant initiated them.

## Data and live development

Durable data, explicit identities, and recorded revisions provide continuity as
code changes. Each workspace owns the meaning and lifetime of its state. A
federation connection does not imply automatic replication of all state, one
shared database, or a universal UI schema.

Each published workspace area owns its self-description: its public API, examples,
inspectable runtime objects, constraints, and source/revision information.
The code-level workspace framework indexes those areas and lets clients retrieve
detail progressively. The same area inspection path applies to display, recording,
transport, and analysis; each area supplies the meaning of its own objects.
Descriptions and inspectors expose public state, excluding credentials and
private configuration.

Area boundaries organize functionality and can span several Python modules or
native implementation units. Code organization should support these boundaries
without requiring one Python module per area.

Visual views and programmable interfaces can evolve through ordinary work. Follow
the [agent guideline](../AGENTS.md) to address observed friction with small, verified
improvements rather than constructing a speculative workspace framework.

## Deferred implementation decisions

- Network framing, access control, session semantics, and reconnection details.
- MicroPython evaluation scheduling, code replacement, state migration, and
  isolation from timing-sensitive forwarding.
- Browser rendering, subscriptions, persistence, and selected data exchange.
- Whether the display benefits from an independent workspace.

The first implementation exercise now runs in the shared Chrome tab: direct
CoreS3 subscriptions display synthetic records while a separate host client
inspects and replaces the backend processor. Browser selections, analyses, and
snapshots retain the investigation across changes. The implementation milestones
link the live checks; machine data and forwarding acceptance remain future work.
