# Workspace protocol boundaries

The controller, host adapter, and browser use three separate contracts:

| Contract | Owner | Purpose |
| --- | --- | --- |
| Connection protocol | CoreS3 HTTP server and host adapter | Discover a runtime, establish a host session, and read health or request outcomes. |
| Code-mode protocol | One controller `_thread` worker or the browser Web Worker | Execute trusted Python or JavaScript in that runtime's shared default namespace and retain bounded results. |
| Typed data areas | Each runtime's published `workspace` areas | Describe machine state, configuration, health, logs, commands, display captures, selections, and presentation. |

The generic MCP contract remains independent of domain areas:
`list_workspaces`, `connect`, `execute`, `inspect_result`, `reconcile`,
`disconnect`, and `open_ui`. The host adapter does not enumerate areas or
interpret execution results. Agents discover domain APIs through the workspace
framework and code mode.

## Controller connection and typed data API

The browser and host connect directly to HTTP. Successful bodies are JSON.
The dashboard's explicitly public read routes do not require a credential;
other requests carry `Authorization: Bearer <token>`. The credential-free
release is personalized locally before the board image can be deployed.

| Method and path | Request | Result |
| --- | --- | --- |
| `GET /v1/discovery` | none | Workspace/runtime identity, framework metadata, code-mode bounds, and UI entry points. |
| `GET /v1/state` | none | Prepared machine, transport, data-plane, network, and supervision snapshots. |
| `GET /v1/config` | none | Target temperature and allowed range. |
| `PUT /v1/config` | `{"target_temperature_c": 94.0}` | `202` with a bounded configuration job ID. |
| `GET /v1/health` | none | Native worker health, queue metrics, workspace queue status, and HTTP/network status. |
| `GET /v1/logs` | none | Bounded catalog of capture and persistent resource-history files. |
| `GET /v1/shots?offset=0&limit=8` | none | Public stored-shot page; offset is 0–100000 and limit is 1–8. |
| `GET /v1/shots/<shot_id>` | none | Public metadata and captured recipe revision for one stored shot. |
| `GET /v1/shots/<shot_id>/samples?offset=0&limit=16` | none | Public sample page; offset is 0–100000 and limit is 1–16. |
| `POST /v1/logs/range` | `{"filename":"capture-...jsonl","offset":0,"length":4096}` | `202` with a ranged-read job ID; the two exact `resource-history-*.jsonl` names are also allowed. |
| `GET /v1/jobs/<id>` | none | Configuration or log-range job status and page data. |
| `POST /v1/commands` | `{"direction":"lcc_to_gicar","payload_hex":"8100"}` | `202` with a generated-command ID. |
| `GET /v1/commands/<id>` | none | Queued, completed, partial, or failed command receipt. |
| `POST /v1/display/captures` | `{"capture_id":"<32 lowercase hex digits>","expected_runtime":"..."}` | `202` with a pending, ready, or failed screenshot receipt; the same active ID reconciles the existing request. |
| `GET /v1/display/captures/<id>?expected_runtime=...` | none | Exact capture state and immutable frame metadata. |
| `GET /v1/display/captures/<id>/range?expected_runtime=...&offset=0&length=4096` | none | Frame metadata, offset, length, and base64-encoded RGB888 bytes. |
| `POST /v1/display/captures/<id>/release` | `{"expected_runtime":"..."}` | Releases only that capture; copying returns busy. |

Request bodies use bounded `Content-Length`. Typed route bodies are limited to
512 bytes. JSON responses have no total byte cap; socket writes are drained in
16 KiB chunks. The server accepts at most eight concurrent HTTP connections.
Generated payloads contain 1–64 bytes and
use `lcc_to_gicar` or `gicar_to_lcc`. Log ranges are limited to 4096 bytes.
Native storage owns the SD card and FAT filesystem, retains the current viewer's
JSONL capture fields and timestamps, caps logs at 100 MiB, and never formats a
card on mount failure.

