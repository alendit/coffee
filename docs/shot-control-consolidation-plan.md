# Consolidate shot control in the existing native brew owner

Status: simplified implementation and observer cleanup complete. Firmware
`20261115120758` is installed and confirmed GOOD after default-batch network OTA.
Web/state/history and complete recording reads pass with machine power on.
Physical autostop and post-shot thermal-fit headroom remain unverified.
Source baseline inspected: `5ea237b` on `main` (2026-11-12).

Progress as of 2026-11-14: the phase/pump owner move is committed at
`175f6e3`; the recovery correction in §2a is committed at `ed821fc`.
The real-PID runtime witness passes. The stop port is committed at `a95272e`,
with its BLE header correction at `b008db4`. The final clean stamped release
build is `23c00b7`, version `20261114221424`, including compiled moved-path
stack checks. That image was deployed on 2026-11-14. Its subsequent HTTP outage
and the correction are recorded in the deployment section below.

Step 3 now uses the existing brew lifecycle and weight-stop executor. Python
admits a shot's frozen calculation settings and learning metadata once, then
observes native results; C++ calculates the prediction and the native brew loop
decides and executes the stop. No separate policy lifecycle was added. The
observer cleanup and architecture notes describe this ownership. Candidate
verification, the stamped target build and deployment are recorded below.
No physical test shot was performed.

Move shot decisions into the existing native brew task by reusing the working
phase, flow, pressure, temperature and output-stop logic. This is an ownership
migration, not a controller redesign. Deliver it in small, verified commits;
do not combine it with parameter tuning or unrelated performance work.

## Target ownership and control flow

The native brew owner runs one complete decision cycle at one fixed period.
Start at **200 ms for the entire cycle**. Use **100 ms for the entire cycle**
only if matched device measurements support it. There are no separate flow,
temperature, pressure or stop scheduling gates inside that cycle.

```mermaid
flowchart TD
    Acquisition["Native UART / BLE scale / pressure acquisition"]
    Commands["MicroPython HTTP / touch / settings commands"]
    subgraph Brew["Existing native brew task: one common 200 ms or 100 ms tick"]
        Read["Read coherent, timestamped inputs and pending commands"]
        Lifecycle["Resolve lifecycle and stop decisions, including weight stop"]
        Phase["Advance phase: temperature loading → preinfusion → bloom → ramp → flow"]
        Pump["Determine pump output: pressure override before ordinary flow demand"]
        Heat["Determine heater output from current phase and water demand"]
        Publish["Publish commands and resulting controller state"]
        Read --> Lifecycle --> Phase --> Pump --> Heat --> Publish
    end
    Acquisition --> Read
    Commands --> Read
    Publish --> Actuators["Existing native UART executor and DimmerLink worker"]
    Actuators -->|"Acknowledgements / applied output"| Read
    Publish --> Views["Read-only snapshots for display, HTTP and recording"]
    Acquisition --> Recording["Existing native recording and storage"]
    Views --> Recording
    Recording --> Learning["Existing post-shot fitting in MicroPython"]
    Learning -->|"Parameters for subsequent shots"| Commands
```

Phase progression includes the existing temperature-loading condition, skips
disabled phases, and retains existing completion and cancellation conditions.
These are logical shot phases; do not replace unrelated runtime/authority state
enums just to make their names match this diagram.

Pressure intervention must not block phase transitions, stopping or temperature
control. When pressure intervention is active, skip ordinary flow-model
evaluation and use the existing pressure backoff. Otherwise use the existing
ramp drive or flow demand. Retain the pressure-derived ceiling and its current
shot reset behavior. Stopping overrides pump demand.

One cadence applies to decisions, not to sensor arrival, UART forwarding,
heater switching, DimmerLink transactions, rendering or storage. Those keep
their existing asynchronous execution. Preserve measurement timestamps and
sequence checks: reusing an input on another tick must not count as a new scale
sample, pressure sample or learning observation. Duration and freshness checks
remain; they are not independent scheduling gates. Use elapsed time in existing
calculations so changing the common period does not silently retune them.

## Reuse boundaries

