# Ready browser graph time units

The ready browser graph subtracted cached millisecond timestamps and plotted
the result on a seconds axis (`-59` to `0`). Nearly every sample was therefore
outside the visible window. Samples briefly appeared when a poll landed close
enough to the newest reading. Both temperature and heat now divide the age by
1,000 before plotting. The legacy untimestamped-history fallback is unchanged.

Source fix: `fafc6e7`. The existing browser integration witness now sends a full
60-point timestamped history, a new-sample delta, and an empty delta through
the production polling, merge and ready rendering path. It includes polls
between samples and checks that both histories remain on the seconds axis.
The test failed before the fix with `-59250` instead of `-59.25`, then passed
for both source and pinned release-minified JavaScript:

```sh
node tools/test_browser_app.js
COFFEE_BROWSER_APP_PATH=/private/tmp/coffee-ready-after.js node tools/test_browser_app.js
```

Applied through controller workspace runtime `80456b4e21a0-3621`, firmware
`20261106095524`, without a firmware build or controller restart. The embedded
app exactly matched the minified source before patching:

| Asset | SHA-256 |
| --- | --- |
| Embedded original | `0c098ddb80b1e7af16a77dbea78d46314217c6538bbde74109b0fd313f844419` |
| Verified replacement | `0f3f60a6b45e7161ebc35e7d335d66423a57953d0f19cd1fced4c03221881aa9` |

The replacement was streamed to `/flash/user-ui/browser-app-fafc6e7.js` and
hash-verified before activating an exact-path `release_assets.open_asset`
override for `browser/app.js`. Other assets retain their original reader.
The original embedded asset remains available. Rollback in this runtime is:

```python
connection._release_assets.open_asset = connection._release_assets._ready_graph_original_open
```

Activation is runtime-only and ends on reboot. The saved receipt is
`/flash/user-ui/browser-ready-graph-override.json`; a subsequent firmware build
will include the committed fix. Workspace activation request:
`host-d80ba82ac60045c095e0c99da39d03f6:11`.

After browser reload, the workspace reported ready mode and 60 history points.
An HTTP fetch returned the updated conversion. A full-page screenshot at
`/private/tmp/coffee-ready-graph-live-full.png` showed both traces across the
minute. This is browser rendering acceptance; no control timing or device
performance improvement is claimed.

The existing `tools/update_dashboard.py` assumes filesystem release modules
and derives its root from `connection.__file__`. The current firmware freezes
that module as `connection.py` and embeds browser assets, so that updater cannot
apply this release. Follow-up: add an explicit embedded-browser update mode
with exact source hashes, bounded stream patching, activation readback and
rollback, and report whether an override survives reboot.
