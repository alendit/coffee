# Shot history performance investigation — 2026-11-01

The complete stored shot now loads in one HTTP request, including every scale
event. On the final installed firmware, the median fell from 36.34 s to 1.71 s
without additional scheduled polling, and from 42.31 s to 2.48 s alongside
state polling. The final 20 loads matched the original metadata, 111 machine
samples, and 535 scale events exactly. The dashboard was reloaded and its
selected recording refreshed successfully on that same release.

## Baseline

Measured firmware: `20261101083903`; hardware-profile SHA-256:
`f59ced59399a3a5ee2c3bab5cadf452cdf77ef8e571a0f023f16e13f039fc147`.
Native release identity:
`772c64b61221da083a568dc4d50e18bb2592851beb8050490045ee355620f53c`.
Shot: `a9aeca4a72a3bd660fe3f55fca28b94a`, 50.7 seconds,
111 machine samples and 535 scale events. The machine was physically switched
off during the matched baseline. Active browser traffic was represented by
non-overlapping `/v1/state` requests scheduled every 1.2 seconds.

| Workload | Complete load, trial 1 | Trial 2 | Requests per load |
| --- | ---: | ---: | ---: |
| No additional scheduled polling | 40.91 s | 31.78 s | 55 |
| Alongside state polling | 42.24 s | 42.38 s | 55 |

These host measurements omit the browser's additional 50 ms pause after every
read, approximately 2.75 seconds per load. Both complete traces matched across
all four trials. Two trials per workload describe the observed range, not a
tail-latency distribution.

A temporary RAM probe separated the small-page costs on the original firmware:

| Operation | Native job wait | Raw job read | Decode residual | Writer drain |
| --- | ---: | ---: | ---: | ---: |
| Metadata | 373 ms | 6.5 ms | 17 ms | 7.2 ms |
| Machine page | 315 ms | 5.9 ms | 41 ms | 5.0 ms |
| Scale page | 340 ms | 7.1 ms | 58 ms | 17.6 ms |

The raw-read and decode columns are included in the wait column. The probe
does not split the old native wait into SQLite, serialization, and scheduling.
It sampled both `idle` and `shot-query` storage states. The probe was restored
successfully. An earlier busy CPU sample occurred under a different workload;
it is not the matched baseline. With the machine off, the later 5.95-second
CPU sample reported about 53% total CPU utilization.

## Implementation and repository checks

The old path amplified a small native-page delay across 55 network requests,
repeated JSON decoding/encoding, and a browser-imposed pause after every read.
The new `/v1/shots/:id/recording` endpoint returns both datasets together.
Recording operations use at most 80 object rows or 256 compact rows, with the
same 32 KiB native JSON bound. The HTTP owner copies bounded 4 KiB slices and
streams native JSON without rebuilding every row in Python. Each database page
finishes before network writes. One page can be prefetched while the current
page is consumed; no extra storage owner or task was added. Ordinary workspace
page operations retain their 16-row admission and 4 KiB limits. The recording
deadline remains 10 s.

The browser requests `format=columns`. Field names occur once per section,
followed by row arrays; scale sample and quality events use separate schemas.
Browser expansion restores the existing object shape, including explicit nulls
and omitted fields. This reduces the measured diagnostic response from about
242 KB to 57 KB without dropping readings or changing precision. The native
result remains bounded even when wide values require reducing a page's row
count. The reference shot now needs five native jobs: metadata, one machine
page, and three scale pages.

The fixed SQLite PSRAM heap is 1 MiB with a 64-page cache, replacing 512 KiB
and 16 pages. The native query path uses preallocated PSRAM rather than a large
stack result. Two unconditional zero-delay page-loop sleeps were removed after
a temporary device probe attributed 0.54–1.56 s to those nine scheduler hops.
Pending-job waits and network drains still yield.

Compression was measured separately. A 12-bit DEFLATE window added several
seconds; a 9-bit window and coalesced output improved object responses. The
compact candidate still loaded more slowly with gzip: 1.91 s versus 1.52 s
median without additional polling, and 2.48 s versus 2.19 s with polling, five
trials each. Compact responses therefore use identity encoding, including for
gzip-capable browsers. Object responses retain gzip negotiation.

The browser consumes both datasets from the recording response. It caches a
closed shot only when both sections are complete, and refreshes shots whose
scale tail remains open. A failed payload read discards that partial page and
returns valid JSON with the affected section marked incomplete.

Focused browser, HTTP, native transport, production-driver integration, SQLite
storage, profiler, and stack-checker witnesses cover the changed path. Parent
acceptance passed 217 tests with one optional upstream-source compilation check
skipped, plus the browser suite. The final encoding change passed all 30 route
tests; the profiler improvement passed 31 tests and a real device request.
Native witnesses cover mixed event kinds, nulls, maximum-width values,
constrained-buffer pagination, large databases, migration, allocation failure
and recovery. Route witnesses cover prefetch ordering and partial-page rollback.

The final linked native query frame is 80 B against its unchanged 512 B cap;
it was 592 B before the PSRAM result correction. The final telemetry stack
checker passed. An earlier linked candidate modeled the shot-owner maximum at
5,520 B, leaving 624 B beyond its required 2,048 B reserve in an 8,192 B stack.
The full storage checker still stops on the separate OTA diagnostic
`confirmation handler reaches no compiled confirmation core`; a successful
whole-checker result is not claimed.

