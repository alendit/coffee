# Live packet and signal overrides from MicroPython

Status: the latest verified firmware is `20261017233919`; see the
continuous light test.
Live tests confirmed the button lights, espresso valve and pump. Remaining
protocol uncertainties are listed in [Protocol mapping](protocol-mapping.md).
Peer buffering tolerance and wire-edge timing remain unmeasured.

The source API now uses plain frame and signal names, such as `lcc_command`,
`brew_path_pump` and `brew_path_valve`, and `decode_frame()`. This naming change
has not been deployed to the controller. Earlier deployment evidence records
the identifiers used at the time; it does not describe the current source API.

The `control` workspace area is backed by a small MicroPython library and the
existing native UART owner. Generated metadata describes the fixed built-in
LCC/Gicar frames and signals. Native C validates and decodes frames, encodes
signals, constructs frames and repairs checksums. Python computes control
decisions and installs or changes overrides while the controller runs. Native
code recognizes complete frames and applies admitted rules or per-owner frame
programs without waiting for Python. Both `lcc_to_gicar` and `gicar_to_lcc` use
the same native executor.

Here, a **frame** is one protocol packet, a **signal** is a named field within
that packet, and an **override** changes or suppresses an incoming frame before
transmission. Signals here are protocol values, not GPIO waveforms.

## Existing injection path

The current [`NativeTransport`](../firmware/native_transport.py) exposes
`enqueue_command(direction, payload)` and command receipts. This inserts bytes;
it does not remove or change the upstream sender's next command. A later LCC
command can therefore overwrite the effect of an injected command.

[`coffee_uart.c`](../firmware/native_transport/coffee_uart.c) reads chunks of up
to 64 bytes and serializes writes per destination. Read boundaries are not
packet boundaries. Claimed directions now pass through the bounded control
framer before transmission; framed injections wait for validated boundaries,
and legacy raw commands are rejected while control owns their destination.
With no active claim, either direction uses the raw passthrough path. A claim
reserves only its declared direction, frame descriptor and masks; acquisition
does not override bytes until that owner installs a program. No global
brew-button interception policy is installed. The parsers in
[`data_plane.cpp`](../firmware/native_transport/data_plane.cpp) run downstream
on capture records and preserve original ingress independently of forwarding.

The [Victoria evidence](protocol-research.md) supports a five-byte `0x80` LCC
frame and an eighteen-byte `0x81` Gicar frame with a seven-bit sum checksum.
Field meanings remain separately qualified. In particular, heater bit `0x08`
in raw LCC byte 2 is strongly correlated with heating demand; an isolated
heater-actuation test has not been performed.

## Symmetric overrides

Python has the same control over both directions:

| Direction | Example Python decisions |
| --- | --- |
| `lcc_to_gicar` | Override the heater request or another control field; replace a complete command frame |
| `gicar_to_lcc` | Override a sensor field or input flag presented to LCC; replace a complete status frame |

Each signal descriptor names its direction. The same `set`, `clear`, and `apply`
operations work with either kind of signal; patch, replace, drop, pass, and framed
injection are available in both directions. Python chooses the values and when
they change. Native code substitutes those bytes during forwarding, preserves
unmodified fields, and repairs the checksum. Native code owns no control policy
in either direction. Evidence is recorded separately from field names.

Keep original Gicar observations separate from the values forwarded to LCC.
A Gicar-to-LCC override changes LCC's view; it must not silently replace the
original sensor observations used by our Python PID or ingress recordings.
Expose the modified outbound view separately for inspection and comparison.

## Ownership and interface boundary

| Component | Responsibility |
| --- | --- |
| Native transport | UART ownership, built-in frame validation/encoding/decoding, bounded framing, rule matching, byte edits, checksum repair, TX arbitration, native expiry, capture |
| `coffee_control.py` Python module | Sessions, compiling rules, signal overrides, explicit polling and Python policy callbacks |
| `lcc_protocol.py` Python module | Read-only generated frame and signal metadata, native codec delegation, evidence and confidence labels |
| `machine_data.py` Python module | Shared claim-free snapshots and independent ordered reader cursors |
| User Python code | Setpoints, PID or other policies, experiment state, deciding when to install, update, or clear overrides |
| `control` workspace area | Public discovery, limits, prepared state, receipts, examples and source references |

