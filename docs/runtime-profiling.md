# Runtime profiling

The health workspace exposes an on-demand per-task sample:

```python
sample = workspace.area("health").runtime_profile()
```

The first call establishes a baseline. Later calls report `interval_us`, each
task's `delta_us`, and `cpu_share_percent`. Shares divide task time by
`interval_us * core_count`, so idle time remains visible in the denominator.
The CoreS3 build has two cores; both FreeRTOS idle tasks are included. Python
workers retain the kernel name `mp_thread`; the `role` field identifies
`brew_storage`, `control`, and `workspace` after each worker registers at
startup. The display owner is the native `coffee_display` task; older releases
also had a Python `display_ui` worker.

To measure ordinary idle work, collect the two samples in separate completed
workspace requests and wait on the host between them. Sleeping inside a
workspace job suspends that worker's normal queue polling for the interval and
can hide its CPU cost. Keep browser polling and machine traffic consistent
between comparisons; short sampling requests still add some measurement work.

Counters use the global 1 MHz ESP timer and a 64-bit run-time type. The kernel
snapshot adds the currently running task segments through the sample time.
Interrupt time between task switches is charged to the interrupted task; there
is no separate ISR row. A task's `id` is paired with `runtime_id` for boot
identity. The task-list generation detects task creation and deletion, even
when a task appears and exits between calls. Changed task sets make the interval
`complete: false`; `created_ids` and `deleted_ids` identify tasks visible at
the sample boundaries. A task deleted before the next snapshot cannot provide
its final counter, so those intervals remain explicitly incomplete.
Kernel counter discontinuities and invalid prior counters produce a new
baseline-only sample instead of a misleading delta.

Collection is capped at 64 tasks. On overflow the API returns
`error: "capacity_exceeded"` with `required_task_count` and no partial task
rows. It copies task names while holding the kernel task-list lock, skips stack
watermark scans, then builds Python dictionaries after releasing that lock. One
snapshot may run at a time; concurrent calls return `busy: true`. The raw task
records use one bounded PSRAM scratch buffer. The `snapshot_us` field measures
the protected kernel collection; `native_total_us` also includes native result
formatting.

The compiled `20261018143354` ELF gives each raw task row a size of
48 bytes,
so the 64-row scratch buffer retains 3,072 bytes of PSRAM after the first
sample. The two UART histograms add 72 bytes of fixed counters from their
field sizes and alignment. The enabled image's exact heap delta and temporary
MicroPython result-object peak remain unmeasured.
Profiling adds no task-stack scan and changes no task-stack size.

Persistent, low-frequency heap and task-stack samples are kept separately from
the high-rate UART capture ring. See [resource history](resource-history.md)
for the authenticated fetch command, offline comparison, and retention
behavior.

Run-time accounting is selected at build time. Calling the profile API less
often does not disable accounting; a true accounting-off comparison needs an
image built with the FreeRTOS option disabled. Compare otherwise identical
disabled and enabled images under the same workload, with profile polling off
to measure context-switch accounting overhead. The on-demand sample separately
reports collection latency. `native.status()["runtime_profile_available"]`
reflects whether the current image enabled task accounting; the snapshot method
remains present in both builds so the disabled image can report that it is off.

`coffee_uart.status()` also includes `rx_to_tx_fifo_histogram`, split by
direction. Each completed chunk is measured from the existing capture-schema
`rx_read_us` point, after `uart_read_bytes()` returns, through TX FIFO enqueue.
The six bucket counts use upper bounds of 100, 250, 500, 1000, and 2500
microseconds, with the last bucket above 2500. `incomplete` counts chunks that
did not enqueue completely; `saturated` indicates a counter reached its bound.
This interval includes native processing, synchronization, and buffering. It
excludes time spent accumulating bytes in the RX driver and time for bytes to
leave the TX pin. Capture schema revision 3 already contains both RX-read and
TX-enqueue timestamps, so the same interval can be derived from captures made
by the runtime-statistics-disabled image. These counters do not establish
end-to-end wire latency or packet delivery at the machine.

## Host probes

`tools/profile_runtime.py` uses the controller config and private-token loader
from `tools/workspace.py`. Each measurement command requires `--output` so the
full sample is saved outside the controller without printing credentials:

```sh
python -m tools.profile_runtime --config .local/workspace.json cpu \
  --wait 5 --output .local/perf/cpu.json
python -m tools.profile_runtime --config .local/workspace.json display \
  --wait 30 --output .local/perf/display.json
python -m tools.profile_runtime --config .local/workspace.json http \
  --path state --count 10 --interval 0.2 --timeout 5 \
  --output .local/perf/http.json
python -m tools.profile_runtime --config .local/workspace.json render \
  --duration 5 --output .local/perf/render.json
python -m tools.profile_runtime --config .local/workspace.json render \
  --wake --wake-seconds 10 --duration 5 \
  --output .local/perf/render-awake.json
python -m tools.profile_runtime --config .local/workspace.json render-cleanup
```

The CPU command calls the published `workspace.area('health').runtime_profile()`
twice, in separate short workspace jobs, and waits on the host between them.
It preserves both returned samples, accepts a delta only when boot identity,
sample timestamps, interval, counters, and task deltas agree, and reports the
native two-core share beside a separately derived one-core percentage. The
first result may be baseline-only. Another profile reader between samples
invalidates the pair rather than producing a partial CPU table. Workspace
submission, receipt polling, and result transfer add some measurement work;
there is no target-side sleep during the measured interval.

Native brew status separates `native_last_step_us`/`native_max_step_us`, which
time only the algorithm call, from `native_last_cycle_us`/
`native_max_cycle_us`, which time one complete brew-owner iteration. The cycle
includes servicing a ready management command and any synchronous claim,
program, renew, or release bridge calls; it excludes the following 100 ms task
period delay. `native_last_bridge_us`/`native_max_bridge_us` report the sum of
those task-owned bridge-call durations within one iteration, including their
existing command-settle and lock waits. They do not include asynchronous
revocation from another task or time for bytes to leave the UART. The added
measurements add two timestamp reads and one status-sequence transaction per
iteration, plus two timestamp reads per bridge call. They use scalar status
fields with no heap allocation or new runtime mutex.

The HTTP command uses a new authenticated connection for each read-only GET.
`connect_ms` measures connection establishment. `first_byte_ms` is measured
from request start until response headers have arrived, so it includes connect
time; total time includes reading the bounded body. Only `/v1/state` and
`/v1/config` are accepted. The artifact records status, timing, byte count,
and errors, not response bodies, request headers, host secrets, or tokens.

The `display` command combines the same CPU pair with native cumulative display
counters. It reports owner cycles per second and actual completed LCD
presentations per second separately. Mean preparation time includes the whole
owner cycle before transfer: native telemetry/model updates, sound service,
layout resolution and drawing. Push time includes wake, bus transfer and the
display completion wait. These timings describe presented frames; sleeping or
unchanged frames skip that work. Four 64-bin histograms use 5 ms buckets for
cycle intervals, presentation intervals, preparation and push durations; the
last bucket is 315 ms or longer. Report percentile bounds rather than invented
precision. Native counters require no Python wrappers, per-frame allocation or
extra worker. The layout generation is an edit counter, not a frame counter.

The 15 November native-rendering measurement
records the installed firmware, comparable warming workloads, live-edit check,
actual presentations, deadline timing, CPU use and remaining costs.

The older `render` command is retained for profiling firmware with a Python
compositor. It wraps the registered display runtime and its native
publisher in RAM for the sample, records compositor call counts and
phase totals/maxima, and stores native `display_render_last_us` and
`display_push_last_us` separately from their since-boot maxima. Frame rate is
the Python compositor attempt rate; the native render counter delta reports
presented work. Identical publications refresh freshness without advancing
the native content generation or redrawing the LCD. Zero native renders on
an unchanged awake screen is therefore expected; use the Python attempt count
and freshness status to distinguish it from a stalled compositor.
These phases overlap and must not be added together. By
default the command does not wake the panel. `--wake` explicitly requests a
temporary 1..30 second display wake using the current runtime identity; it does
not touch machine I/O. It discovers the display instance on its next compositor
frame, without relying on workspace callable internals. The compact workspace
response stays below the job-output cap; after the measured snapshot, it
restores wrappers before transferring the full measurement and CPU profile in
bounded chunks.

Before installing wrappers, render writes a local cleanup record and the
target reserves one named state slot. It refuses to replace an existing
probe. Normal completion and measurement failures restore every wrapper in a
`finally` path. If the host exits unexpectedly or restoration cannot be
confirmed, rerun the printed `render-cleanup` command with the same `--config`
and `--state`; it reconciles the same target state and never replays the
installation. A changed runtime ID means the RAM-only wrappers were cleared by
reboot. If cleanup is unconfirmed, keep the state file and do not start another
render probe until cleanup succeeds. The CLI prints the exact cleanup command
to stderr and writes it in the evidence file. If Ctrl-C interrupts sampling,
the command still attempts cleanup and writes an interrupted result; an
unconfirmed restore leaves the state file for the printed cleanup command.
