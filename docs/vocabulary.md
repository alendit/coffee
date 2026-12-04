# Project vocabulary

Preferred terms for project documentation and human-agent interaction. These
definitions clarify meaning; implementation status and behavior remain owned
by the design, code, and acceptance evidence.

## Workspace

An environment with its own code, state, and interaction model. The controller
and browser are workspaces. A workspace boundary does not necessarily imply a
separate process, interpreter, or failure isolation.

## Area (workspace area)

A coherent part of a workspace's functionality, expressed through public
objects and operations. Display, recording, transport, and analysis are examples.
An area groups functionality within a workspace; it does not introduce another
execution environment.

In the [workspace design](federated-workspaces.md#data-and-live-development), an
area owns its public self-description: API, examples, inspectable runtime
objects, constraints, and source/revision references. The code-level workspace
framework makes those descriptions accessible progressively. This is the design direction;
complete area self-description is not yet implemented.

Earlier terms **workspace module** and **workspace facility** refer to this
concept; use **area** in new prose. The existing discovery protocol field
`facilities` retains its current name until an explicit protocol change.

## Python module

A Python unit of code organization, with an importable namespace. Python modules
structure implementation; workspace areas structure functionality. Their
boundaries should align where useful, but there is no required one-to-one
mapping. An area may span several Python modules and native code, while shared
modules may support several areas.

Use **Python module** when discussing code organization and **workspace area**
when discussing functionality, especially where both concerns appear together.

## Workspace framework

The common structure around which a workspace is built, implemented in its
runtime's language. It provides a recognizable root object, general instructions,
and conventions for dynamically discovering and using workspace content through
code. MicroPython and JavaScript implementations share these semantics while
retaining their language-specific APIs. Framework identity and version distinguish
this structure from application-specific behavior. The MCP adapter only supplies
connection and code-mode access; see the [adapter boundary](workspace-adapter.md).

## Capability

A supported ability, such as code evaluation, bounded inspection, or recording
subscriptions. Discovery reports capabilities so clients can determine which
operations a runtime supports. An area groups related functionality; a
capability states an ability available through it or through the workspace.