The Python module names are code organization. The workspace area expresses
functionality and spans Python and native code. Publish it through the existing
workspace framework and generic code mode; no additional MCP tool or network
execution service is needed.

The controller supports only the generated `lcc_command` and `gicar_reply`
formats and their built-in signals. The Python registry exposes read-only
metadata and delegates byte validation, frame decoding, signal encoding, frame
construction and checksum repair to the native codec. Python frame/signal
registration, custom value maps and encoder callbacks are not part of the
controller API. Adding or changing a protocol format or signal requires a
schema/native-code change and a firmware rebuild.

Rules name a supported built-in frame or supply its canonical descriptor map;
the compiler never infers a frame format from direction. The Python API admits
one built-in descriptor per direction, and the native session checks it again.
An empty legacy rule plan with a built-in descriptor is available for
observation-only framing. The shared prepared snapshot and native event cursor
work without any control session or claim.

The native MicroPython binding supplies `control_open`, `control_publish`,
`control_inject`, `control_renew`, `control_close`, `control_status`,
`control_receipt`, `control_poll`, `control_service`, `machine_events` and the
fixed protocol codec operations used by the Python library.
Legacy plans cross as bounded `CCP1` byte values. Signal owner mutations cross
as bounded `CSG1` requests and native code validates each grouped mask, lease,
schedule step and frame descriptor. Python owns semantic signal names; the
native executor sees directions, descriptors, masks, values and frame counts.

## Python-facing API

The current Python workspace API is:

| Operation | Behavior |
| --- | --- |
| `control.open(session_id, expected_runtime, expected_profile_revision, lease_ms)` | Claim one control session against the running transport and its run generation |
| `session.apply(rules, expected_generation, request_id, descriptors=None)` | Validate and publish a complete replacement rule set; return a receipt |
| `session.observe(direction, frame_descriptor, expected_generation, request_id)` | Admit a descriptor for observations without installing a rule |
| `session.set(signal_name, value, expected_generation, request_id)` | Compile a named signal override into that rule set |
| `session.clear(signal_name, expected_generation, request_id)` | Remove that field override, preserving other overrides |
| `session.inject(direction, frame, request_id)` | Queue one complete validated frame at an eligible destination boundary |
| `session.poll(limit)` | Return up to 16 original ingress observations, cumulative losses and explicit sequence gaps |
| `session.renew(request_id)` | Extend the native lease while the Python policy remains healthy |
| `session.status()` / `session.receipt(request_id)` | Inspect admitted rules, per-direction adoption, expiry and operation outcomes |
| `session.close(request_id)` | Revoke overrides and cancel generated frames that have not started |
| `control.claim(name, signals, lease_ms=1000)` | Atomically reserve actual signal masks for one native owner |
| `claim.program(steps, direction=None, after_frames=0, repeat=False, hold=False)` | Start or replace one native per-direction frame schedule |
| `claim.cancel()` / `claim.release()` | Stop schedules while keeping the reservation, or remove the owner |
| `claim.renew(lease_ms)` | Renew this owner’s native expiry |
| `workspace.area('machine').snapshot()` | Read native prepared telemetry and latest `to_gicar` / `to_lcc` views without a claim |
| `workspace.area('machine').events(after_sequence=0, limit=16)` | Read an independent ordered cursor with explicit gaps |

### Concurrent signal owners

`SignalClaim` uses one private native control session shared by the application’s
Python modules. The legacy `ControlSession` API remains available and cannot
share that native session with signal claims. Each claim owns direction, frame
descriptor, byte offset and mask. Overlap uses those physical values, so aliases
conflict even when their names differ. A grouped claim either reserves every
requested mask or none. Disjoint masks in one byte can have separate owners and
compose without priority or rule ordering.

