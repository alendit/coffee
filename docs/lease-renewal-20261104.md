# Native lease renewal

## Command-dispatch failure, 16 November 2026

Installed firmware `20261116075840` retained `armed=false`,
`reason=brew_button_lease_renew_failed`, with both custom-control preferences
still enabled. Native command 6 had successfully admitted output-stop settings
for request `876c8f36d3f457ce3909a392435a2bc6`; its stop decision timestamp was
zero and its state was subsequently cancelled. No explicit revocation was
recorded. The shot query returned `shot does not exist`, so there is no complete
persisted trace for this short failed attempt. The diagnostic capture is
`.local/perf/20261116-brew-lease-failure.json`.

The native task dispatched a management command **instead of** running its
control cycle. Commands therefore skipped session/button/output renewal,
heater control and shot-state progress for that 200 ms deadline. For example,
after a renewal at 0 ms, a cycle at 199.999 ms is just before renewal is due;
an output-stop settings command at 400 ms skips renewal entirely, and the next
cycle at 600 ms encounters the already-expired 500 ms button claim. This is
compatible with short execution times: the device recorded a 10.314 ms maximum
whole iteration and 1.360 ms maximum bridge time. Those maxima do not measure
scheduling gaps.

The task now processes the admitted command and then runs the ordinary control
cycle on the same deadline. Session/button/output renewal also precedes pending
recorder-terminal retries, so storage completion cannot starve the retained
button claim. No lease duration, freshness limit or ownership rule changes.
The existing `vTaskDelayUntil` schedule remains unchanged. ELF replacement
still runs after disarming, and its management frame returns before entering
the control frame.

The earlier `ed821fc` fix recovered from PID sample-timing errors and retained
the control path through thermal loading. That fix remains present. This
failure occurs earlier, in task dispatch and claim renewal, before PID recovery
can run. The regression witness uses the production runtime and control core;
it must distinguish skipped command cycles from actual lease expiry after the
owner has stopped running.

The regression admits output-stop settings through the actual command slot
while using the real control core. With the previous production runtime it
fails with `brew_button_lease_renew_failed`; with the fix it preserves the
armed, engaged shot and makes no stop decision. All 77 focused native brew,
renewal, data-plane, output-stop and temperature tests pass. Existing stop
tests now arrange their input faults before the decision cycle rather than
depending on command admission to postpone that cycle.

Deployed firmware `20261116091249` (source `7cc6b68`, fix `1bc8c80`), release
`adde74094eb56526b5938b537b27363d70af25b3b493b87d6f827bb62a5f2327`.
Main/recovery build and stack checks passed. Deployment reported `GOOD` and
runtime ready, with the machine plug verified off; evidence is in
`.local/deployments/20261116-091601-657725`. Custom controls remained armed
through the subsequent 30.295 s idle profile. The native brew worker used
0.491% of one core; its since-boot maximum iteration was 2.231 ms and maximum
bridge call 0.350 ms. The expected off-machine reason was `stale_gicar`, and
no shot was active. This is idle health evidence, not a matched active-shot
performance comparison or physical-shot acceptance. Profile capture:
`.local/perf/20261116-brew-command-cadence-idle.json`.

## Renewal bridge

The heater owner renews its 500 ms lease every 200 ms from the native brew
worker. The armed session renews its 60 s lease every 20 s. Neither depends on
Python or display scheduling.

Before this change, `coffee_uart_brew_renew` acquired the control mutex twice
and entered the generated-command admission barrier between acquisitions.
That barrier could poll for up to 800 ticks while commands drained. Extending
an expiry does not require draining commands or changing their admission.

Renewal now takes the existing control mutex once, validates session/owner/epoch,
extends the deadline and publishes the derived ownership cache before unlocking.
The existing core may expire other owners during renewal, so that cache update
remains necessary. The lock covers bounded native state operations; renewal
does not allocate, log, perform I/O, call Python or acquire a transmit mutex.
This still shares the control mutex with native frame processing and is not a
claim of zero contention. Claim/program/release retain their existing fences.

`tools.test_brew_renewal` compiles the actual production bridge functions with
the production control core. A simulated command that cannot drain does not
delay or prevent renewal. The previous bridge fails the same witness. The
witness checks one mutex acquisition per renewal, 10,000 renewals without any
admission barrier, unchanged duty/window phase, and expiry/revocation/epoch
races. These are behavioral host checks, not device latency measurements.

The broader native-transport suite has four unrelated failures reproduced
against unchanged HEAD: graph-parser and display-wake witness stubs, pressure
retry expectations, and the configured UART pin expectation. They are outside
this renewal change. The existing barrier-reference test now applies to the
three bridge operations that still use the barrier.

