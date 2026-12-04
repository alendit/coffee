# Implementation milestones: M1 and the agentic workspace

**Status:** Execution started, 2026-10-12. The CoreS3 is powered and reachable
over Wi-Fi, with the provisioning firmware and recovery backup in place. P1
software is implemented, deployed, and independently checked; see its
run manifest and
parent acceptance.
P2 software is also deployed and independently accepted; see its
live run and
parent acceptance.
The shared Chrome tab connects directly to the board and uses labelled synthetic
records. Independent power and physical display observation are still unverified.
The controller is disconnected from the machine; electrical, receive-only, and
inline acceptance remain pending.

The first delivery combines [M1 in the system specification](goals.md) with the
[federated workspace design](federated-workspaces.md). Connect the CoreS3 to the
development environment first, then use that environment to develop recording,
analysis, and transparent forwarding.

## Delivery sequence

These are implementation increments within M1, not replacements for the
specification's M1–M6 product milestones.

| Increment | Useful result | Depends on |
|---|---|---|
| P1 — Board workspace online | An agent can discover and program the actual CoreS3 over the network | Powered, provisioned board and local network; USB for initial provisioning/recovery |
| P2 — Shared browser workspace | User and agent investigate the same visible recording and change running code | P1 |
| P3 — Bench transport and recording | Bidirectional forwarding survives evaluation and observation load | P1; can proceed alongside P2 |
| P4 — Receive-only machine connection | Verified electrical interface and recordings from the Victoria | P3's recorder and bench-verified receive path |
| P5 — Integrated M1 acceptance | Transparent inline proxy, both interfaces, replay corpus, and measured acceptance | P2, P3, P4 |

**First executable work package: P1.** Do not wait for a database, complete UI,
protocol decoder, or machine wiring before establishing network development.
Prepare the spare cable and measurement fixture alongside P1/P2; they must not
delay board access. P4 can begin once its receive-only prerequisites pass, while
the remaining P3 forwarding stress checks continue on the bench.

### Current execution boundary

Implement and verify the workspace on the disconnected controller first. Use
clearly labelled synthetic observations for browser development. P3's physical
forwarding tests require an independently driven and observed UART fixture;
P4 requires the machine interface and operator measurements. Continue independent
software work when either fixture is unavailable, and record the missing evidence
without marking the corresponding increment accepted.

| Increment | Current evidence and remaining work |
|---|---|
| P1 | Software accepted on the physical CoreS3, including authenticated evaluation, reconciliation, reboot identity, and GPIO remap/rejection; independent power and visible display observation remain open |
| P2 | Software accepted in the headed shared Chrome tab: direct subscriptions, separate selections, analysis presentation, live processor migration/restore, snapshots, reload, and explicit gaps |
| P3 | Native software preparation accepted: configurable stopped-by-default UART owner, independent fault cleanup, bounded capture, host checks, and pinned firmware build. Candidate is not installed; native capture integration, independent fixture traces, byte comparison, and latency acceptance remain pending |
| P4 | Research baseline recorded; machine wiring, receive-only captures, Victoria compatibility, and peer timing remain unverified |
| P5 | Pending P3/P4 and the supervised two-hour machine run; M1 is not accepted |

The next blocked acceptance step is P3's independent physical forwarding check.
No UART fixture was identified or exercised in this run. The deployed cooperative
Python loop cannot establish forwarding independence. A separate native candidate
has been built and software-reviewed, with parent acceptance evidence;
it has not been installed or exercised on a UART link. See the
[transport acceptance boundary](transport-budget.md). The software checks above
do not lower that requirement.

The controller GPIO layout is configuration, not a wiring assumption. Use one
versioned hardware profile for the UARTs facing LCC and Gicar and for external
I2C. The assignments proposed in `goals.md` are initial defaults, not fixed
requirements or machine cable pin numbers. Validate pin availability, conflicts,
UART identity, and framing before admitting a profile. Discovery and recordings
identify the loaded configuration revision. Keep machine I/O disabled by default;
editing a profile does not establish electrical compatibility or authorize inline
operation.

## P1 — Board workspace online

**Outcome:** The physical board runs a small application and accepts successive
agent evaluations without dropping into the interrupting USB REPL.