| Existing part | Migration treatment |
| --- | --- |
| [Native brew runtime](../firmware/native_transport/brew_runtime.c) | Extend this owner and its existing command/session/output handoffs. Keep thermal loading, thermal model, native PID/plugin invocation and cancellation behavior. |
| [Telemetry and live publisher](../firmware/native_transport/data_plane.cpp) | Move decision orchestration out of `publish_shot_live_status()`. Keep decoding, measurement filtering, recorder/tail handling and observation publication here. |
| [Pump flow controller](../firmware/native_transport/pump_flow_controller.hpp), [pump state](../firmware/native_transport/pump_strength_state.hpp) and [flow model](../firmware/native_transport/pump_flow_model.hpp) | Call the existing functions from the new owner. Keep the model, pressure override, handoff detector, temporary scale correction and learning eligibility logic. Change only scheduling and necessary ownership adapters. |
| [Python output-stop policy](../firmware/shot_output.py) | Move the live decision state and calculation to native code with equivalent behavior. Reuse the coherent stop observation and existing native one-shot executor; preserve the current stop contract. |
| [Python control service](../firmware/coffee_control.py) and [flow learning](../firmware/flow_learning.py) | Retain management, settings, post-shot fitting and persistence. Remove the live Python stop decision after native cutover. |
| Native UART, DimmerLink, storage and display workers | Keep their existing hardware/resource ownership. They execute commands or consume observations, rather than make competing shot decisions. |
| [Display composition](../firmware/display_ui_runtime.py), [main integration](../firmware/main.py) and [HTTP](../firmware/connection.py) | Keep presentation and management paths. Read published controller state and submit commands through the existing owner handoff. |

The stop migration preserves the coherent measurement provenance described in
[the output-stop input plan](output-stop-input-plan.md), even though the live
policy owner changes from Python to native. Retain frozen shot targets,
scale selection/tare/generation checks, freshness and gap handling, shot/run
identity, manual cancellation, one-attempt semantics and unknown-outcome
handling. Preserve output prediction, runout compensation, heater-taper
advisory and post-shot stop learning; changing language does not authorize
simplifying these behaviors. Keep permanent flow fitting and parameter commits
between shots, using the current revision/idle fences.

## Delivery sequence

### 1. Establish the behavior and stack baseline

Identify the exact production entry points and state owners before changing
them. Reuse existing host witnesses for brew, pump/pressure, output stop and
learning. Extend them only where the owner transition needs a missing witness.
Capture deterministic input sequences and expected phase/output decisions for
temperature loading, preinfusion/bloom, ramp handoff, pressure intervention and
release, normal flow, weight stop and manual stop. Include the current native
scale correction if present at implementation time.

Record the current task stacks and compiled call paths. In particular,
`check_firmware_stacks.py` currently checks the brew `cycle()` frame against
1024 B, but explicitly does not bound every nested brew path or loaded plugin.
`check_telemetry_stack.py` currently covers nested live-flow paths. Neither fact
establishes that moving those calls into brew is safe.

Exit: existing behavior is reproducible through production-linked witnesses,
and the functions, buffers and stack paths affected by the move are identified.

### 2. Move native phase and pump decisions without changing their algorithms

Extract the existing decision calls from the live publisher into bounded native
helpers where necessary, then invoke them from the brew owner. Transfer mutable
controller state to that owner; do not leave telemetry and brew writing the
same state. Preserve the existing recorder as an observation consumer, including
tail recording and learning statistics. The brew owner must not depend on
recording persistence to advance a phase or decide an output.

Reuse compact timestamped measurement and actuator-acknowledgement snapshots
and current run/epoch/revision fences. Keep acquisition and recorder provenance
coherent across this move; do not replace a consumed scale sample's identity
with unrelated latest BLE status. Copy only required inputs under short locks,
then calculate outside locks. Do not pass a full recorder, telemetry state or
learning archive through the brew stack.

Use the common cycle period and remove redundant internal decision-rate gates.
Keep time-based qualifications and fresh-sample checks. Treat the change in
when decisions are evaluated as an explicit, tested scheduling change; retain
formula results and transition conditions for the same input and elapsed time.
Cut each decision over to exactly one owner, removing its old telemetry call
in the same commit. Do not run two actuator-writing controllers in parallel.