Each step sets every signal claimed in its direction and supplies a positive
`duration_frames`. `after_frames=0` starts on the next validated original
ingress frame after acceptance. Repeating sequences use each duration for
exactly that many valid input frames. A finite program returns its owned bits to
the current upstream values after its final frame. `hold=True` keeps one
nonrepeating step active until cancelled or expired. Updating another owner
leaves existing programs’ step index and phase unchanged. Python callbacks
affect later eligible frames; they are not promised within the frame they
observe.

```python
control = workspace.area("control")
lights = control.claim("lights", [
    "top_brew_led", "middle_steam_led",
    "bottom_hot_water_led"], lease_ms=500)
lights.program(light_steps, repeat=True)

heater = control.claim("heater-pid", ["heater_request"],
                       lease_ms=250)
heater.program([{"duration_frames": 1,
                 "values": {"heater_request": True}}], hold=True)
heater.renew(250)
```

Native limits are eight concurrent owners and eight steps per program. Renewing
the light claim does not extend the heater claim’s expiry. Reads and
subscriptions never renew a claim. Reboot clears owners and schedules; programs
never resume automatically.

### Browser direct control

The board-hosted dashboard has a **Direct control** view. Lights (including the
manometer), pump and espresso valve each offer **On**, **Off** and **Auto**.
Button inputs toward LCC offer **Pressed**, **Released** and **Auto**. Auto
restores the current upstream signal; it does not force an actuator off.
The view marks the manometer and hot-water input mappings as inferred.

Manual controls use the same native signal claims as Python callers. The
browser refreshes its non-heater leases while this view is visible and status
is fresh. Leaving the view releases its claims; closing the page, hiding it or
losing the connection lets them expire within ten seconds. A different browser
cannot take over an active owner. Disjoint existing Python claims continue to
work, and overlapping claims are rejected by the native owner service.

Heat is an independent ten-second override with 5% increments. Python compiles
the percentage into an on/off program over twenty LCC frames (about 2.16
seconds); the native executor applies it and expires the lease. Neither reads
nor the non-heater heartbeat extends it. Only an explicit new **Apply for 10
seconds** action starts another interval. Zero percent overrides demand off;
**Auto** returns demand to LCC. This controls requested duty, not measured
heater power, and is not a PID implementation.

`GET /v1/control` reads status. `POST /v1/control` accepts `set`, `renew` and
`release` actions with runtime, browser and request identities. These routes
follow the existing browser's public typed-route convention. The controller
keeps a bounded request journal so a lost response can be reconciled without
replaying a mutation. Read receipts as native admission, not physical actuation
or confirmation of the transmitted frame. Grouped light-mask changes may
briefly pass upstream while the group is replaced.

### Shared machine reads and interception

`MachineDataService` wraps the existing native-prepared telemetry reducers. The
display, workspace machine snapshot and controller snapshot use the same
service, while native reducers remain authoritative for temperature, steam
mode, shot state and trailing-five-second HEAT. Snapshot calls require no
control session and do not renew one. They coalesce to the newest value and
include `to_gicar` and `to_lcc` views with original bytes, selected output bytes,
frame provenance and receive time.
Python views retain binary `original` and `output` values. The HTTP
`/v1/state` projection represents those fields as arrays of byte integers so
live frames remain valid UTF-8 JSON.

Polling cursors can start at an explicit sequence such as `after_sequence=0`.
Callback subscriptions default to the current tail, so retained historical
presses do not start a new shot. Register a callback for frame, signal, change,
rising or falling messages, with signal/direction filters and `original`,
`output` or `both` views:

```python
machine = workspace.area("machine")
brew_events = machine.subscribe(callback=on_machine_event,
    signals=["brew_button"], kinds=["rising", "falling"],
    view="original")
control.step(16)  # synchronous handoff to the control-owner thread
```