1. Re-detect and identify the CoreS3 SE. Record installed firmware, preserve a
   recoverable flash backup before overwriting it, and document restore steps.
   Keep the board disconnected from the machine during provisioning.
2. Select and pin a board-compatible MicroPython firmware with working Wi-Fi,
   display, and access to the required UART pins. Record its source/build route:
   P3 may require native transport support. Verify these capabilities on the
   board before investing in the application. Store credentials locally, outside
   tracked files and acceptance logs.
3. Implement direct network access, initially using a small HTTP discovery
   endpoint and WebSocket message channel. Give the workspace a stable identity
   and each boot a new runtime identity. Require authenticated access. Keep the
   connection contract separate from evaluation messages in code and docs.
4. Implement a host client with `describe`, `eval`, and bounded `inspect` entry
   points. Discovery lists language, capabilities, areas, examples, and
   limitations. Evaluation carries request ID and context; replies distinguish
   values, output, errors, and completion. Cap retained output and reject excess
   concurrent work explicitly. Do not claim hard cancellation or isolation.
5. Run a visible board heartbeat and a synthetic observation producer. Add a
   repeatable provisioning procedure, network smoke check, and reconnect check.
   The host client becomes the agent's initial programmable adapter; a dedicated
   MCP server is not required to start.
6. Load and expose the validated hardware profile without initializing machine
   I/O. Demonstrate a GPIO remap and invalid-profile rejection; document the
   explicit installation/reboot boundary for applying a saved profile.

**Acceptance:** With USB disconnected after provisioning and the board powered
independently, the agent discovers the board, evaluates two expressions in one
context, inspects a retained value, and receives a deliberate exception without
losing the application. The visible heartbeat continues during normal short
evaluations. Reboot changes runtime identity; stale handles are rejected.
Disconnect during a state-changing request produces an unknown-outcome result
until inspected/reconciled, with no automatic re-execution. A client without
credentials cannot evaluate code.
The configured pin layout survives reboot, and conflicting or unavailable GPIOs
are rejected before installation. No UART or external I2C is enabled in this
disconnected-board acceptance run.

This proves useful network development, not forwarding timing or unrestricted
evaluation safety. Record observed blocking behaviour for P3.

**Artifacts:** `firmware/` application and pinned firmware/build information;
`tools/` host client and smoke check; `docs/bring-up.md`; separate connection and
code-mode contracts in `docs/workspace-protocols.md`.

## P2 — Shared browser workspace and live changes

**Outcome:** User and agent work on the same visible objects, with independently
programmable browser and backend runtimes.

1. Start with a browser JavaScript workspace and a small static web application.
   Connect it directly to P1's board endpoint. Verify the actual browser's origin,
   authentication, and local-network restrictions immediately; select and
   document a working hosting/TLS arrangement before building more UI. Hosting
   assets on a development machine is permitted; relaying backend traffic is not.
2. Implement a browser-specific agent connection adapter, initially through a
   development browser's debugging interface. Attach to the user's actual
   workspace tab. Expose code evaluation and inspection of workspace objects,
   rather than requiring DOM scraping or a separate tool for every operation.
3. Build one recording timeline with raw records, a selected interval, a small
   query/result table, and a derived chart. Use clearly labelled synthetic data
   until P4. Both participants access the same recording IDs and view objects;
   they can keep independent selections and explicitly present results to each
   other. Publish backend changes to existing browser subscriptions regardless
   of which client initiated them.
4. Exercise live code replacement in both runtimes. On the backend, stage a new
   observation processor in a fresh namespace, validate it, then swap the active
   callable at an operation boundary using an expected revision. Keep state
   ownership explicit; do not patch arbitrary module globals as the normal path.
   Demonstrate explicit state migration, rejected stale updates, and restoration
   of the previous callable. Code rollback does not undo physical effects.
5. Preserve the investigation across changes: recording IDs, schema/code
   revisions, selections, and exported observations. Use versioned records and
   snapshots first. Demonstrate export/import and browser reload; neither SQLite
   on the board nor universal database replication is a prerequisite.