Extend compiled stack coverage to the actual brew-to-flow call chain before
accepting the move. Keep the original telemetry coverage for paths that remain
there; update moved-path witnesses rather than accepting missing symbols.

Exit: native phase/flow/pressure decisions execute only in brew, current host
witnesses pass, and the new compiled nested paths fit the existing stack
budgets and context/interrupt reserves.

Status as of 2026-11-14: the source owner move and focused host replay are
committed at `175f6e3`. The release ELF at `a4d0d23` passes the selected
compiled moved-path checks: the largest checked brew path is 1392 B within
the existing 3552 B frame budget after 336 B fixed and 208 B IRQ reserves.
Task stacks and reserves were not increased. This satisfies the host/build
exit for step 2; final device acceptance remains separate.

### 2a. Recover after duplicate samples, timing gaps and decision errors

Preserve the last consumed sensor timestamp across thermal-loading completion
alongside the existing native PID history. The same cached sample must not run
the PID twice; older samples are also skipped. When a newer sample arrives
after the accepted timing window, reset the existing brew or steam PID state
and evaluate that fresh sample as its new timing baseline without canceling the
shot or disarming the brew owner.

If the native algorithm reports an error or invalid output while input,
session, lease and owner authority remain valid, reset the existing algorithm
state, program a safe zero heater duty, and keep the owner available for the
next fresh sample. Preserve release/cancel behavior for stale or unsafe inputs,
manual stop, cleaning, telemetry loss, session/epoch revocation, lease failure
and failed safe-output programming. Do not add a retry controller or duplicate
PID state.

Use the production brew runtime host witness linked to the shipped PID plugin.
Exercise a repeated sample at loading completion, a timing gap followed by a
fresh sample, a recoverable module error, and a later shot without re-arming.
Retain the existing stale-input, steam-mode and authority-failure assertions.

Exit: repeated samples do not re-enter PID, a fresh sample after a timing gap
continues the current owner, a recoverable algorithm error leaves the runtime
able to control the next shot, and the existing safety/ownership failures
retain their release behavior.

Verification: the production runtime witness links
`brew_pid_plugin/pid_plugin.c` and passes the loading-boundary duplicate,
timing-gap recovery, injected module-error recovery, and subsequent-shot
without re-arming scenarios. A final focused run of that witness and the
existing telemetry-stack tests passes (21 tests). The clean release build
also passes; device behavior is not verified.

Release evidence: `/private/tmp/coffee-six-pinned-build-20261110/artifact/`
contains the manifest and `stack-checks/check_telemetry_stack.log` for source
`a4d0d23d66b367f08f8696bfba7cbbe1fb93459d`, version `20261114165804`,
release ID `28002ba5f326106253c48ae879cbebe120d77bd53cc184ebc54b1fcccf3b8d27`.
These stack checks cover the selected moved phase/pump/flow paths; they do
not establish a new whole-path bound for the unchanged thermal/plugin calls.

### 3. Move the live output-stop decision to the same owner

This is the language port, so isolate it from the native ownership move. Port
the existing calculation and live decision state, not a replacement policy.
Use deterministic sequences to compare the production Python policy with its
native counterpart, including threshold crossing, predicted runout, stale or
mismatched scale input, physical stop, cleaning, next-shot identity and an
unknown stop outcome. Permit only the explicitly chosen common-tick timing
difference; do not accept unexplained numeric or authority differences.

Keep settings and completed-shot learning in their existing Python owners.
Use the existing command handoff to admit each shot's frozen runout, delay,
learned correction and input identity. Retain Python's admission/learning
metadata, rather than replicating its transport parsing and presentation
lifecycle in native code. Native control owns the calculation, current input
checks, once-only attempt and result. Disable the current native decision when
the setting is disabled; reenable through the existing fresh-idle admission.
Expose the bounded completion/result data they need through existing handoffs.
Make the native decision authoritative and remove the Python live decision
call in the same package. Retain the existing native weight-stop executor and its
authority checks. No second stop path or fallback controller is introduced.