The dedicated control-owner thread dispatches bounded batches of at most 16
records per subscription from the 32-record native ring. The main async loop
continues serving HTTP and touch UI while policy callbacks and brew-temperature
PID run on that owner. Public `control.step(16)` calls remain synchronous through
a bounded owner handoff. Subscribers have independent cursors; overwritten
records and telemetry queue loss arrive as explicit gaps. A gap resets every
edge baseline. Boolean edges require an observed released level before a press
edge; held frames do not repeat events. Callback exceptions are isolated and
recorded on that subscription. Reading, polling or dispatching never renews a
claim. A separate explicit `brew_button` claim and program can mask
bit `0x08` before forwarding while an `original` subscriber still sees the
press and release. The brew and steam input bits are correlated with labeled
button presses; interception has been verified in host tests.

```python
brew_mask = workspace.area("control").claim(
    "brew-mask", ["brew_button"], lease_ms=500)
brew_mask.program([{"duration_frames": 1,
                    "values": {"brew_button": False}}],
                   repeat=True)
```

LCC `B 0x01`/`0x02`/`0x04` are the top/bottom/middle button lights; `B 0x10`
is the pump and `B 0x20` the espresso valve. The user confirmed all of these
through live overrides. `A 0x01` (manometer light) and `B 0x08` (heater request)
retain inference evidence. Gicar `0x08`/`0x10` correspond to observed brew/steam
button presses; the hot-water flag `0x20` still needs confirmation.
`workspace.area('machine').signals()` lists each signal's name, evidence and
source. See [Protocol mapping](protocol-mapping.md) for byte offsets, remaining
unknown fields and the live test records.

`set` and `clear` are conveniences over `apply`; Python resolves each built-in
signal's frame and direction from generated metadata, asks the native codec to
encode the value, retains the authored rule set, and compiles the next complete
plan. Native validation repeats all byte bounds and checks the expected
generation. A rejected update leaves the previous plan intact. The built-in
metadata is read-only, and an opened session starts at plan generation zero.

Illustrative source use, with the runtime and profile identities obtained
beforehand:

```python
control = workspace.area("control")
session = control.open("experiment-01", runtime_id, profile_revision,
                      lease_ms=1000)

# Heater-request bit: LCC byte 2, mask 0x08; other bits stay as received.
receipt = session.set("heater_request", False,
                      expected_generation=0, request_id=1)

# Explicit rules select a named frame descriptor.
session.apply([{"id": 4, "direction": "gicar_to_lcc",
                "frame": "gicar_reply", "action": "pass"}],
              expected_generation=receipt["generation"], request_id=2)

# A later Python decision can change the value or restore upstream control.
receipt = session.clear("heater_request",
                        expected_generation=2, request_id=3)
session.close(request_id=4)
```

The 1000 ms lease illustrates API usage; it is not a validated machine control
timeout. A receipt acknowledges admission, not that a frame has been changed
or that a physical output has responded. Inspect adoption and application events.

### Rule contract

A rule contains a stable ID, direction, built-in frame descriptor, byte-mask
match, action, and optional maximum application count. A session uses one
generated built-in descriptor per direction; changing it requires closing and
reopening the session. The actions are:

- **Patch:** apply `(original & ~mask) | (value & mask)` at bounded offsets.
  This preserves unrelated bits from each newly received frame.
- **Replace:** substitute a complete frame of the same format and length.
- **Drop:** consume a matching complete frame without sending it.
- **Pass:** explicitly preserve a matching frame, useful ahead of broader rules.

Recompute the declared checksum after a patch or replacement, then validate the
output format before TX. Reject edits to framing bytes or output values that
violate the descriptor. An unexpected executor validation failure passes the
original frame and revokes the faulty plan with a diagnostic.

Legacy `CCP1` rules are ordered and the first matching rule wins; there is no
implicit rule chaining. Python combines named overrides in that legacy plan
into one patch rule. The newer `SignalClaim` path composes disjoint masks from
independent owners directly in native code; it does not use first-match rules.

An application limit of one provides a one-shot override. Reserve that count
when selecting the action; a partial TX failure does not repeat the action on a
later frame. Preserve consumed counts for unchanged rule IDs across plan updates;
rearming requires a fresh rule ID. Continuous overrides apply to matching frames until
updated, cleared or expired. Unmatched frames retain their original bytes.