These three shot-history reads use the native asynchronous shot-query jobs and
wait no longer than five seconds per query. The public surface is read-only;
it does not expose arbitrary workspace code. Workspace execution and all shot
mutations still require authentication.

The controller workspace publishes `machine`, `configuration`, `health`,
`logs`, `commands`, and `display` areas. Their objects, operation signatures, constraints,
examples, and source references are described at runtime by
`workspace.describe('api')`, `workspace.areas()`, and
`workspace.area(name).describe(section)`. The area methods call bounded native
transport interfaces; they do not add a second storage or display owner.

Every display-capture route requires authentication. The native display task
copies the last successfully presented 320x240 canvas into one retained RGB888
frame. Sleeping and unchanged-frame paths also service requests without waking
or rendering solely for capture. A ready frame has a 960-byte stride and
230400 bytes, read in chunks of 1–4096 bytes. The slot remains occupied until
explicit release; another ID cannot replace it. An allocation failure or a
request before the first presented frame produces a failed receipt.

After an unacknowledged submission, inspect the exact capture ID and runtime
instead of requesting a new frame. Once a slot is acknowledged, the host PNG
exporter releases it on completion or failure. If release cannot be confirmed,
its error includes both identities for recovery. IDs describe one active slot;
after release, the service retains no request history for that ID.

## Controller code-mode protocol

Code is never evaluated inside the uasyncio HTTP request handler. The handler
accepts a bounded request and places it on a four-entry queue. A single
MicroPython `_thread` worker executes requests in the shared `default` Python
namespace. It retains at most eight jobs, sixteen request identities, and eight
result handles. Code is limited to 4096 UTF-8 bytes; captured output is capped
at 2048 characters and the immediate value representation at 512 characters.
The request JSON body is capped at 32768 bytes.

| Method and path | Request | Result |
| --- | --- | --- |
| `POST /v1/workspace/requests` | `{"request_id":"host-...:1","expected_runtime":"...","context_id":"default","code":"6 * 7"}` | `202` with the accepted job ID. |
| `GET /v1/workspace/jobs/<id>` | none | `queued`, `running`, or `completed` with a bounded result envelope. |
| `GET /v1/workspace/requests/<request_id>?runtime_id=<id>` | none | Reconciliation status for that exact request; never reruns code. |
| `GET /v1/workspace/results/<handle>?max_chars=512` | none | Bounded retained-result inspection. |

The host assigns and traces the request identity before submitting code. Host
`execute` polls the job. If its wait expires or the connection drops after
submission, the outcome is unknown; `reconcile` queries that exact identity and
the adapter never resubmits it automatically. The worker has no hard-cancel
operation. An infinite evaluation can occupy the code worker indefinitely, but
the native data plane does not wait for it. The pinned MicroPython port enables
thread GIL time-slicing so typed health and other HTTP tasks remain serviceable.

## Browser code mode and presentation

The dashboard is hosted off-board. Its page exposes `window.workspace` as a
Promise-based adapter to the dedicated Worker. The Worker holds a shared
JavaScript workspace, result handles, a bounded request journal, analysis
results, user and agent selections, and agent presentation state. Arbitrary
analysis and code-mode execution stay in the Worker, keeping page rendering and
live controller polling responsive. The page exposes the same generic browser
`execute`, `inspectResult`, and `reconcile` operations to the local Chrome CDP
adapter used by MCP.

User and agent shot selections remain separate. An agent can publish a result
through `workspace.presentation` without replacing the user's selected shot.
The browser runtime ends when its page reloads; the controller runtime ends on
board reboot. Neither runtime promises that arbitrary execution state survives
that boundary. The Worker has no hard-cancel guarantee; a running script may
delay later Worker jobs while the page itself remains responsive.

The old controller WebSocket code channel, dynamic recording processors, board
asset routes, Python display renderer, and Python SD log path are absent. Browser
DevTools WebSocket transport is used only by the local host adapter to reach the
configured headed browser page; it is not a CoreS3 protocol.