Exit: the native brew owner makes the live stop decision without Python
execution, preserves the existing stop contract, and passes nested stack
coverage through decision, native handoff and relevant error/reset paths.

Host evidence: 115 focused tests pass across `tools.test_shot_output`,
`tools.test_brew_native`, `tools.test_telemetry_stack` and
`tools.test_shot_storage_pipeline`, plus the production adapter and recorder
integration suites (`tools.test_native_driver_integration` and
`tools.test_native_brew_data_plane`). The existing Python regression scenarios
now drive the production brew runtime and its C++ calculation through the
native platform fixture. They retain captured-shot, final-reread, run-change,
unknown-result, settings and completed-shot learning coverage. A small integer
reference checks the translated prediction arithmetic. The native runtime
witness also verifies a shot after stop-input inhibition without re-arming.

Target evidence: the canonical build passes for source
`23c00b70adb87e7893f386c0e02af93b64ad408f`, version `20261114221424`.
The release bundle is `/private/tmp/coffee-stop-port-build-20261114/artifact/`,
release ID `3e7dd9cd9d1121f383f36fc40c2de93803019d269e31052ddc2a91e3048fc98e`.
Its `stack-checks/check_telemetry_stack.log` covers the compiled prediction,
input reads, admission, programming and release joins. The largest selected
stop path is 1792 B against the unchanged 3552 B frame budget, after fixed and
interrupt reserves. Main (9999056 B) and recovery (379504 B) fit their existing
partitions. These are build and selected-path stack checks, not device timings.

### 4. Close the observer boundary and verify the common cadence

Remove obsolete decision orchestration, scheduling gates and unused state
left by the migration. Keep display/HTTP snapshots and recording fields
compatible, with phase and output reasons coming from the authoritative owner.
Update [the architecture document](architecture.md) to describe the implemented
ownership, not this proposal. Do not redesign display rendering, HTTP, storage,
settings schemas or the learning model as part of this work.

Profile the whole native cycle at 200 ms using the existing
`tools/profile_runtime.py` tooling and current task/command diagnostics.
Measure execution time, cycle gaps/overruns, input age and decision-to-applied
output latency under active HTTP/display/storage traffic as well as quiet
operation. Include start, main-phase entry, pressure limiting and stopping.
Evaluate 100 ms with the same workload only if those measurements support it;
select one period for all decisions. Do not infer device timing from host tests
or from DimmerLink ACK latency alone.

Exit: the chosen common period is supported by device evidence, presentation
and HTTP are observers/command sources, and physical shot verification is
reported separately from host/build checks.

Implementation delivery: the existing brew loop retains its common 200 ms
period. Phase/pump decisions and output-stop decisions execute there; Python
keeps settings, admission, presentation and completed-shot learning. The
obsolete Python live decision/claim helpers and unused candidate flags are
removed, and `architecture.md` describes the current owners. No period tuning
was made. Profiling this firmware and physical acceptance require a separately
authorized deployment; they remain unverified.

## Stack and acceptance requirements for every moved path

- Keep large working state and scratch buffers in their existing reusable
  native storage, or move their ownership once during initialization. Avoid
  by-value bulk snapshots, local controller/learner copies and nested JSON or
  formatting work. Do not move the entire telemetry state into brew.
- Extend the existing release stack gate, rather than adding a parallel gate.
  Check compiled nested paths for phase transitions, flow-model math, pressure
  override, weight stop, resets and the existing thermal/plugin path. Retain
  context/interrupt reserves and known external/indirect-call bounds; report
  remaining unknowns. A small top-level frame is not a whole-path bound.
- Keep allocations, Python callbacks, file/network I/O and settings persistence
  outside the decision cycle. Do not hide a stack regression by enlarging the
  task stack or relaxing a gate.
- Run the relevant existing brew, pump, output-stop, flow-learning and stack
  witnesses after each package. Exercise the real owner integration, including
  main-phase entry with a connected scale, rather than only isolated helpers.
  Verify display/HTTP compatibility at the final observer boundary.