## Verification and installation

Implementation commit: `d93eb83`. Firmware `20261104205546`, stamped source
`dc05129`, passed 175 release checks and the browser suite. The focused brew and
native transport run passed 107 checks after excluding the four baseline
failures above. The main image is 10,019,248 bytes, 80 bytes smaller than the
previous image, and fits the 10,027,008-byte slot.

Release `cc3691e1d655684c3f065958a7d54feea954e2dccff66cfd6a6fd6e5aa55b758`
was activated once and confirmed GOOD in slot 0, generation 291. Main image
SHA-256: `773192dd4747c1abbc04b739d82971761d8fd773d60b3b575ebeee08f0de56f6`.
The previous GOOD firmware remains in slot 1. No extra reset was needed.

At 100,105 ms uptime the native worker remained loaded and armed, past the
session's 60 s expiry period. It was inactive and blocked on `stale_gicar`, as
expected with the espresso machine off. Maximum recorded native bridge time
was 57 microseconds; that machine-off workload does not exercise the heater
owner renewal and is not an active-traffic performance claim. Worker stack
minimum free space was 824 bytes. The machine remained off throughout.

The passive OTA report is
`/private/tmp/coffee-lease-renewal-20261104205546-observation.json`; build,
prestage and OTA logs share the `/private/tmp/coffee-lease-renewal-` prefix.

## Machine-on timing capture

Measured firmware `20261104205546`, runtime `0200000000a1-19034`, with normal
machine traffic and the live ready graph. No shot occurred: every sampled
phase was `waiting_for_start`, and algorithm steps remained zero. This measures
the session lease and waiting cycle, not the heater-owner lease or shot PID.

A 120 s RAM-only sampler read native status with a requested 50 ms asyncio
delay. Python scheduling stretched that delay: 344 observations over 119.747 s,
median interval 271 ms, p99 1,097 ms and maximum 1,510 ms. Consequently the
cycle figures below describe sampled latest-cycle values, not every native
iteration or a native scheduling-jitter measurement. The native measurements
include the whole owner cycle and its bridge waits.

| Measurement | Result |
| --- | --- |
| Sampled whole native waiting cycle | median 1.425 ms, p95 3.128 ms, p99 3.330 ms, max 4.028 ms |
| Observed nonzero bridge durations | 114 and 135 microseconds; only two observations |
| Cumulative bridge maximum after capture | 440 microseconds since boot, not an interval maximum |
| UART LCC to GICAR | 7,415 forwards; p99 <=250 microseconds; all <=1 ms |
| UART GICAR to LCC | 26,676 forwards; p99 <=250 microseconds; all <=500 microseconds |
| UART incomplete forwards / write-lock timeouts | 0 / 0 during capture |
| Python display frame-start interval | mean 585 ms, maximum 1,455 ms; 57 intervals |
| Whole Python display frame work | mean 79.5 ms, maximum 414.5 ms; 58 attempts |
| Native display presentations / errors / stale skips | 45 / 0 / 0 during display capture |

UART figures use differences of the native histogram buckets; upper bounds
are bucket limits, not exact maxima. The larger cumulative UART maxima were
already present before the window and did not increase. Display profiling
used the existing `tools.profile_runtime.run_render` for 30 seconds and
confirmed restoration before transferring results. It also yielded a valid
34 s task-CPU interval: storage used 63.10% of one core and the native brew
worker used 1.38% of one core. These are execution CPU shares, not periods or
wall-clock durations.

A second `tools.profile_runtime cpu --wait 60` run, with display wrappers and
the polling sampler removed, produced a valid 62.800256 s native interval.
Storage still used 63.13% of one core. This confirms that the heavy storage
load was not created by those probes. The raw capture queue was 27–29 entries
deep out of 32; its dropped-record counter rose from 89,657 to 118,529 over
166.011 s (about 174 records/s). The shot queue reported zero drops and storage
reported zero I/O errors. These are raw UART capture drops, not evidence that
shots were lost.

The storage owner was processing `capture-write`; source inspection shows it
writes queued raw records and continues immediately while records are waiting.
Sustained capture load and display stalls are established; this measurement
does not establish the exact causal link between them. It also does not prove
heater renewal performance during a shot. Temporary sampler and render state
were confirmed absent afterward. Machine power was left on as requested.

Artifacts:
`/private/tmp/coffee-live-timings-20261104205546.json` and
`/private/tmp/coffee-live-unwrapped-cpu-20261104205546.json`.
