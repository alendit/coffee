# Ready temperature and heat graph

The saved display override omitted the graph callback; selecting the baseline
restored that callback. A second defect prevented publication under active
traffic: Python composition of the ready graph could exceed the existing
one-second snapshot publication window, leaving the previous frame displayed.

On firmware `20261104152840`, runtime `0200000000a1-19921`, the existing
`tools/profile_runtime.py` render probe observed three frame attempts in five
seconds, maximum composition 3,395,276 us, and zero native renders. A separate
full-ready composition took 3,814,495 us. These were machine-on observations.
The probe removed its instrumentation after collecting the sample. Compiling
only the graph function with MicroPython's native emitter did not solve the
delay and was reverted.

The replacement moves the bounded 60-point calculation and primitive creation
to `coffee_uart.display_ready_graph`. It reads the prepared temperature and
heater history passed by the compositor, performs no I/O or configuration
changes, and returns the existing native drawing commands. The Python graph
and coordinate-remapping loops remain as a compatibility fallback. There is
no change to the publication deadline, graph resolution, machine control, or
history recording intervals.

The host witness compiles the production C graph helper and compares every
emitted drawing command against the existing renderer in both orientations,
including empty, single-point, missing, clipped and full 60-point histories.
The handoff witness checks that native rendering bypasses the Python loops
and also works without a legacy callback.

Before deployment, firmware `20261104160530`, runtime `0200000000a1-19177`,
composed three full ready frames with fixed 60-point temperature and heat
histories in 248,013 / 510,399 / 191,988 us, with 237 commands. The machine was
off. Cache misses were forced by changing the first temperature each time.
This provides a matched synthetic workload for the post-deployment comparison;
it is distinct from the earlier active-traffic measurement.

The first graph build, `20261104172213`, fell back after a retained abort at
31,522,314 us identified a stack overflow in task `coffee_brew`. This was a
cache-hit startup; storage had returned at 22,171 ms. The exact matching
release/transaction is recorded in
`/private/tmp/coffee-ready-graph-20261104172213-observation.json`.

Inspection of the target's compiled brew runtime found a 1,648-byte `cycle`
frame on its 4 KiB task stack. Command dispatch, including ELF module loading,
occurred inside that frame before the snapshot locals were used. Dispatch now
occurs before entering the non-inlined control-cycle function, and command
handling also has its own non-inlined frame. Thus neither operation retains
the other's unused locals. The task's stack allocation and
period are unchanged. Native brew status also exposes
`worker_stack_min_free_bytes`, measured on status reads rather than the
forwarding/control path. The precise loader leaf that exceeded the remaining
stack was not retained; successful boot and measured stack margin are required
before accepting the correction.

Firmware `20261104174541` booted successfully and was confirmed GOOD. The brew
module loaded, and its minimum observed stack margin was 676 bytes after active
machine traffic. This is an observation, not a guarantee about every workload.

The native graph alone did not resolve the render stalls: the active-traffic
probe recorded eight compositions, maximum 1,591,821 us, with stale publication
errors still occurring. Inspection found a second Python loop in `compose_task`
which walked every completed drawing command to move four metric labels and
append pressure. Ready metric positions and pressure are now emitted directly
by the task compositor; the routing wrapper returns the completed commands
without another traversal. The host witness covers both layouts, pressure
freshness, and a completed command list that rejects iteration by the wrapper.

A RAM trial on runtime `0200000000a1-20135`, with the machine on and full 60-point
histories, produced exactly the same 237 commands for a fixed fixture. The live
worker probe recorded 25 compositions, total 3,456,590 us, maximum 866,706 us;
whole-frame maximum was 915,052 us. There were 21 native renders, zero stale
skips and zero native display errors. The preceding native-graph-only sample
averaged 674,093 us per composition; the RAM trial averaged 138,264 us. Samples
are short and not simultaneous. The profiler restored its instrumentation.
Evidence: `/private/tmp/coffee-ready-layout-profile.json`.

Firmware `20261104180832` (source `ff5792e`) was confirmed GOOD. On runtime
`0200000000a1-19303`, 38 full-history machine-on frames averaged 112,283 us in
composition, maximum 878,057 us, with zero stale skips and display errors. A
capture of the actual 320x240 display showed both graph traces. Render attempts
still had a 1,501,872 us maximum interval, including scheduling and worker sleep.
Evidence: `/private/tmp/coffee-ready-installed-profile.json` and
`/private/tmp/coffee-ready-installed-live.png`.