- Use target builds and on-device stack/timing evidence for moved paths before
  claiming firmware acceptance. During separately authorized physical testing,
  verify temperature loading through shot end, pressure precedence, preserved
  ramp drive, stop behavior and post-shot learning. No automatic test shot is
  authorized by this plan.
- Commit each verified package separately. Firmware builds and any subsequent
  authorized deployment use the repository release/deployment scripts and
  source stamping rules. This plan does not authorize deployment or test shots.

If equivalence or stack evidence fails, fix that specific ownership boundary
before proceeding. Do not compensate with new tuning, another controller,
fallback modes, a generic event framework or a larger task stack.

## Deployment correction, 2026-11-15

The first deployed port left the display running but exhausted DMA-capable
internal memory. Health and OTA requests returned HTTP headers without their
bodies; the server recorded `EAGAIN`. The port had moved the 4680-byte brew
decision scratch out of the existing PSRAM allocation into static internal
DRAM. Commit `60496d5` places that same scratch inside `TelemetryState`'s
existing PSRAM allocation, retaining brew ownership through one pointer.
The linked static object is now a 4-byte pointer. No control decisions changed.

The brew calculation retains its own compiled frame (`00e2d89`); the existing
stack gate recognizes both emitted symbol forms and conservatively charges the
inlined learning initializer (`cf96e0a`). Frame budgets and task stacks are
unchanged. The 65 focused control/storage integration checks pass.

USB installation preserved configuration and filesystems, while clearing the
obsolete OTA authority key for re-provisioning. That reproduced a second,
bounded allocation failure: provisioning requested a contiguous 16 KiB internal
DMA copy buffer. Commit `597ca87` uses PSRAM for that existing transfer buffer,
as the OTA receiver already does. The existing SD writer retains its sector
bounce buffer. The 51 focused OTA/storage checks pass, and the previously
failing native provisioning operation completed on the device with the image
hash verified and authority `GOOD`.

The final canonical build is `e39d14577cf7bbc2d9a4b15bd0a49ea40d87b02d`,
version `20261115091823`, release
`780389e28c2fed439a3ae0ed889a5332e3590c705a96302c79af468c6716d709`.
Main and recovery were flashed over USB and passed ROM hash verification.
Compiled stack checks pass with the unchanged reserves and 3552-byte brew
frame budget. The durable bundle is
`.local/firmware-rollback/correction-final-20261115/`; operational evidence is
`.local/controller-incident-20261115/`.

The ordinary HTTP implementation, with the temporary live workaround removed
by reboot, serves the dashboard and APIs again. A headless browser rendered
the dashboard's connection status as `Connected`. One stylesheet fetch timed
out during overlapping browser and explicit asset traffic; subsequent requests
continued. The HTTP diagnostic later retained `request TimeoutError`, so the
strict deployment health checker reports that historical error rather than a
fully clean verdict. After restoring and reading back the plug as on, all eight
final requests returned complete HTTP 200 bodies (dashboard, CSS, JavaScript,
state and health); observed durations were 0.78–4.21 s. The final heap sample
had 9243 internal free bytes and a 7680-byte largest block. The retained
minimum reached 83 bytes during the overlapping traffic checks. Do not equate
the restored UI with an endurance or physical shot test. The original
pre-deployment image `20261113100551` remains separately archived and
hash-verified for rollback.

### Autostop admission correction

The next reported shot (`7ce557d2fba2d1f9eadfd15c0c53aa1c`) was inhibited
before native stop admission. The C binding passed its signed learned
correction to the unsigned `control_integer` helper with a `-1000` lower
bound. That bound wraps, rejecting every correction, including zero, before
the command reaches the brew owner. The binding now converts and checks that
single field as a signed integer, preserving its existing -1000..1000 range.

The existing 32-bit binding witness now calls both production stop bindings.
It reproduced the failure before the correction and accepts negative, zero
and positive corrections afterward, while rejecting out-of-range values and
booleans. The existing stop-policy/native-runtime scenarios remain unchanged.
This fixes the in-process argument conversion; it adds no control mechanism.
Initial recording API reads returned `database directory: errno 5`; later
reads succeeded without a controller restart. The full recording is complete:
42.045888 seconds and 48.90 g final yield, with zero shot quality flags.
Applying the production threshold calculation to its recorded scale events
crosses the target at 35.998 seconds, 38.10 g measured and 40.295 g predicted.
This is calculation evidence, not a physical stop or complete authority replay.

