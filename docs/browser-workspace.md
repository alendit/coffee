# Board-hosted browser app

The CoreS3 serves the release bundle's `browser/` assets from its HTTP root.
Open `http://<CONTROLLER-IP>/` from any browser on the same network. The page
connects to the same-origin typed `/v1/` HTTP API described in
[`workspace-protocols.md`](workspace-protocols.md).

No host-side server or API token entry is required for the dashboard. Its
stored-shot page, detail, and sample reads use bounded public typed routes;
workspace code execution and discovery remain authenticated for MCP and client
use.

The URL identifies the browser tab: `#/monitor`, `#/recipes`, `#/settings`,
`#/control`, `#/shots/history`, or `#/shots/statistics`. Selecting a recording
adds its ID, for example `#/shots/history/<shot-id>`. These links restore the
tab and recording on reload or in another browser; Back and Forward restore
earlier selections. A linked recording remains available even outside the
current date and valid-shot filters. Changing those filters resumes ordinary
filtered selection.

Open the top-level **Recipes** tab to revise the selected recipe or create one.
Select recipes from **Monitor**. Editing requires a connection, regardless of the
machine's screen or brewing state, and needs no token. The browser submits bounded
create/revise requests to `/v1/recipes` and reads their native storage jobs through
`/v1/recipes/jobs/<id>?runtime_id=<runtime>`. Saves retain runtime and recipe revision
checks; an unknown save outcome is never automatically resent. Saved changes
apply to future shots.

Current releases freeze application Python and embed browser assets in the
firmware image. Deploy browser changes with the normal firmware deployment:

```sh
python3 tools/deploy_firmware.py --machine-off
```

The firmware deployment script builds the committed source and verifies the coffee
plug is off before upload, before activation and after deployment. Browser assets
then stream from the new embedded release.

For an immediate browser-only fix through workspace on an embedded release:

```sh
python3 -m tools.update_dashboard <running-source-commit> <updated-source-commit> --embedded-browser --minify-browser --apply
```

This script checks the exact running asset hashes, transfers compressed replacements
in bounded requests, verifies all replacements before activation, and verifies the
served HTTP bytes afterwards. The override ends on controller restart. No firmware
build or restart occurs. It records the source revision and previous override paths
under `/flash/user-ui/dashboard-<revision>.json`. To restore the embedded reader in
the same runtime, use
`connection._release_assets.open_asset = connection._release_assets._workspace_dashboard_original_open`.
Never repeat an unknown workspace outcome before reconciling its request ID.
Replacements stay compressed on flash and decompress in small chunks while being
served, so updating the browser does not need space for an uncompressed copy.
Add `--asset browser/app.js` to update only that asset;
dashboard responses use `Cache-Control: no-store`, so reloading fetches its new bytes
without requiring an index update.

On legacy filesystem releases, dashboard Python and browser fixes can instead
be applied through the trusted controller workspace without building firmware,
flashing, or restarting the controller:

```sh
python3 -m tools.update_dashboard <running-source-commit> <updated-source-commit>
python3 -m tools.update_dashboard <running-source-commit> <updated-source-commit> --apply
```

The first command prints the plan. Applying changes only differing dashboard
files and requires exact running hashes for those files. It stages and verifies
replacements, compiles a changed Python handler before activation, and retains
each original as `.workspace-backup-<original-hash-prefix>`. A browser-only update
keeps the running handler. Updated filesystem copies are used after restart. The native build
identity stays unchanged; `.workspace-update.json` records the Python/browser
source revision. This is a local development override; a future firmware release
installs its own assets. Reconcile an unknown request outcome before rerunning.
For a controller installed from a release bundle with compact Python indentation,
pass `--compact-python` to both the plan and apply commands. It uses the same
source transformation as the release builder and retains exact hash checks.
For startup-only Python defaults, add `--defer-python`: source files are verified
and saved for the next restart while existing Python objects keep running.
Browser assets still update immediately on reload. Runtime settings can be
changed separately through their existing owner API without restarting.
Ordinary monitor controls, including recipe-output stopping, temperature
override, view navigation and wake, do not require a token. Trusted workspace
code execution retains its separate credential. A failed shot's first stop
inhibition remains in `output_stop.last_stop` after the controller returns idle;
the browser keeps that outcome visible instead of showing only the next-shot arm.
An existing backup blocks another application until the previous update has been
reviewed and its backups archived or restored.

## Shot history

Selecting a shot loads the plots from
`GET /v1/shots/<id>/recording?format=columns&view=history`. This response
includes machine intervals, pressure and scale events, thermal readings for
heat loading and the drip tail, and stage definitions from the recorded
recipe revision when available. Omit `view=history` for the full thermal
trace including pre-context, extraction and recovery.

The browser serializes reads and discards obsolete selections. The charts
appear before the review request. Editing and sharing wait for that shot's
saved review. Gaps in the readings remain blank in plots and exported PNGs.
**Recording details** includes the recording
identifiers, revisions and quality flags. SQLite work stays on the native
storage worker.

Pressure and cup weight share a timeline. Choose a segment or open **All
stages**, then hover, tap or type seconds into **Cursor**. **More traces**
adds pump request, reported flow, temperature and heater request, subject
to **Graph preferences**. Drag across a plot to zoom all visible panels.
The [illustrated walkthrough](shot-graphs/guide.md) shows how the cursor
and timestamps work on desktop and phone. **Combined traces** and
**Compare with another shot** remain separate options.