## Forwarding and publication boundaries

```mermaid
flowchart LR
    RX[UART RX] --> F[Bounded native framing]
    F --> R[Match native rule snapshot]
    R --> TX[Destination TX owner]
    F -. ingress observations .-> P[MicroPython policy]
    P -. publish rules and values .-> R
    R -. original, applied and outcome records .-> C[Capture and inspection]
```

Each direction has its own framing state and TX owner. With no active claim,
both directions use transparent chunk forwarding. A legacy plan or signal
claim enables framing for its declared descriptor; a claim keeps that framer
active while the owner is reserved, even when its schedule is cancelled.
Only an active schedule changes bytes. Releasing or expiring the final claim
returns that direction to raw passthrough.

The native framer must handle fragmented and concatenated frames. It retains a
candidate header through the bounded expected length. On checksum failure it
releases the oldest byte unchanged and rescans the retained suffix in order.
On the explicit hold deadline it releases all retained bytes unchanged and
resets. Unknown bytes are forwarded unchanged; nothing is discarded by parser
resynchronization. Observation and logging queues never block this path.

An admitted plan is copied into native-owned bounded storage. Native workers
retain no Python object or callable. Publication changes the available plan
atomically; each direction pins a generation when it starts a frame candidate.
An in-progress candidate finishes with that generation. The next candidate uses
the new generation, so one frame never combines two configurations. Installing
control begins at the next eligible header; it cannot recover bytes already sent.

Directions can adopt the same plan at different times. Status must show the
published generation and the last adopted generation per direction. Do not
claim simultaneous cross-direction application. Immediately before committing
an action, including a drop or starting TX, check session validity and expiry
again. A revoked candidate passes unchanged. A started transmission completes
or reports the existing bounded partial-write failure. Bytes already enqueued
cannot be recalled.

The TX owner serializes complete controlled frames, including their checksum.
Injected frames use this same owner, never a second direct UART writer. Admit
at most one injected frame after a validated upstream frame boundary; if no
eligible boundary arrives within the finite request deadline, fail with
`boundary_unavailable`. Never inject in the middle of a partial candidate.
While a session owns a direction, reject legacy raw `commands.enqueue` requests
to that destination with `control_owns_target`; already queued requests must be
settled before the claim takes effect. Preserve their receipt outcomes.

Frame buffering changes latency even when a rule ultimately passes the packet.
At 9600 baud 8N1, collecting the remaining four LCC bytes takes about 4.17 ms;
collecting seventeen Gicar bytes takes about 17.71 ms. These calculations exclude
worker and TX delays. The [transport budget](transport-budget.md) does not yet
establish a permitted Victoria delay. Admission therefore needs an explicit
experimental hold deadline; hardware acceptance must measure both directions.

## Dynamic Python control

Support both direct Python calls and ordinary Python policy functions. A manual
workspace evaluation can call `set`, `apply`, `clear` or `inject` immediately.
A running policy polls ingress frames or prepared observations, receives
signals decoded by one native operation per selected frame view, computes a
decision and publishes another plan or value. Policy state belongs to Python
and survives replacing a function reference within that session.

For our own heater PID, Python computes the requested duty using fresh sensor
observations and their actual timestamps, then publishes native frame steps.
Observed cadence varies: one capture measured about 108 ms (about 9.3 Hz), while
protocol research records about 11–12 frames per second elsewhere. Treat these
as observations, not a fixed timing contract; native schedules count validated
frames. Measure Python update latency under development load during acceptance.
The displayed five-second HEAT average is a historical view of requests, not a
PID output or a pulse window.

Provide an explicit `service.step(max_events)` helper for registered Python
callbacks. The firmware's single control-owner thread calls it in bounded
batches, runs brew-temperature PID work, and yields between iterations. HTTP and
touch UI remain on the async main loop. Synchronous workspace calls to
`service.step` wait on the same owner, while HTTP manual-control routes submit
and poll asynchronously. Do not start a hidden thread per signal or put policies
on the existing workspace code-job worker, where a long evaluation would
prevent normal policy progress. The policy runner and live workspace evaluation
share an interpreter; control API operations serialize access to shared session
and claim state without locking around policy callbacks.