The corrected stamped build is `20261115095527`, source
`fa82553c51840149c82ef6af151132af86b902bb`, release
`4a0cc8c32466ddb394941fe95a57f89ceaaaefdec0013f571476fe6a7abd3b33`.
The canonical build and then-existing compiled stack gates pass. The earlier
storage minimum near 2 KiB preceded thermal close; a later sample reached
56 bytes. The cause of the SD error is unestablished. Deployment and a physical
stop after this correction remain to be verified.

### Storage stack correction before deployment

The post-shot thermal fitter retained a 1952-byte local frame across SQLite
calls, including a second 800-byte frame in the model-state update. Tracing
the existing production close-fit/real-SQLite witness identified the learning
state SELECT compilation path omitted by the stack check. With the deployed
Xtensa frames, that executed path consumes 7552 bytes before remaining library
descent on the unchanged 8192-byte storage stack. The amended existing check
rejects that firmware for exceeding its 6144-byte depth limit by 1408 bytes.

The fitter now uses the storage owner's existing PSRAM query-result allocation
for its page, detail, learning states and candidate results. The values stay
separate while nested queries run, and are reused serially; there is no new
task, persistence, runtime guard or allocation per fit. The existing real-store
scenario uses the production scratch layout and passes, as do the 42 existing
stack-check tests.

The nested model-state writer also updates its loaded local state directly,
removing the second local state copy while preserving its commit-before-publish
behavior. This reduces both frames responsible for the excessive nesting.

The final canonical build is `20261115103617`, source `fc72335`, archived at
`.local/firmware-rollback/storage-stack-final-20261115/`. The fitter's compiled
frame falls from 1952 to 80 bytes, and the nested model update from 800 to
416 bytes. The reproduced SELECT path falls from 7552 to 5296 bytes. Every
canonical compiled stack gate passes with the original stack and reserve;
the worst checked storage path remains 5792 bytes, leaving 2400 bytes.
The production fit scenario, real-store transaction/recovery scenario and
42 stack-check tests pass (44 focused tests). No further flash has occurred;
post-shot device headroom and physical autostop remain unverified. Before/after
evidence is archived in `.local/storage-stack-correction-20261115/`.

A single diagnostic restart reset the live stack minimum to 2036 bytes.
History detail and recording reads did not reduce it. A thermal-context read
still reported disk I/O error at that minimum, so the SD error cannot be
attributed to the 56-byte stack watermark alone. The retained recording and
pre-restart diagnostics remain archived in
`.local/autostop-incident-20261115-095039/`.

An authorized OTA retry of `20261115103617` after another receiver restart
failed again at 1048576 bytes. Retained native job 4 reports
`USB POC block write/hash failed`; storage stack headroom was 1976 bytes.
The previous image remains `GOOD`, generation 4, slot 0; no candidate was
activated. Evidence: `.local/deployments/20261115-110829-509301/`.
This reproduces the OTA staging failure independently of the 56-byte minimum;
the built stack correction has not been installed and does not establish that
the SD write/hash failure is resolved.

### OTA SD staging correction

The reported 1 MiB offset was the last synchronized HTTP batch, not the
failure position: the failed receiver had actually hashed 1941504 bytes.
Reading its FILE error flag from the matching deployed ELF confirms a failed
write, rather than a SHA failure. DMA heap minima fell below the 512 bytes
required by the SDMMC wrapper's temporary sector allocation. The pinned
SDSPI driver already owns and reuses its own DMA block buffer, including for
PSRAM reads and writes; the protocol wrapper was allocating a redundant buffer
before reaching that driver.

The existing pinned-SDK patch now passes SPI PSRAM sectors to that existing
buffer instead. Single-sector commands and their CRC retry behavior remain;
non-SPI and other buffer paths retain their allocation behavior. There is no
new buffer, task, stack budget or transport protocol. The existing production
SD wrapper witness fails with the original code when DMA allocation is denied
and passes with the correction for both read and write, while preserving the
non-SPI failure behavior. A separate diagnostic transfer of the earlier candidate
has written its full 9994368 bytes with default batches without activation,
confirming the apparent boundary is not a file-size limit. Device evidence is
under `.local/ota-dma-correction-20261115/`.

