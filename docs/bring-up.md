# CoreS3 host and runtime bring-up

## Configure the host workspace

Install dependencies into the project's virtual environment:

```sh
python3.12 -m venv .venv
.venv/bin/python -m pip install -r tools/requirements.txt
```

Put the controller host and port in the ignored `.local/workspace.json`.
Replace `controller.local` with the IP address or hostname your network assigns
to the CoreS3.

```json
{"host": "controller.local", "port": 80}
```

The host tools read the same API token used for firmware personalization from
`.local/atomic-bigbang/workspace_secrets.board.py`, a mode-0600 private file.
The dashboard opens directly over LAN. The token grants access to the code
workspace and belongs only in the private file.

To connect an MCP client, configure it to run `.venv/bin/python -m tools.workspace_mcp`
with the checkout as its working directory. To use the browser adapter with a
physical controller, copy `tools/workspaces.json` into `.local/`, set the browser
entry URL to the dashboard's controller URL, and point `COFFEE_WORKSPACES_FILE`
at that copy in the MCP server's environment. Adjust `chrome_binary` to the
location of your Chromium-based browser.

The generic MCP tools connect to either the controller or the browser runtime.
Use `connect` to inspect its bootstrap, then discover the workspace areas with
`execute("workspace.describe('api')")`, `execute("workspace.areas()")`, and
`execute("workspace.area(name).describe(section)")`. Controller areas publish
machine state, configuration, health, ranged logs, and generated commands.
Browser areas publish the current analysis, selections, and presentation state.
MCP schema stays generic when area content changes.

The controller accepts code through bounded HTTP submission and runs one job at
a time in a dedicated MicroPython thread. Jobs and result handles are retained
in bounded journals. MCP `execute` waits for a result; if the transport times
out, it returns an unknown outcome with the request identity. Use `reconcile`
to query that exact identity before taking another action. A disconnected
session does not cancel running code.

The local CLI uses the same protocol:

```sh
.venv/bin/python tools/workspace.py describe
.venv/bin/python tools/workspace.py execute "workspace.describe('api')"
.venv/bin/python tools/workspace.py execute "workspace.area('health').snapshot()"
.venv/bin/python tools/workspace.py reconcile REQUEST_ID
.venv/bin/python tools/workspace.py health
```

## Open the board-hosted dashboard

Open `http://<CONTROLLER-IP>/` from any browser on the same network. The CoreS3
serves the dashboard and its public typed telemetry routes directly. MCP
discovery and arbitrary code execution remain authenticated.

For isolated browser development, run the optional loopback proxy:

```sh
python3 tools/serve_dashboard.py --port 8000
```

The proxy is not part of the deployed runtime path.

The browser workspace uses a persistent Worker namespace for arbitrary
JavaScript code and analysis. The page remains responsive while the Worker
executes. User and agent selections are separate; the agent can present results
without changing the user's current selection.

## Runtime boundaries

The controller exposes authenticated connection discovery, typed state/config/
health/log/command operations, and queued code-mode jobs. Code mode is distinct
from the typed data API and from the MCP operation schema. It does not expose
processor registration, SD paths, display rendering, or the removed controller
WebSocket protocol.

Native UART forwarding has priority over code execution, storage, display, and
HTTP work. Native storage exclusively owns the SD/FAT filesystem and never
formats a card on mount failure. Native display rendering uses a newest-snapshot
mailbox capped at 5 fps. The controller's logs remain capped at 100 MiB.

## Release recovery

Follow the [firmware guide](firmware-build.md) for private personalization and the
initial USB installation. The artifact's `DEPLOYMENT.md` records the release
identity, flash layout, and deployment commands. Keep a private full-flash
backup when replacing an existing installation.
or test.
