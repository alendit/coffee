# Dashboard live state

The browser polls `GET /v1/state` every 1.2 seconds for fields needed to render
temperature, heater demand, machine timing, scale freshness, command readiness,
shot timing, and the live charts. This response is an allowlisted presentation
view; transport, storage, display, worker, network, BLE, and other diagnostics
stay on detailed health/workspace reads. Steady delta responses target below
4 KiB. An initial graph baseline or recovery rebaseline can be larger because it
contains up to 60 points per graph. JSON responses have no total byte cap;
socket writes drain in 16 KiB chunks. Compact state and graph deltas reduce
recurring work without rejecting larger valid responses.

The full machine snapshot remains available to local display and workspace
consumers. Browser settings come from `GET /v1/config` when the Settings view is
opened or used; the status poll does not carry static settings.
The browser workspace retains the merged graph history and exposes a cached
`state.monitoring` response after a user requests monitoring.

## Graph cursor

The first live-state request omits `cursor`. Its response contains a
`graphs.cursor` token and a full retained baseline for each graph. Clients echo
that token unchanged as the `cursor` query parameter on the next state request.
The token is stateless: separate browsers keep separate cursors without a
server-side session.

Each graph object has a `full` flag. A true value replaces that graph's local
history; otherwise `points` contains only updates since the supplied cursor.
Temperature points have the form `[offset_ms, temperature_c, heater_percent]`.
Flow points have the form `[offset_ms, flow_g_s, sample_sequence, point_id]`.
Add `offset_ms` to `graphs.base_monotonic_us / 1000` to recover each point's
monotonic millisecond timestamp. The temperature and heater charts place those
points by their actual timestamps rather than by array index. Keep at most the
latest 60 points.

Temperature metadata includes an epoch, sequence, and exact head timestamp.
The native sampler advances the sequence for every point and advances the epoch
when steam-mode or stale-gap handling resets the retained graph. Flow metadata
includes an epoch and revision. A flow update within the current one-second
bucket keeps its point ID, so clients replace that point instead of appending a
duplicate.

An invalid cursor, a cursor from another runtime, a graph reset, or a cursor
older than the retained points produces a full baseline for the affected graph.
After a controller reconnect or runtime change, clients discard the prior
browser history before merging the response. The dashboard also ignores late
state responses from an earlier connection.

## On-demand monitoring

The Native health panel is collapsed by default. Expanding it does not fetch
diagnostics. Its **Refresh now** button requests the read-only, board-browser
accessible `GET /v1/health` route and displays
loading, updated, stale, or failed status. A failed refresh keeps the previous
grid visible and labels it stale. No monitoring request runs as part of ordinary
state polling. Workspace execution requests remain authenticated.
