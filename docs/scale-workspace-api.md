# BOOKOO scale workspace API

The `scale` workspace area exposes a native BOOKOO Themis acquisition owner.
Bluetooth stays off at boot. Start it explicitly, then inspect the returned
status and call `scan()` when discovery is needed:

```python
scale = workspace.area("scale")
scale.start()
state = scale.status()
```

Initial discovery without a saved address and explicit `scan()` use an
eight-second scan window. When `state` is `selectable`, choose a listed
candidate using its `candidate_id` and `scan_generation`:

```python
scale.select(candidate_id, scan_generation)
```

The chosen address and address type are persisted in the existing Coffee NVS
namespace. Reconnects use that exact identity; they never fall back to another
nearby scale. Candidate handles expire when a new scan begins. The owner
discovers service `0x0FFE`, notification characteristic `0xFF11`, command
characteristic `0xFF12`, and the notification CCCD from the GATT database.

`status()` returns the latest coherent notification with signed `weight_cg`,
`filtered_weight_cg`, reported `reported_flow_cg_s`, `scale_timer_ms`, display unit,
battery, smoothing, and raw byte 18. It also reports sample age, freshness,
receive timestamp (`sample_received_us`), sequence, connection generation,
malformed input, stale-generation input, handoff loss, discovery candidates,
startup stage age, the fixed 15-second startup deadline, and internal/PSRAM
heap snapshots. A disconnect or startup failure invalidates live telemetry
immediately; later recording can align samples by their receive timestamps.
The `brew_timer` member reports the automatic timer's reset/start/stop
dispositions, shot and connection identities, phase boundary and actual command
timestamps, transport status and reason. A `transport_complete` disposition is
a successful ATT write completion, not confirmation that the scale's physical
timer changed; `physical_confirmation` remains `unconfirmed`.
Before service discovery, the native owner uses an already completed ATT MTU
exchange reported by NimBLE for the matching connection generation, or starts
its own exchange when no completion has been reported. This per-connection GAP
event can arrive before the manager processes the public connect event, so its
handle and generation are retained together. A pending request or a bare
`BLE_HS_EALREADY` is not treated as success: if it precedes the GAP event, the
owner waits for that matching event against the original five-second setup
deadline. `last_error_stage` reports `mtu_exchange` if no matching completion
arrives by that deadline, the request fails asynchronously, or the local call
is rejected for another reason.
The CoreS3 profile also enables NimBLE's ATT server request handlers so a peer
can issue standard ATT requests over the same connection. The profile enables
the Peripheral role only to satisfy ESP-IDF's GATT-server configuration; Coffee
does not start advertising or register a local GATT service database. A
primary-service group query against that empty database receives the standard
`Attribute Not Found` ATT error. This does not add an application handshake or
scale-specific service.
`last_error_stage` reports `connect_call` when `ble_gap_connect()` rejects
synchronously, and `connect_event` when a later `BLE_GAP_EVENT_CONNECT` reports
failure. This distinguishes controller command rejection from asynchronous link
failure while preserving the numeric HCI error code.
The native diagnostic snapshot also reports `gatt_phase`, the discovered service,
notification value, notification range, command value and CCCD handles. Bounded
`notification_callbacks_seen`, route-match/rejection, copy-failure and
handoff-failure counters distinguish no callback from a handle/connection filter
or a failed raw handoff. The last notification connection handle, attribute
handle, length and bounded reason are metadata only; payload bytes are never
copied into the workspace. `last_notification_reason` is `none`,
`not_ready`, `wrong_connection`, `wrong_attribute`, `null_mbuf`, `copy_failure`,
or `handoff_full`.

## Diagnostic-only GATT probes

Builds with `COFFEE_BLE_ATT_RX_DIAG=1` additionally expose the native
`coffee_ble.probe()` method for a controlled receive-path investigation. It is
available through trusted workspace code execution only; it is not part of the
scale workspace, HTTP, or browser API. The accepted one-shot names are:

```python
coffee_ble.probe("mtu")
coffee_ble.status()["diagnostic_probe"]
coffee_ble.probe("command_notifications")
```

Run one probe, read its status to a terminal result, then explicitly request
the next probe if needed. The `diagnostic_probe` result reports admission,
state (`queued`, `pending`, `complete`, `failed`, or `unknown`), request ID,
connection generation/handle, status, and result value. Top-level `att_mtu`
shows the negotiated value from the initial exchange for the connected link,
whether the peer or this owner started it, and stays unset until completion is
confirmed. A later explicit MTU probe reports its own terminal result in
`diagnostic_probe`; it does not replace `att_mtu`.
`command_notifications`
discovers the FF12 CCCD from that link's characteristic and descriptor ranges
and writes the standard notification-enable value once; it never enables FF12
automatically, changes the FF11 decoder/route, or sends an undocumented scale
payload. A disconnect while a probe is pending leaves its outcome `unknown`.
Neither probes nor callbacks retry or replay an operation automatically.

The explicit `scale.att_trace_arm(seconds)`, `att_trace_status()`,
`att_trace_page(capture_id, cursor)`, and `att_trace_stop()` operations expose
the diagnostic ATT transcript. `connection_birth_at_us` stamps when NimBLE
inserts the completed connection into its host table, before its public GAP
Connect callback; `connected_at_us` stamps that later callback. When
`connection_birth_seen` is false, the trace bound through the GAP callback
fallback, so an earlier packet cannot be assigned to that trace retroactively.

