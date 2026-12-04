# Shot control before storage initialization

Device firmware `20261104152840`, runtime `80456b4e21a0-19921`, retained
`application_health_confirmed` at 85,973 ms after startup, with storage's final
checkpoint `storage_initialization_returned`. Its last output-stop result was
`Immutable shot output target is unavailable.` for shot
`dd1854dda6e094da9845d285c88c0d32`. That shot is absent from SQLite. Recording
health reported queue high-water 16, one dropped event and loss generation 1;
storage and SQLite subsequently reported ready without an I/O error.

The selected recipe subsequently read back as Pinoro revision 7, 40 g in 30 s,
75% pump request; flow control and output stopping were enabled. Pump state
retained a 100% shot recipe request. This is consistent with a shot starting
before the selected recipe was restored. The exact failed-shot start timestamp
has not been recovered, so this remains a causal inference, not a reproduced
device test.

Previously every supported database open ran `PRAGMA quick_check(1)` before
reading the selected recipe or draining recording events. This traverses
historical pages while native machine forwarding and shot recognition are
already running. Normal startup now uses SQLite journal recovery and ordinary
schema/page validation; whole-database checking remains for empty-schema
recovery and new database creation. Recipe publication also precedes loading
optional learned corrections.

The production store/VFS host witness reopens the existing large-recording
fixture and restores its selected recipe with a bound on bytes read. It fails
before the change at 2,732,148 bytes and passes afterward at 41,076 bytes. Existing
recordings remain readable, and the real SQLite recovery, recorder/store and
SD sector retry witnesses pass. These are host results, not device startup
timings or physical shot acceptance.

The missing ready graph had a separate deployment cause: saved display override
`f8211d34ccff90f80ec21485ba09738cbaac8edcb18a2a7297a51a0bd743ae71`
called `task_display.compose` without the new `legacy_graph` argument. It was
backed up to `/flash/user-ui/backup-f8211d34-before-ready-fix.py`; a
revision-guarded workspace reset selected the shipped baseline
`41bc8b2e6974abddfba73d50a21c1ff64d7484233f52663ec650a8d99864ce5e`.
Graph pixels and a fresh shot's target, flow adjustments, automatic stop and
persisted history still require device verification.

## Installed result

Firmware `20261104160530`, source `3975fdd0e730c3275a6d410a238d3af66d556a3d`,
release `7db948b552e364e83267ba7941a65723fbbff44e55104f10cf7a230918845c06`
is installed. Runtime `80456b4e21a0-19177` confirmed GOOD at generation 266,
slot 1, with application health confirmed at 34,228 ms after startup. The
preceding power-on boot of the old firmware confirmed at 67,919 ms. These are
individual observations with the machine switched off, not matched repeated
startup benchmarks.

The first installation attempt fell back after the 150-second boot deadline.
Its retained timeout joins candidate generation 260 to the startup checkpoint
`release_payload_cold_install`; it had not reached storage initialization.
The 41 application files in this release differ from the installed predecessor
only in `controller/version.txt`. Preparing a separate candidate directory under
the running GOOD firmware, verifying every destination file digest and the
whole release identity, and then committing its `.installed` marker allowed a
new activation generation to use the cache-hit path. The original working
release was preserved. Do not repeat an unknown activation or bypass the
release-file verification to recover this failure.

After deployment, native selection read back Pinoro revision 7, 40 g, 30 s,
94 C, 75% pump request; target-flow control remains enabled. Storage and the
shot store are ready without errors, with zero dropped recording events in
this runtime. The browser list endpoint completed in 0.334 s; both latest
stored complete-recording endpoints completed in 2.275 s and 2.922 s and
included pressure events. The missing failed shot was not recovered.

The display is using the baseline with no saved override and no reported
render error while the machine is off. A prior active-traffic measurement
found that composing the ready temperature/heat graph could exceed the
one-second publication window. That performance issue remains unresolved;
the temporary native-emitter experiment was reverted. Physical verification
of automatic stopping, target-flow control, recording through settled weight,
and the ready graph under active traffic remains pending; the user declined
a verification shot during this deployment.