The remaining Python text formatter also walked every character of strings
which already fit the native text field. It now checks the UTF-8 byte length
once and returns fitting strings directly; the existing character-boundary
truncation remains for longer strings. A RAM trial on the same runtime recorded
31 frames: average composition 72,234 us, maximum 366,079 us, whole-frame maximum
387,574 us, maximum frame interval 1,085,272 us, zero stale skips and display
errors. Evidence: `/private/tmp/coffee-ready-text-profile.json`.
Firmware `20261104183459` (source `4c9c82e`, release
`9eae22344ed0a6b3100d01d7a434a49b1c5c7200563ad99c8c08e74bc654bfb5`)
was confirmed GOOD after activation sent once. The complete release suite passed
173 tests; the extended runtime profiler passed 32 tests. The host liveness
witness now blocks the caller until the native thread finishes, with an outer
five-second test timeout, instead of asserting host thread progress within
40 ms. The old timing assertion failed twice in the suite and passed alone.
No production control timing was changed.

On runtime `0200000000a1-18767`, with the machine on and all 60 graph points
present, 40 compositions totaled 2,288,511 us (average 57,213 us), maximum
379,206 us. Whole-frame maximum was 467,425 us. There were 33 native renders,
zero stale skips, and zero display errors. The worker reported no error and a
fresh frame. The actual captured display showed both traces and the unchanged
ready pressure/recipe layout. Brew worker minimum stack margin was 684 bytes.
The probe restored all instrumentation, including the sleep function. The
machine was returned to off and its off state was read back. No shot was started.
Evidence: `/private/tmp/coffee-ready-final-profile.json`,
`/private/tmp/coffee-ready-final-live.png`, and
`/private/tmp/coffee-ready-text-20261104183459-observation.json`.

## Measured follow-ups

The render-time publication failures were absent in the final sample. Update
cadence is still affected by worker wake delays: the requested 200 ms sleep
averaged 500,237 us and reached 1,146,293 us; frame-start interval maximum was
1,230,410 us. The extended existing render probe measures this separately from
composition. Next investigation should profile the main async-loop snapshot
refresh and handler work, alongside interpreter scheduling/GC, under the same
active traffic. The current evidence does not identify which owner causes the
wake delay, and does not establish 200 ms display updates.

Pinned ESP32 `mphalport.c` inspection subsequently found that
`mp_hal_delay_ms` waits one tick at a time and reacquires the GIL between those
waits. The next bounded experiment is `coffee_uart.display_ui_wait`: release
the GIL once, block the existing display thread for the requested FreeRTOS
interval, then reacquire once. The Python sleep fallback remains for older
firmware and host tests. It adds no task, buffer, control change or publication
deadline change. Positive sub-tick waits use one tick. The existing profiler's
sleep metric measures the entire call, including final GIL reacquisition.
Firmware `20261104185537` (source `6d428fc`, release
`1be752a24f53a9f587fba9a2f8959d8b802aad0238c722d4d47bbac74e87e7e3`)
was confirmed GOOD after activation sent once, with no activation replay. All
174 release tests passed. The app image is 10,019,328 bytes, within the existing
10,027,008-byte slot. On runtime `0200000000a1-19290`, the same machine-on,
full-60-point workload recorded 54 frames. Average frame-start interval was
423,386 us versus 582,458 us in the preceding sample (27% lower); average wait
was 332,865 us versus 500,237 us. Maximum interval was 1,046,134 us and maximum
wait 1,117,507 us. The measured mechanism improves the average, but does not
eliminate scheduling outliers; these short sequential samples do not establish
a hard timing bound.

Average composition was 65,409 us, maximum 683,567 us; whole-frame maximum was
712,643 us. There were 37 native renders, zero stale skips and zero display
errors. Status reported fresh output and no worker error. The actual captured
screen showed both traces and firmware identity. Brew worker minimum observed
stack margin remained 684 bytes. All profiler instrumentation was restored.
The machine was returned to off and its off state verified; no shot was started.
Evidence: `/private/tmp/coffee-ready-wait-profile.json`,
`/private/tmp/coffee-ready-wait-live.png`, and
`/private/tmp/coffee-ready-wait-20261104185537-observation.json`.

After live checks and release-file preparation, a fresh OTA receive could not
allocate its 16 KiB internal DMA buffer. Before final activation, the largest
internal free region was 12,288 bytes; the installed release remained GOOD and
no activation had occurred. Restart with the machine off permitted upload.
This also reproduced without the earlier native-emitter experiment, so that
experiment is not a sufficient explanation. A separate heap-lifetime
investigation should compare the internal largest block across idle, active
traffic, capture, profiling and file preparation; do not infer the allocation
owner from total PSRAM or attribute this to rendering without evidence.