Diagnostic builds also include a nested `att_rx` snapshot. Its `att_rx_total`,
`att_rx_notify`, `att_rx_indicate`, `att_rx_multi_notify`,
`att_rx_gatt_response`, and `att_rx_other` counters classify readable ATT
opcodes before handler dispatch. `att_rx_notify_pullup_failures` counts normal
notification request-base parsing failures before the later ingress hook.
The remaining `att_rx_*` fields identify the last opcode/connection/bucket
and last pull-up failure. Counters saturate and persist across reconnects
until the controller restarts. They contain no scale payload bytes. The earlier
`att_notify_ingress_count` also persists across reconnects in these builds.

`coffee_ble.status()["link_diagnostics"]` is a chronological ring of at most 16
metadata records. It resets when the native owner initializes, overwrites the
oldest entry when full, and reports the saturated `overwritten` count and event
sequence. Returned events are sorted by `time_us` (sequence breaks ties); each
sequence reflects record order. Records contain monotonic `time_us` (microseconds
since boot), connection handle and generation, event kind, and raw NimBLE
status. Kinds are `connect`, `conn_update_request`, `l2cap_update_request`,
`conn_update`, `encryption_change`, `terminate_attempt`, `terminate_failure`,
and `disconnect`. Connect and successful update records include the current
interval in 1.25 ms units, latency in connection events, supervision timeout in
10 ms units, and role (`master=0`, `slave=1`). Security flag bits are
`encrypted=1`, `authenticated=2`, `bonded=4`, and `authorized=8`; key size is
reported separately. Update-request records include peer and/or accepted self
interval bounds, latency, and timeout in the same units.

`terminate_attempt` records the Coffee call origin (`reconnect_error`,
`manual_scan`, or `select`), requested one-byte HCI reason, and `return_code`.
Only a zero return becomes `pending_termination`; a matching disconnect or
termination-failure record correlates it by both handle and connection
generation. This association records timing, not proof that the request caused
the disconnect. Reason fields report code values, not the actor; for example,
HCI reason `0x13` is Remote User Terminated and `0x16` is Connection Terminated
by Local Host. Event sequence starts at 1 and skips 0 on wrap. Disconnect
`status` is the raw NimBLE GAP status, including the host error prefix used for
HCI reason codes. The ring contains no addresses or payload bytes.

Reconnect scans target only the remembered address, use 2-second bounded scan
windows, and continue indefinitely with a 30-second maximum backoff after three
short retries. Manual scan and selection requests interrupt that wait; a
manual scan returns to `selectable` so candidates remain available for explicit
selection. The filter is a native median of three weight values; transmitted
weight remains grams times 100 even when the display unit code is ounces.

`tare()` sends only the plain tare payload `03 0A 01 00 00 08`. It does not
start the scale timer or send keep-awake, mode, settings, or calibration
commands. The `tare` status moves through queued/submitted and transport
completion, then reports `verified` after a fresh zero-weight sample or
`unknown` after the verification deadline or a disconnect. Read `status()` to
see the terminal disposition before requesting another tare. `verified` means
only that a later sample reported zero; it does not prove the tare command
caused that reading. Neither outcome is a physical bench acceptance claim.

The Bluetooth owner queues one plain tare and then resets the timer once the
shot passes cleaning qualification, during preinfusion when enabled. Native
shots already passed qualification before their recorder start; the timer
accepts that start and waits for the matching pump owner to publish its
preinfusion phase.
It starts only at normal machine brew start: at shot start when preinfusion is
off, or at the committed post-bloom phase when it is on. Reset ATT completion gates start;
without preinfusion, reset and start are queued in the same service cycle. The
qualification suppresses both commands for a cycle later classified as
cleaning. An immediate no-preinfusion shot may see reset and start delayed by
up to about one second. A shot that ends before qualification sends no timer
command; a qualified shot that ends before normal brewing sends no start. Once
start may have reached the scale, stop is sent at machine end before scale-tail
recording finishes. Timer control requires a ready connection established
before shot start; startup-time active shots, midshot joins and reconnects are
not replayed. These timer-only commands do not tare weight or change settings
or mode and are effective only when the scale is already in timing or ratio
mode. Uncertain outcomes are reported without retry.

A startup error is sticky for the hardware boot. The owner exposes no stop,
host teardown, or automatic reinitialization operation. A one-shot native
deadline marks startup `unavailable_until_reboot` after 15 seconds and fences
late initialization or host-sync results. It does not cancel a NimBLE call that
blocks internally, so recovery from such a call remains a controlled reboot.

## Simulated peripheral probe

`tools/bookoo_peripheral.py` advertises a temporary CoreBluetooth peripheral
with the Bookoo service and sends a constant checksum-valid FF11 frame every
100 ms after subscription. Run it from the probe venv with a new JSONL path:

```sh
/private/tmp/coffee-bookoo-ble-venv/bin/python tools/bookoo_peripheral.py \
  --seconds 60 --output /private/tmp/bookoo-peripheral-run.jsonl
```

After a manual scan reaches `selectable`, use the native `coffee_ble.select`
candidate API for this temporary peer. Do not use the service-level selection
that saves the peer to NVS; restore the real scale through a fresh scan and
native selection after the probe. The probe rejects FF12 writes and sends no
scale commands.

## Browser adapter

The hosted dashboard reads scale status and native live shot summary through
`GET /v1/state`. It starts no BLE action on page load. Explicit clicks use
`POST /v1/scale/actions` with `runtime_id`, `client_id`, `request_id` and an
`action` of `start`, `scan`, `select` or `tare`. Selection additionally requires
`candidate_id` and `scan_generation`; all other fields are rejected.

`GET /v1/scale/requests/<request_id>?client_id=...&runtime_id=...` reconciles
that scale action. The service retains sixteen receipts; a missing receipt is
an unknown outcome, not permission to replay. The browser never automatically
resends a mutation after a lost response. These narrow routes follow the hosted
dashboard's public typed API model. Generic workspace evaluation, jobs and
results retain their existing authentication boundary.
