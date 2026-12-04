# Browser routing verification, 25 November 2026

Commit `59d49f52c4d4f652eb8ee0899f1b459c0c7c7284` gives browser tabs,
the Shots subview, and the selected history recording distinct hash URLs.
Reload and browser history restore that selection. Linked shots can be outside
the current date and valid-shot filters; changing a filter resumes filtered
selection. Route formats are documented in [browser-workspace.md](browser-workspace.md).

These checks passed against that commit:

- `node tools/test_browser_app.js`: dashboard interactions, including routing,
  Back/Forward, a fresh browser loading an older short recording, encoded shot
  IDs, Statistics navigation, and automatic selection from a bare history URL.
- `node tools/test_browser_workspace.js`: browser workspace behavior.
- `python3 -m unittest tools.test_dashboard_update_source`: all 12 tests.
- `python3 -m tools.browser_source --check-source-refs` and `git diff --check`.

The browser assets were applied through the controller workspace in runtime
`80456b4e21a0-2402`, which reported firmware `20261125145832`. Activation
completed without restarting or compiling firmware. The override lasts until
restart. All six assets selected by the active HTTP route inventory matched
the planned SHA-256 hashes; `/app.js` selects compressed asset hash
`f8fee8fc94a8dbc8f65c97fa6d016edc6065b6c20c48106416e5e58e3dd961c9`.
The deployment receipt records the full source commit.

Live browser acceptance remains unverified: the computer-use browser host was
unavailable, the configured browser workspace did not become ready, and direct
host HTTP access reported no route to the controller. The hash checks read the
active asset streams through the controller workspace, not an HTTP response.

The initial transfer hit `OSError(28)` before activation while staging a legacy
plain app copy after the compressed assets had already been verified. Only
unused files created by this transfer were removed. The six assets used by the
active route inventory were then activated, including a compressed source route
for the new router module. Follow-up: let the existing dashboard updater select
storage variants from the running route inventory so it avoids transferring
unused compatibility copies on storage-constrained controllers.