Callbacks receive bounded observations and return a decision dictionary;
direct calls such as `session.set` may publish the next plan during the callback.
Register callbacks with `session.on_policy(callback, input_freshness_ms=250)`.
The service checks the newest native monotonic RX timestamp before and after the
callback; stale input revokes the session. Exceptions revoke the session and
expose the error. A callback that hangs cannot be forcibly cancelled by this
library; native lease expiry removes its authority. Renew only after successful
fresh policy progress, never from an independent heartbeat that could keep a
stuck policy's last output active. Empty polls do not renew. On an observation
gap, the policy must explicitly return `continue_on_gap=True` or the library
revokes the session.

Python's response to an observation affects a later eligible frame. It cannot
retroactively rewrite the observed frame. When the decision must apply to that
same frame, express it as a native byte-mask match and action installed in
advance. Python can change those conditions and values dynamically. Arbitrary
synchronous Python transformations of every incoming packet would require a
different timing contract and are outside this first extension.

MicroPython documents [`micropython.schedule`](https://github.com/micropython/micropython/blob/master/docs/library/micropython.rst)
as best-effort scheduling with a finite queue; it supplies no packet-deadline
guarantee. It is therefore unsuitable as a synchronous forwarding hook. Check
port-specific integration against this project's pinned MicroPython revision
during implementation; the design does not depend on scheduler callback timing.

## Lifetime, bounds and evidence

There is one exclusive native control session at a time. It is either a
caller-owned legacy `ControlSession` or the shared service session used by
`SignalClaim` owners. Bind it to runtime ID, hardware-profile revision and
transport run generation. Every signal owner has a separate native monotonic
lease; expiring or renewing one owner does not alter another. The native owner
checks expiry independently of Python, Wi-Fi and capture delivery. Expiry
removes that owner’s contributions and returns those bits to current upstream
values. If the outer service session expires, all its owners are cleared.
Overrides are volatile and never restored at boot.

Transport stop, fault and soft reset revoke sessions and settle pending receipts
through the existing native lifecycle. Expiry returns authority to the upstream
sender; it does not prove that the upstream policy is safe or synthesize a
shutdown frame. Software passthrough also does not supply electrical bypass
when the controller loses power.

Require an enabled validated hardware profile and a running owner, as generated
commands do today. Built-in protocol descriptors carry evidence labels; a
semantic name must not promote an inferred field to validated actuator behavior.
Only generated built-in signal names are accepted, and control policies cannot
silently enable machine I/O.

Software caps: 18 bytes per built-in frame, eight legacy rules per direction, one active
native session, eight simultaneous signal owners, eight steps per owner
program, a 32-record legacy policy queue and a 32-record shared machine event ring,
and at most 16 records per poll. A legacy session can retain consumption for at most 64 distinct limited-use
direction/rule-ID pairs; consuming an ID remains recorded across plan updates,
so only a fresh ID can arm another one-shot rule in that direction. Frame hold, lease and
injection-deadline limits must be explicit and discoverable. Validate complete
plans before publication and reject capacity exhaustion without changing the
active plan. Full observation queues drop and count observations; Python
receives sequence gaps and must decide whether its policy can continue. Shared
event readers use independent cursors; ring overwrite and telemetry queue drops
produce explicit gaps. Reads never renew a claim. Capture loss does not renew
or extend a lease.

The source sets the partial-frame hold range to 1,000..250,000 microseconds, the
lease range to 10..60,000 milliseconds, and the injection deadline range to
10..60,000 milliseconds. The LCC and Gicar frame descriptors currently use
holds of 5,000 and 25,000 microseconds. These are software limits, not accepted
peer timing. Request IDs are increasing positive 31-bit integers. Sixteen native
receipts retain request identity and content; the request watermark advances
when an ID is first handled, including rejected operations, so an evicted ID
cannot later execute again. Native retains the latest 16 receipts; Python keeps
at most 16 recent receipt objects locally and queries native state for
authoritative lookup. Request fingerprints use SHA-256 over canonical operation
fields and payload bytes.

Rule mutations carry a request ID and expected generation. Other session
mutations carry a request ID; opening uses the client-chosen session ID.
Request IDs include a monotonically increasing per-session sequence. A forgotten
older request cannot execute again. Reject stale generations or a retained
request ID reused with different content. A forgotten receipt means an unknown
outcome. After a lost code-mode response, reconcile the existing workspace
request before issuing another mutation. Status exposes session and plan
identity to inspect the state.

Capture schema revision 3 keeps linked **ingress** and **egress** views:
original bytes, selected output bytes or explicit drop, direction, frame ID,
rule ID, session, generation, active owner IDs, and RX/TX timestamps and
partial-write outcome. Added owner and timing fields are optional schema-3
extensions; never label rewritten bytes as an unchanged mirrored observation.
`timing_scope` distinguishes per-frame control records from raw UART chunks.
`timing_valid` identifies which timestamp stages were measured; unavailable
timestamp fields are JSON `null`, not zero. Public frame reads use `None` for
unavailable timing and expose the same validity mask. Raw chunk capture keeps
chunk-level RX/TX data, but the telemetry frame view does not assign a chunk's
TX count or enqueue time to a frame. Fragmented raw frames retain their first
and final receive-chunk timestamps.
The mask uses bits `1` for RX start, `2` for frame ready, `4` for rule
processing, `8` for TX-lock wait and `16` for FIFO enqueue completion.
For framed control records, `frame_ready_us` is the software timestamp of the
last collected byte, `rule_processed_us` follows native rule/step processing,
`tx_lock_wait_us` is the measured TX-lock wait, and
`tx_fifo_enqueued_us` marks FIFO enqueue completion. These software timestamps
are not wire-edge measurements. Raw telemetry-parsed frames have RX start and
frame-ready times where available; rule-processing and TX stages are unavailable
for that view because the frame was not executed as an owned native program.
Separate input from applied-output telemetry so heater-duty charts can identify
the LCC request and the proxy's transmitted request. FIFO enqueue remains
distinct from wire completion and physical actuator state. Include counters for
matches, edits, drops, malformed candidates, hold expiry and observation loss.

Capture schema revision 3 preserves the original frame in the legacy top-level
`hex` field and the explicit `ingress` object. `egress` contains selected bytes
or an explicit drop with its FIFO count, TX time and partial result. Browser
capture analysis retains its independent decoder; it does not invoke the
controller's native codec. Capture analysis plots original heater
requests and valid applied LCC heater requests in separate series. Control
injections use a separate generated record and are never counted as ingress
sensor samples.

## Delivery and acceptance

The source now includes the shared machine service, native owner claims and
frame programs, explicit claim-owned brew-button masking, independent event cursors,
signal descriptors, additive owner/timing capture fields and release
registration. Host verification at the deployed source revision on 2026-10-17
passed all 217 Python tests and three browser checks. The focused native
wire witness compiles Python-produced `CSG1` claim/program requests and executes
the concurrent light/heater sequence and Gicar brew mask through `control_core`,
including repeated authorization. Native frame tests cover independent owner
revocation and header-pinned schedule boundaries; event projection tests keep
raw chunk TX outcomes separate from frame views.

Main and recovery images compiled with the same version. The board confirmed
the expected release identity, started native transport/storage and exposed the
shared control and reading APIs with the coffee machine off. Large control and
event buffers use PSRAM after the first build rolled back with low internal
heap headroom. Subsequent machine tests verified continuous frame-stepped
lights and isolated valve/pump requests. The light test sampled frame-ready to
FIFO timing under ordinary display/logging load and measured native worker
stack margin. Peer tolerance and worst-case wire-edge timing remain unmeasured;
software timestamps describe receive/processing/FIFO stages. Timing remains
observational only.