`tools/profile_runtime.py http --path recording --recording-format columns
--shot-id <id> --gzip --count 1 --output <file>` now reproduces the browser's
representation and reports the actual encoding. Its bounded complete-response
read replaces the old 16 KiB truncation. Diagnostics distinguish queue wait,
SQLite, native JSON, payload copying, Python encoding, compression and drain.
The external end-to-end timer includes request admission and final delivery;
in-body diagnostics stop before the final diagnostics/flush and overlap when
prefetch is active, so phase counters must not be added into a total.

## Device acceptance

Installed main and matching built recovery version: `20261101174441`.
Source: `16248eff46a489b649de6a1fa48e8794f2ac7dcc`.
Release: `70aeddf222e51652cc7c8876e0e0933fef098031a0b5ecad4b87202a5e20e134`.
Main image SHA-256:
`b588787ca7a03f35441a27090e4370b8c4793b921509a2aa5b5dd4f5661a1242`.
Main size: 9,985,744 B of 10,027,008 B; 41,264 B remain.

The release was built from the attached isolated worktree, excluding concurrent
stop-input timing changes. Those changes were preserved in the original
checkout. The stack and checker corrections were also integrated into main.

The final upload and activation were sent once. The controller confirmed this
candidate as GOOD at generation 186; the startup record reports confirmed
application health at 81.175 s. Host observation confirmed the same image and
transaction after 145 s. The device watchdog was not modified.

Earlier deployment was obstructed by a mismatch between the running image and
the recorded GOOD identity. Recovery restored the recorded image before a
guarded update. One earlier candidate attempt hit its 150 s boot limit and
rolled back; the same candidate subsequently booted successfully, and that
transient cause remains unproven. The final release above booted successfully.
USB was used to leave ROM boot mode through a read-only MAC command followed
by watchdog reset; no flash erase or bootstrap overwrite was performed.

The final timings combine ten gzip-advertising and ten identity-advertising
requests; all received identity-encoded columns. Each request independently
verified all metadata and every row against the original reference, both EOF
flags, and the absence of a recording error.

| Final workload | Trials | Median | Minimum | Observed maximum | HTTP requests/load |
| --- | ---: | ---: | ---: | ---: | ---: |
| No additional scheduled polling | 10 | 1.714 s | 1.458 s | 2.659 s | 1 |
| State polling every 1.2 s | 10 | 2.481 s | 1.845 s | 2.987 s | 1 |

The first final load after reboot took 2.659 s, including 708 ms in SQLite.
Subsequent SQLite work was about 207–250 ms per complete shot; native JSON
encoding was 88–111 ms. Writer drains ranged from 628 ms to 1.822 s and account
for much of the remaining variability. The remaining latency is measurable;
subsecond or instantaneous loading is not claimed. These small samples report
observed maxima, not a reliable p95 or p99 distribution. Existing browser tabs
were not synthetically controlled; “no additional polling” describes the probe
workload, not an assertion of zero background network traffic.

After the final loads, the shot store was ready with no reported error or queue
drops. Native internal RAM was 51,471 B free, largest block 30,720 B, minimum
38,083 B; PSRAM was 5,728,340 B free, largest block 5,636,096 B, minimum
5,705,568 B. Storage's minimum stack headroom was 1,504 B, including startup;
an earlier candidate had 1,520 B. A separate 5.58 s idle CPU sample measured
about 51% total busy time versus about 53% in the 5.95 s baseline sample.
These short samples do not establish a general CPU reduction.

The browser displayed version `20261101174441`. Reloading Shot history and
clicking **Refresh selected recording** produced **Full shot loaded · 111
samples** and **535 scale event(s) · all recorded events loaded**, with the
machine, weight and flow charts visible. Temporary RAM probes were restored;
the final timing checks used the built release. The physical machine remained
switched off; no live coffee shot was part of this acceptance.

Local raw evidence is retained under `.local/shot-history-20261101/`: baseline
and response reference; final 20-trial equality/timing report; compact encoding
comparison; OTA observation; CPU and memory/health snapshots; linked query-frame
check; and the reusable profiler's columns response. These local artifacts are
not committed. The reusable profiler request succeeded with 111/535 rows and
both EOF flags, completing in 1.830 s on the final release.

## Recording and browser follow-up, 2026-12-14

Opening History on build `20261214094715` took 5.74 s median in five
browser trials. The selected Cremina recording was incomplete. A review
read ran ahead of the recording, and the browser fetched the saved profile
through a second request and a job poll before drawing.

The history request now includes the pinned stage definitions and limits
thermal context to heat loading and the drip tail. The recording endpoint
without `view=history` still serves the full trace. In local replay the
complete response fell from 41,734 to 28,475 bytes and the incomplete one
from 15,695 to 11,572 bytes, including stage definitions in the new sizes.
Machine intervals, pressure and scale rows matched exactly. The charts
were visible with the review response held back.

The same investigation found that closing one thermal trace could occupy
the storage worker while the next shot was recording. In five host runs
of the production SQLite fit scenario the median close CPU time fell from
15.80 to 1.11 ms. Three thermal page reads replaced 310 thermal and 310
machine page reads. Gain, delay, support and error matched. The device
queue counters cover the whole boot, so they cannot prove which operation
blocked a particular shot.

For device acceptance, repeat the timed selection with state polling active
and compare the full and history responses. Record consecutive shots across
thermal close and check queue high water, the change in drop counters,
stage exits and independent sample timestamps.
