# Workspace interaction observations

The dated entries below preserve historical P1/P2 observations from the
previous runtime. The current generic connection, queued code-mode, and typed
area contracts are documented in [workspace protocols](workspace-protocols.md)
and [workspace adapter](workspace-adapter.md).

## Live datetime line, 2026-10-12

The agent added a label at `(8, 198)` through authenticated Python evaluation,
synced the board RTC from the host in UTC, and started one asyncio task to update
Berlin-local datetime every second. The runtime did not restart. Two successive
observations showed the text advancing and the existing heartbeat continuing,
with no task error. The addition is volatile across reboot; physical appearance
was not independently observed.

Interaction evidence retains the
applied source, request IDs, responses, and observations. Application and
verification took 2.757 seconds in one client session: one mutating evaluation,
two observation evaluations, and two handle inspections. This excludes discovery,
source investigation, and agent reasoning time. The inspections repeated the
observation representations and supplied no additional display evidence.

Discovery plus three preliminary evaluations were needed to inspect the unset
RTC, available display methods, and running application's label layout. There
were nine workspace operations in total. Discovery advertised no display
area or label-update example; source was retrieved by evaluation from
`/flash/main.py`. A host adapter read was also needed to confirm client setup.

The initial follow-up proposed display-specific discovery and inspectors. The
user corrected this: discovery should follow from self-describing workspace
areas. [Project vocabulary](vocabulary.md) distinguishes areas of functionality
from Python modules. Currently `Workspace.describe()` assembles area summaries
centrally in the `facilities` field; there is no area-owned description and
inspection path for the running app.

Follow-up: have published areas own their API descriptions, examples,
inspectable runtime objects, constraints, and source/revision references.
The shared code-level workspace framework should index those descriptions, with
detail available progressively through the same path for every area. The MCP
adapter supplies connection and remote code mode, as specified in the
[adapter boundary](workspace-adapter.md). Display labels and the
clock task are runtime objects reached through that path. Keep the datetime
exercise as a concrete acceptance scenario: discover the area, inspect its
public objects, change code, and verify the result without ad hoc source probes.
Repeat a recording-area interaction as well to establish that the improvement
applies beyond display.

## MCP implementation and verification, 2026-10-12

The adapter now records every generic tool interaction automatically in
`.local/mcp-traces/`. Request identities are persisted before execution. Trace
events contain timing, outcome, identities, byte counts, and truncation; code,
values, output, and credentials are excluded. Each result identifies its trace.
Recording is automatic; interpreting friction and verifying a remediation remain
part of the agent's ordinary work under `AGENTS.md`.

The common Python/JavaScript framework publishes compact root descriptions,
progressive area descriptions, public objects, examples, and bounded registered
source. MCP bootstrap supplies framework identity and general instructions;
area discovery stays in code. The independent
protocol exercise
used real MCP stdio and the firmware protocol on loopback to discover an added
area, retrieve registered source, query recording content, and verify request
reconciliation and trace privacy. It required no additional MCP tools or schema.

Verification exposed and corrected misleading trace-success reporting after a
write failure, leaked browser session slots after timeouts, and unresolved tab
ambiguity despite a configured target. The
headed-browser exercise
verified a timed-out effect through reconciliation, released its session, opened
all four available sessions, retained result handles across disconnect, and
rejected the old runtime after page reload. These are host-side results against
the current sources, separate from physical-board acceptance.

The live datetime repeat is pending. All staged app files were installed, but
the board became unreachable after reboot and rollback also timed out. The
deployment manifest
records that failure and the saved predeployment files. The board's current app
state is unknown; no live efficiency comparison is claimed for the new framework.

## CoreS3 display capture, 2026-10-16

Live discovery succeeded against controller runtime `0200000000a1-6733`. Its
published areas are machine, health, commands, logs, and configuration; none
provides screenshots. The native `display_task` owns the canvas and display bus,
so workspace code cannot obtain the rendered frame through a published operation.
Machine state reported no fresh samples during this check. This establishes
workspace access, not visual acceptance of the screen or steam-mode behavior.

The steam UI source was accepted at `d5e1176` after 110 Python tests, three Node
suites, and diff checks passed. A host witness compiled the native composition
with the pinned font bitmaps and a software canvas. Synthetic brew, steam, and
stale-data images showed the icon clear of the temperature and timer, with the
steam axis initially spanning 120–145 C. These previews substitute primitive
rasterization for the display driver; they are not CoreS3 screenshots.