The corrected canonical build is `20261115112823`, source `903f848`, release
`7e25ab6ea03ae2a61d12a34997315bf612c1b45281c74d405bd81a547f794037`,
with main SHA-256
`5fd38931d2894a79c40cd0eb73d118a9f8dcec9cddf33f2c55dbd1ad677ff363`.
Both main and recovery compiled the corrected pinned SDK source; all canonical
stack gates and 11 focused SD/receiver/dual-slot checks pass. Stack budgets and
reserves are unchanged. This build includes the signed autostop binding and
storage fitter corrections above.

The old receiver also failed smaller-batch and paced network attempts before
activation. The connected USB link bootstrapped the correction in 83.60 seconds
of transfer, then its candidate boot confirmed GOOD. The corrected receiver
subsequently transferred all 9994496 bytes in unchanged default 1048576-byte
HTTP batches, with no retries, in 104.34 seconds. Normal upload completion
installed it and confirmed GOOD generation 16, slot 0, runtime
`80456b4e21a0-4799`. Evidence is in
`.local/deployments/20261115-114449-default-ota/`.

Post-install web root, state, history and the complete retained failed-shot
recording all read successfully: 78 samples, 84 scale events, 78 pressure events
and 111 thermal samples, with no recording or storage error. Restoring machine
power was followed by another HTTP-header-only/EAGAIN stall. Power was turned
off again while that runtime was inspected before one controlled restart.
Evidence is in `.local/ota-dma-correction-20261115/post-install/`. Both original
and immediately previous firmware rollback bundles remain archived. A physical
autostop and the storage minimum after a new shot's thermal fit remain unverified.

The retained runtime still answers small workspace requests and reports no
storage error. Its largest DMA-capable free block was 1216 bytes. A temporary
256-byte JSON response chunk probe only moved the stall into the response body;
it is diagnostic, not the correction. The stop port also introduced a second
1408-byte static brew snapshot in `weight_stop`, solely for identity checks.
The existing native stop admission already checks that same shot/run/lifecycle
under its lock, together with the actual pump/shot state. The duplicate snapshot
and read are removed. The existing real-owner integration scenario now explicitly
checks rejection of wrong shot, run and lifecycle before accepting the valid stop.

The final correction is installed as `20261115120758`, source
`516ed8f6674ee9abd4393d13c64b1d40b3f16655`, release
`15f33e0691b012279099b10c7786111e6e5ad034601bf66c5ec777b650195f1f`,
main SHA-256
`b688e2c766f65ad618b73cf05b8c2be8f36336521e60188e62b1ed1fb825a1bc`.
The production runtime and real native admission scenarios pass; all 20 existing
telemetry-stack tests and canonical compiled stack gates pass. The existing
stack check now follows the atomic admission call instead of the removed read.

Default-batch network OTA transferred all 9994432 bytes without retries in
134.13 seconds, then confirmed GOOD generation 20, slot 1, runtime
`80456b4e21a0-5916`. Evidence is in
`.local/deployments/20261115-121547-stop-snapshot/`. The host verification had
treated a retained HTTP request-timeout message as an active transport failure.
It now uses its complete health/status replies as current HTTP evidence and
preserves the historical error in the report; native owner errors still fail
verification. All 14 existing deployment tests pass, including that retained
request error and actual failed-owner cases.

Machine power is restored to on and read back. With it on, web root, state,
history and the complete recording all load successfully; native owners report
ready with no storage errors. The original 16384-byte JSON response setting is
present after boot, with no temporary chunk probe retained. A machine-on DMA
sample has a largest free block of 2304 bytes, versus 1216 in the stalled runtime.
Final evidence is in `.local/ota-dma-correction-20261115/final-post-install/`.
The autostop binding, storage fitter and SD staging corrections are all installed;
physical shot acceptance remains pending as stated above.