Select a recording and open **Tasting review**. Overall stars,
sweetness, smoothness and acidity each accept 0–5 in half-point steps. You
can leave any rating unrated or save notes alone. Choose a single modifier
(Cappuccino, Americano, Milk, or Sugar) and select it again to clear it.
**Save review** stores the
review with the shot on the controller so another browser can read it.
Notes support 384 UTF-8 bytes. If another browser saves a change first,
reload the saved review before editing again.

**Share** creates a PNG with the saved review, statistics, visible plots at
the current zoom, stage highlights, cursor readings and sample times.
Recording warnings remain visible. Use **Reset view** before sharing the
whole shot. The browser opens the native share sheet when file sharing is
available over HTTPS. Otherwise it downloads the image.

## Local development

For isolated host-side development, the optional loopback launcher can serve
the repository assets and proxy the authenticated controller API:

```sh
python3 tools/serve_dashboard.py --port 8000
```

The launcher is a development aid; normal browser use goes directly to the
CoreS3.

## Install Victoria as an app

The dashboard includes a web app manifest, home screen icons and a standalone
window. In Chromium, use the browser's install option when available. On iPhone
and iPad, use **Share → Add to Home Screen** and enable
**Open as Web App** if offered. Installation availability depends on the browser.

Standard PWA installation requires a browser-trusted HTTPS origin (localhost is
allowed for development). The controller's plain `http://<CONTROLLER-IP>/` origin
does not meet that requirement. iOS may still offer a Home Screen web app there;
secure-context features need HTTPS. A saved icon alone does not enable those APIs.

Keep the MCU as the sole owner of the browser assets and API. An always-on
Linux host such as the Rock Pi should only forward requests to the MCU; it
needs no Coffee checkout, browser files or dashboard launcher.

For a private HTTPS endpoint without manual certificate management, use a
compatible recent Tailscale Serve installation on that host. The intended
configuration forwards the entire HTTPS origin to the MCU's HTTP server:

```sh
tailscale serve --bg http://<CONTROLLER-IP>:80
tailscale serve status
```

Use the HTTPS `*.ts.net` URL printed by Serve and install from there. Enable
MagicDNS and HTTPS certificates in the tailnet if prompted. Serve handles TLS
certificates and renewal; the MCU runs neither Tailscale nor TLS. Serve is private
to the tailnet and follows its access rules. The phone/computer needs Tailscale
connected, and both the forwarding host and controller must remain reachable.
Serve's `--bg` persists its configuration. Check existing Serve configuration
before assigning its HTTPS root to this app.

Use a forwarding host that can reach the controller and follow the Tailscale Serve documentation for your installed version.

Forwarding the whole origin keeps UI and API on the same HTTPS origin without
mixed content. If the host's Tailscale version cannot forward directly, use a
generic local forwarding proxy to the MCU, rather than hosting Coffee files.
The existing dashboard launcher remains an optional development tool.

Subnet routing is another code-independent option for direct access to the
MCU's LAN IP. It needs no HTTP proxy, but does not turn the controller's HTTP URL
into the trusted HTTPS origin required for standard PWA installation. Serve's
direct proxy does not require advertising subnet routes to the phone.

No new browser credentials are needed. The LAN hop from forwarding host to
controller remains HTTP, as with direct dashboard access.

This installation package adds no service worker or offline cache. Each launch
loads current assets; readings, recipes and controls still need the live API.
Installation does not provide background machine monitoring or change controller
ownership. Useful future extensions are offline
browsing of explicitly saved shots/recipes and ready/shot-complete notifications.
Push notifications need a sender and permission; on iOS/iPadOS they require a
Home Screen app. A keep-screen-awake option is also possible over HTTPS, including
in an ordinary browser tab. These features require separate implementation.

See [MDN's installation requirements](https://developer.mozilla.org/en-US/docs/Web/Progressive_web_apps/Guides/Making_PWAs_installable)
and [WebKit's Home Screen and push support](https://webkit.org/blog/13878/web-push-for-web-apps-on-ios-and-ipados/).
The hosting instructions follow [Tailscale Serve](https://tailscale.com/docs/features/tailscale-serve)
and its [CLI reference](https://tailscale.com/docs/reference/tailscale-cli/serve).

## Browser workspace and analysis

The page publishes `window.workspace` to the local MCP browser adapter. Its
shared JavaScript namespace and bounded request journal live in the Worker.
Agent code, custom analysis, and protocol decoding execute there; the page
keeps live polling and presentation responsive. User and agent shot selections
are separate, and agent results can be presented without changing the user's
selection.

The target-temperature form queues a bounded configuration job and reports its
receipt. Generated commands accept a direction and 1–64 bytes of hex, return an
ID immediately, and poll their completion receipt. The log viewer enumerates
bounded capture files, requests 4096-byte ranges, and transfers pages to a
browser Worker. The Worker decodes candidate protocol frames, computes
heater/shot summaries, and runs replaceable analysis source without blocking
the page. The charts and analysis inputs remain browser-owned and replaceable.

Focused browser witnesses:

```sh
node tools/test_analysis_worker.js
node tools/test_browser_app.js
node tools/test_browser_workspace.js
```

The tests prove Worker use, typed-route use, valid/invalid frame handling,
shot analysis, replacement analysis, shared browser code results, reconciliation,
and separate presentation state. They do not establish physical UART decoding
accuracy; protocol interpretation remains an explicitly experimental browser
concern.