The subsequent screenshot implementation was accepted at `b211d52`. The
`display` area now describes request, status, bounded reads, and release through
the existing workspace framework. The native display task copies its last
presented canvas, including on sleeping and unchanged-frame paths, without
adding another display-bus owner. The host command
`python3 -m tools.workspace screenshot OUTPUT.png` saves the captured pixels as a PNG.
Tests execute the display-loop branches and compare every downloaded RGB byte
with the decoded PNG. Lost submission responses preserve the capture identity
without replay; acknowledged slots are released during cleanup.

The pinned target build passed for version `20261016204518`, source commit
`93ef514`, including the matching recovery image and release-bundle identity
checks. The final Python suite passed 121 tests; all three browser suites passed
with unchanged browser sources. About 600 MiB of obsolete generated build
objects were removed while preserving previous firmware images, artifacts, and
sources. Validation evidence
records the build identity, artifact hash, and commands.

The updated image has not been installed. Board activation requires the user's
explicit machine-off confirmation. Retrieval of brew and steam screenshots
from the updated board remains required for visual hardware acceptance.

## Active capture reads, 2026-10-17

The latest shot could not be reconstructed on firmware `20261017015404`, runtime
`0200000000a1-6526`. The logs area listed the active file
`capture-20261017T061105Z.jsonl` with zero bytes. Both its native ranged-read
receipt and the HTTP ranged-read route returned zero bytes and EOF at offset
zero; a read at offset 1048576 also returned zero bytes. Meanwhile machine
sequence and UART byte counts advanced, storage reported `ready`, and storage
errors and dropped records remained zero. The preceding closed capture,
`capture-20261017T061104Z.jsonl`, downloaded successfully with 5514 bytes.
Healthy storage counters therefore do not establish that an active capture is
available to readers.

Follow up in the native storage owner: compare the writer's active byte count
with the size and contents visible through a separate read handle, and determine
whether synchronizing filesystem metadata before a ranged read resolves the
failure. Verify that an active capture can be downloaded incrementally while
UART forwarding continues, without waiting for rotation or rebooting. This
session establishes the failure, not its cause or a firmware fix.

Host-side prepared machine snapshots preserved a subsequent extraction while
the capture reader remained empty. The operator reported that its tank emptied
mid-extraction and the pump drew air; exclude that run from PID tuning. Keep
temperature estimates and heater-request percentages distinct from measured
puck temperature and physical heater power. No PID settings were changed.

The native reader repair now synchronizes the active writer with `fflush` and
`fsync`, refreshes the catalogue and then opens the separate read handle. Its
production-function witness covers incremental reads with stale FatFS metadata
and synchronization failures. The complete isolated host suite passed 177
tests. Source commits `f94fd0f` and `4244a30` contain the reader repair and a
release guard against FatFS filename limits below 128.

Firmware `20261017094809` reached `MAIN_CONFIRMED` (journal phase 6) with the
expected release identity and healthy storage counters. A prior candidate with
a stale 64-character filename limit failed confirmation and rolled back. The
replacement resumed after the operator placed the board in ROM download mode
and a USB watchdog reset exited that mode. A proposed recovery-app rewrite
failed before writing flash; the installed recovery descriptor remains
`94d1143-dirty`. Subsequently both network and USB became unavailable.
Reconnecting USB and resetting restored the dashboard and networking. The
expected firmware and phase 6 transaction persisted across the reset, and a
4,096-byte ranged read completed successfully. After the operator turned the
machine on, the live incremental-read check passed: the same active file grew
from 1,459,157 to 1,584,602 bytes, and two reads at successive prior file ends
each returned 4,096 bytes with current-runtime records. No rotation or reboot
was needed. Storage errors and dropped records remained zero; UART receive and
FIFO-enqueued transmit byte counts matched in both directions, with zero
transport error and drop counters. The capture contains multiple runtimes
across reboots; preserve each record's `runtime_id` during analysis.

The original 34.47-second extraction was recovered across three closed capture
ranges, with 4,727 consecutive records and no sequence gaps or invalid frames.
The operator confirmed a 94°C LCC setpoint. Indicated temperature fell from
93.90°C to 89.39°C during extraction and reached 86.06°C 22.31 seconds after
pump stop. The data, plot and PID assessment
record a controlled Kd 10 to 12 trial, with the other gains held constant, as a
provisional tuning recommendation. No machine settings were changed.