**Acceptance demonstration:** The user selects records. The agent reads that
selection through code mode, writes an analysis, and presents its table/chart in
the same tab without a page reload or UI rebuild. The agent then directly changes
the backend processor while the browser remains connected. New records identify
the new processor revision; existing records remain readable. A rejected
candidate leaves the current processor active. Repeated replacement disposes of
old subscriptions/jobs and does not accumulate duplicate producers.

**Artifacts:** `web/` workspace; browser adapter in `tools/`; a recorded coworking
walkthrough and automated checks for revision handling, replacement, and data
round trips. Record one concrete interface improvement discovered during this
exercise, following [AGENTS.md](../AGENTS.md), and repeat the affected interaction.

## P3 — Bench transport and recording

**Outcome:** The workspace can inspect and develop the running controller without
making UART forwarding depend on Python evaluation, rendering, or recording.

1. Assemble a bidirectional UART test fixture with independently generated and
   observed traffic on both proxy sides. Document equipment, voltage levels,
   connections, and provisional baud/framing settings. Verify receive-only
   capture first, then unchanged forwarding in both directions.
   Instantiate UARTs only from the validated hardware profile, recording its
   revision with each run. Changing pins or framing requires stopping the
   transport and explicitly applying the new profile; reject conflicts before
   configuring either UART.
2. Resolve the transport isolation question early. Exercise blocking evaluation,
   allocation/GC pressure, and repeated code replacement while traffic flows.
   Cooperative Python tasks alone are not evidence of independence. Use a native
   UART forwarding task with bounded capture queues if the initial runtime cannot
   meet the requirement; retain MicroPython for the workspace and replaceable
   application logic. Preserve board/display/network support in that build.
3. Implement bounded recording with sequence numbers, direction, associated
   incoming/outgoing bytes, timestamp semantics, errors, and explicit loss
   counters. Include firmware, decoder, configuration, and schema revisions.
   Observation backpressure must drop/report observations rather than hold up
   forwarding. Unknown bytes do not require decoder approval.
4. Implement network subscriptions with a bounded resume window. On reconnect,
   resume by recording ID and sequence when retained; otherwise report the gap.
   Distinguish capture loss from client delivery loss. Export a versioned replay
   format plus NDJSON/CSV views; replay defaults to offline analysis.
5. Run independent byte comparison and latency measurements in both directions
   under eval, UI, network-disconnect, slow-client, and logging/storage-failure
   conditions. Recover a deliberately blocked evaluator without silently claiming
   its timed-out operation was canceled. Record whether recovery needs a reset.

**Acceptance:** Independent fixture traces show zero proxy-attributable byte
loss, corruption, duplication, or reordering over a documented load matrix.
Capture overflow and reconnect gaps are visible and forwarding continues during
the listed stresses. Report latency distribution and maximum, test duration,
traffic rates, and instrumentation limits. These provisional bench limits are
revalidated against actual peer timing in P4/P5; they are not machine acceptance.

The editable surface includes backend executable logic, not just configuration.
Changes to native forwarding support may require rebuilding/restarting firmware;
document that boundary without making the whole backend a firmware-only workflow.

**Artifacts:** Transport/recorder implementation, reproducible firmware build,
fixture instructions, host comparison/replay tests, and `docs/transport-budget.md`.

## P4 — Receive-only connection to the Victoria

**Outcome:** Real machine data enters the development workspace before active
inline commissioning.

1. Document verified connector orientation, continuity, conductor functions,
   supply rails, data directions, voltages/polarity, and isolation. Preserve the
   original cable for restoration. Provisional board GPIO assignments are not
   evidence of machine-side pin functions.
   Record the measured machine connector mapping separately from the configurable
   CoreS3 GPIO profile and tie the verified wiring record to that profile revision.
2. Connect receive-only after electrical verification. Establish actual baud,
   framing, message boundaries, request/response timing, integrity fields, and
   timeout behaviour. Characterize reset/link-loss behaviour using a supervised
   procedure consistent with the system specification's commissioning gates.
   Start from the [researched Bianca baseline](protocol-research.md), compare
   against Victoria captures, and investigate differences. Existing family
   documentation is reusable evidence, not proof of identical electrical or
   protocol behaviour on this machine.
