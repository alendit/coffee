# Stored shot graph split

Source revision `4a417134f308a9c69229524306e572c13c6b276d` replaces the three
stored-shot plots with two full-width plots:

- Upper: temperature, heat request, pump request and scale-reported flow.
- Lower: signed scale weight, scale-reported flow, pump request and pressure.

Both use elapsed time from machine-shot start, with a shared end that includes
machine intervals, scale events and drip capture. Fixed axis slots preserve
the same plot bounds when optional lines are disabled. Flow has the same range
and data in both charts; signed readings and quality gaps remain visible.
Pressure retains its independent 0–12 bar display range and the original
recorded values, with five ticks instead of densely overlapping labels.

`node tools/test_browser_app.js` passed against source and the pinned
release-minified app. The existing recording/polling witness checks both chart
series, equal time limits through the drip tail, matching axis widths, graph
preferences, signed scale values, quality gaps and late-response isolation.
Its machine intervals now fit the recording's actual duration so the drip-tail
alignment is exercised meaningfully.

Applied through controller workspace runtime `0200000000a1-3621` on firmware
`20261106095524`. Exact current hashes were checked before staging. The flash
filesystem ran out of space while staging the uncompressed app; the failed
stage had not activated. The replacement assets were then decompressed into
RAM, hash-verified and activated together through the existing release-asset
reader. Only this attempt's temporary files and directory were removed.

Activation request: `host-d80ba82ac60045c095e0c99da39d03f6:49`.
The server remained ready and reported 4,836,992 free Python heap bytes after
activation; this is a status observation, not a device performance comparison.
Receipt: `/flash/user-ui/browser-shot-split-override.json`.

| Asset | Active SHA-256 |
| --- | --- |
| app.js | `93957e38e35c85a372647d3e478e638a2315afa19dfd2a5e7cd4eed6d1b5b4e8` |
| index.html | `79110d60e1f86f0fb1ec5e74cc471bb0562c7ba11bfe4469bf17a4ef8b001a9c` |
| style.css | `2b2bf4825f89a48b3ba15a27ad331748629c3c8fe84bdbf3e48ea462d087515f` |

After reload, the live browser loaded a complete 58-sample recording. Both
uPlot instances reported the same device-pixel plot bounds (`left=200`,
`width=1748`) and time range (`0` to `29.044904` seconds). The pressure tick
positions were `[0, 3, 6, 9, 12]`. The captured browser rendering is saved at
`../evidence/display/20261106-stored-shot-graphs/live.png`.

This is a RAM override until controller reboot. No firmware was built or
flashed. The committed source will be included in the next firmware build.
Rollback to the prior ready-graph override in this runtime is:

```python
connection._release_assets.open_asset = connection._release_assets._shot_split_original_open
```

The embedded-browser update follow-up in
[`ready-browser-graph-20261106.md`](ready-browser-graph-20261106.md) should also
check writable flash capacity before staging, or offer a bounded RAM mode.

## Compact stacked axes

Revision `685f47e` replaces the paired side-by-side axis columns with one
42-pixel column on the left and one 44-pixel column on the right. Weight sits
above pressure at each shared height; flow sits above request percentages.
Each scale retains its own range, units and color. Labels omit trailing zeroes
and use at most one decimal; hover readouts retain their existing precision.
The temperature chart uses the same column widths, and both plots remain
aligned when optional lines are hidden.

The source and pinned minified browser witnesses passed. Applied to the same
controller runtime through workspace request
`host-d80ba82ac60045c095e0c99da39d03f6:68`, with exact before/after hashes and no
new asset writes to flash. Active app SHA-256:
`8492428bc384dc9f2cb47d379b91ebc84ca19be043cf7fcd319f0a6680b399f0`.
Receipt: `/flash/user-ui/browser-mobile-axes-override.json`.

At a 390-pixel emulated mobile viewport, each chart host was 320 CSS pixels
wide and each plot was 214 CSS pixels wide (`bbox.left=100`, `bbox.width=428`
at device pixel ratio 2). This recovers 100 CSS pixels compared with the
previous configured axis widths at the same host width. The actual browser
capture shows both label pairs in their shared columns:
`mobile-stacked.png`.
The browser's normal viewport was restored after checking mobile rendering.
Activation remains RAM-only until reboot; the source fix is committed for the
next firmware build. Rollback to the preceding split-chart assets is:

```python
connection._release_assets._shot_split_bytes = _mobile_axes_prior
```
