# Shot flow controller capture

Flow debug capture is disabled by default and is independent of flow learning.
When enabled, two fixed PSRAM slots hold one active shot and one ended shot
waiting for the storage task. Each slot holds up to 640 control decisions and
640 pump command outcomes, enough for 128 seconds at five records per second of
each kind. The two slots together are statically bounded to 512 KiB. A full
slot drops only debug records; it never spills to storage while a shot is
active.

The storage task writes the slot after the terminal shot record has passed the
existing admission path, and waits if another shot is active. Rows live in schema version 13 table
`shot_flow_debug_events` and follow the shot's normal purge lifecycle. A start
snapshot records the runtime and shot IDs, model/settings/calibration and prior
posterior. An end snapshot records the future model and posterior after the
shot, including any eligible learning promotion or explicit settings edits.

Format version 1 payloads are packed little-endian. Monotonic timestamps ending
in `_us` are microseconds. Pressure is millibars, weight is centigrams, scale
flow is centigrams per second, drive values are percent, and target/predicted
flow values are grams per second. The event envelope contains a per-shot
sequence, monotonic event time, kind, format version and opaque payload bytes.
Decisions append an optional signed 16-bit `flow_error_percent`: +10 means the
shot-local estimator multiplies frozen model flow by 1.10, so inverse control
requests baseline flow equal to target / 1.10. It records the correction applied
to that decision, or zero while ramping or pressure limiting. Older V1 decisions
omit this tail and decode with zero correction.

The native estimator resets each shot. It observes log(actual/model) using the
existing delayed acknowledged-drive/pressure history, sustained-flow eligibility
and OPV exclusions. A scalar Bayesian update combines scale observation noise
with initial coefficient uncertainty plus 0.15 log-space mismatch deviation;
state variance grows by 0.05 squared per second between observations. Evidence
is accepted at most every 500 ms. Model coefficients and delay stay frozen;
post-shot fitting still receives the original, uncorrected observations.

Settings use `GET`/`PUT /v1/flow-debug-capture` with `{ "enabled": boolean }`.
Shot-specific data is available through the dedicated bounded route
`GET /v1/shots/<shot-id>/flow-debug?offset=N&limit=4`; ordinary state and shot
recording responses do not embed debug rows. `python tools/fetch_flow_debug.py
<base-url> <shot-id> <output.jsonl>` pages until EOF and checks shot identity,
row sequence, version and payload encoding before writing records.
The JSONL includes decoded fields in `data`, readable event names and command
elapsed time, while retaining `payload_hex` for exact inspection. Invalid
prediction floats decode to `null`. The decision's learning-context flag is a
context check; the `learner_updated` flag and observation count show an actual
accepted update. Its prediction error compares current readings, rather than
the learner's delay-aligned residual.

The setting is stored as `coffee_flow_dbg/enabled` in NVS. Actual packed rows
are 293 bytes per snapshot, 76 per decision and 47 per command: 615 bytes/s at
five decisions and five commands per second, plus two snapshots per shot.
The two PSRAM slots use 165,376 bytes in the current native layout. These are
payload/RAM sizes, not measured SD write throughput.