3. Record startup, warm idle/heater cycling, brewing, steam, hot water,
   transitions, and button actions. Annotate observed actions and candidate field
   meanings with confidence; preserve raw bytes and unknowns.
4. Feed real recordings into P2's browser and develop the initial decoder through
   the workspace. Keep original requests, effective commands, and measured
   physical state distinct. Receive-only observations cannot prove what an
   unconnected proxy would have transmitted.
5. Derive and document the forwarding latency budget from measured peer timing,
   with a stated margin and measurement limits. Repeat relevant P3 bench tests
   with actual framing and representative captured traffic, against that budget.

**Acceptance:** Reviewed wiring record, reproducible receive-only setup,
representative annotated corpus, initial decoder, and evidence supporting the
timing budget. Any unresolved electrical question blocks active inline use;
missing protocol meanings remain unknown rather than blocking transparent
forwarding unnecessarily.

**Artifacts:** `docs/wiring.md`, `docs/protocol.md`, versioned hardware profile,
capture corpus with manifests, decoder fixtures, and updated transport budget.

## P5 — Integrated M1 and workspace acceptance

**Outcome:** M1 is usable as the first real application of the agentic workspace.

1. Connect inline only after P4 electrical/timing gates and P3 transport checks
   pass. Run unchanged pass-through; actuator transformations from M2 onward are
   outside this delivery. Document and rehearse physical rollback.
2. Complete CoreS3 touchscreen and browser views for raw traffic, decoded trends,
   original commands, rates, latency, errors, stale values, and capture loss.
   Keep screen logic local unless a separate display workspace has proved useful.
3. Repeat the P2 coworking exercise on recorded machine data, including backend
   inspection, browser analysis development, save/reload, and reconnect with
   explicit gaps. Verify live backend code changes under representative bench
   traffic; application replacement must not depend on resetting the board.
4. Conduct the specification's **two-hour supervised normal-operation run**,
   including brew, steam, and hot-water operation. Use independent ingress/egress
   observation to establish byte preservation and measured timing, rather than
   treating the proxy's own logs as proof. Verify forwarding during network loss,
   logging/storage failure, and UI load under the commissioning procedure.
5. Produce a clean reproducible build, installation/recovery instructions, replay
   walkthrough, and acceptance report tying every requirement below to evidence.

**Release gate:** All five M1 exit criteria pass, plus the workspace requirements
below. A working dashboard or successful idle run alone is not this delivery.

| Requirement | Acceptance evidence |
|---|---|
| Verified machine interface | P4 wiring, isolation, power sequencing, and commissioning record |
| Representative recording corpus | P4 annotated sessions, replay checks, and exports |
| Transparent two-hour operation | P5 independent byte comparison including brew/steam/hot water |
| Forwarding independent of observation/development | P3 stress results and P5 network/logging/UI checks |
| Actual peer timing budget met | P4 budget and P5 latency measurements |
| Independent programmable workspaces | P1 backend access; P2 agent attached to the shared browser tab |
| Connection and code-mode separation | Separate contracts and adapters; same evaluation semantics exercised through them |
| Cooperative live development | P2/P5 walkthroughs with code changes, visible results, and retained data |
| Honest reconnection and operation outcomes | Runtime identity, unknown-outcome, stale-revision, and explicit-gap checks |
| Repeatable installation and recovery | P5 build/install/restore rehearsal and pinned inputs |

## Execution and evidence conventions

All artifact paths above are planned outputs. Create the smallest appropriate
files when implementing each increment; no scaffolding is implied by this plan.
Each increment supplies runnable checks with exact commands in its documentation.
Hardware checks also name the fixture, operator steps, and expected observations.

Store an acceptance manifest per run under `evidence/<increment>/<run>/`, naming
source revision, firmware hash, board identity, setup, commands/procedure,
results, and remaining limitations. Keep large captures/backups in an appropriate
artifact location referenced by path and checksum; never commit credentials.
An increment passes only when another developer or agent can repeat its checks.

Resolve firmware distribution, browser hosting, storage capacity, and required
fixture equipment at their first dependent increment. Report a concrete blocker
if hardware is missing; continue independent workspace work. Do not silently
replace network federation with USB or relay connections, lower the M1 exit
criteria, or mark synthetic data as machine evidence.
