# Agent Guidelines

## Project vocabulary

Use [docs/vocabulary.md](docs/vocabulary.md) for shared project terminology.
Distinguish workspace areas (functionality) from Python modules (code
organization).

## Browser access

Always apply browser UI changes through the controller workspace.

Ordinary browser UI features, including recipe editing, must work without token
entry. Ask the user before adding any browser token check or credential gate.
Use bounded dashboard operations for UI actions; workspace code execution keeps
its separate authentication.

Recipe editing must be available in every machine state, including during shots.
Do not gate recipe editing on machine state or unrelated control operations.

## Commit completed work packages

Commit each individual work package after implementation and appropriate
verification. Keep commits scoped to that package, preserve unrelated changes,
and report any deployment or verification that remains blocked.

## Firmware build identity

Commit firmware, browser and build-tool changes before compiling firmware.
Start each build with `tools/build_release_bundle.py stage` (also called by
`tools/build-firmware.sh`): it stamps `firmware/version.txt` with a Europe/Berlin
`yyyymmddhhmmss` timestamp, commits that stamp, and tags that exact commit with
the timestamp before compilation. Never compile an unstamped or dirty source
tree, reuse a previous build stamp, or move a version tag. Both main and recovery
images must carry the same build version; preserve it in release manifests.

## Test value

Tests should exercise current, reachable behavior through the production owner.
Do not preserve hypothetical behavior bans, retired filename/API blacklists,
private source spelling or layout, or tests that only exercise their own fakes.
Concrete regression tests are an exception with a high burden: identify the
actual failure and explain how the test distinguishes it. Keep current safety,
ownership, admission, recovery and user-visible behavior covered. Prefer an
existing meaningful witness over another test of the same behavior; remove
incidental assertions and orphaned setup when stronger coverage exists.

## Performance checklist

For changes to recurring control, telemetry, display or UI work, check the
affected paths:

- Profile before optimizing. Reuse `tools/profile_runtime.py` and record the
  firmware/source identity and workload. Distinguish task period, execution
  time, CPU use, scheduling/GC delays and end-to-end request latency. Measure
  the whole owner cycle, including bridge waits, rather than only the algorithm.
- Resolve imports and module discovery during initialization, including inside
  helpers called by loops. Keep packet decoding, signal filtering, event
  construction and heater-duty execution native. UART forwarding must not call
  Python or wait for its GIL, garbage collection or UI work.
- Keep allocations, logging, file/network I/O and configuration persistence out
  of forwarding and control hot paths. Reuse bounded buffers and snapshots;
  account for internal RAM and the largest free block as well as total heap.
- Validate configuration and duty handoffs when admitted. Do not repeat checks
  of immutable fields on every frame. Retain runtime freshness, lease, epoch
  and ownership checks where their inputs can change.
- Keep locks short. Copy shared state under lock and build detached responses
  after releasing it. Do not hold a shared lock over algorithm execution,
  Python, I/O or calls into another subsystem.
  Rare replacement/configuration work must not add locks, reader tracking or
  extra tasks to normal control or forwarding; reuse existing authority fences.
- Separate calculation from execution through a bounded native handoff. Hold
  the latest duty and execute it on outgoing frames between sensor updates;
  preserve window phase across duty changes and clear output on cancellation
  or expiry. Sensor cadence must not gate heater switching.
- Let idle workers sleep until work arrives. Avoid polling and forced delays
  when a condition is already satisfied. Skip unchanged buffer copies and
  redraws while preserving freshness, wake and overlay behavior.
- Validate the changed behavior with production-linked host witnesses, then
  compare device performance under matched workloads before claiming an
  improvement. Include active traffic as well as idle/static screens when
  relevant; report tail latency and sample limits. Keep probes reusable and
  restore temporary instrumentation. Host timings are not device timings.

## Improve the interface through use

Treat ordinary project work as evidence about how the human and agent interfaces
should evolve. Notice repeated manual steps, missing discovery information,
unnecessarily large outputs, and awkward inspection or editing operations.

Within the current authorized work, make the smallest reusable improvement that
addresses observed friction without waiting for a separate improvement request.
Prefer extending existing functions, metadata, examples, or inspectors before
adding a new tool or abstraction. Verify the improvement by repeating the
interaction that exposed the problem, and report the concrete benefit briefly.

Keep uncertain choices local and reversible. Do not build a generic framework
for hypothetical future interactions. If an improvement exceeds the current
scope, record the observed limitation and a concrete follow-up in the project;
do not silently expand the task.
