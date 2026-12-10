"""Real MCP stdio checks for the generic workspace contract over HTTP jobs."""
import asyncio
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import threading
import unittest

from mcp import ClientSession, StdioServerParameters
from mcp.client.stdio import stdio_client
from tools.test_workspace_client import ControllerStub


ROOT = Path(__file__).resolve().parents[1]
EXPECTED_TOOLS = {"list_workspaces", "connect", "execute", "inspect_result",
                  "reconcile", "disconnect", "open_ui"}


class WorkspaceMCPTests(unittest.TestCase):
    def test_real_stdio_contract_executes_and_reconciles_without_replay(self):
        ControllerStub.mode = "complete"
        ControllerStub.posts = []
        ControllerStub.jobs = {}
        controller = __import__("http.server").server.ThreadingHTTPServer(
            ("127.0.0.1", 0), ControllerStub)
        http_thread = threading.Thread(target=controller.serve_forever, daemon=True)
        http_thread.start()
        try:
            with tempfile.TemporaryDirectory() as temporary:
                private = Path(temporary)
                endpoint = private / "workspace.json"
                endpoint.write_text(json.dumps({
                    "host": "127.0.0.1", "port": controller.server_address[1],
                }), encoding="utf-8")
                atomic = private / "atomic-bigbang"
                atomic.mkdir(mode=0o700)
                secrets = atomic / "workspace_secrets.board.py"
                secrets.write_text('TOKEN = "test-token"\n', encoding="utf-8")
                endpoint.chmod(0o600)
                secrets.chmod(0o600)
                registry = private / "workspaces.json"
                registry.write_text(json.dumps({"schema_version": 1,
                    "workspaces": [{"id": "controller", "title": "Coffee controller",
                                    "adapter": "controller",
                                    "config_path": str(endpoint)}]}), encoding="utf-8")
                trace_dir = private / "traces"
                parameters = StdioServerParameters(
                    command=sys.executable,
                    args=["-m", "tools.workspace_mcp"],
                    env={**os.environ,
                         "COFFEE_WORKSPACES_FILE": str(registry),
                         "COFFEE_WORKSPACE_TRACE_DIR": str(trace_dir)},
                    cwd=str(ROOT))

                async def exercise():
                    with open(os.devnull, "w") as server_errors:
                        async with stdio_client(parameters, errlog=server_errors) as (read, write):
                            async with ClientSession(read, write) as client:
                                await client.initialize()
                                listed_tools = await client.list_tools()
                                available_tools = {tool.name for tool in listed_tools.tools}
                                self.assertTrue(EXPECTED_TOOLS.issubset(available_tools))
                                listed = await client.call_tool("list_workspaces", {})
                                self.assertEqual(listed.structured_content["status"], "ok")
                                self.assertEqual(
                                    listed.structured_content["workspaces"][0]["workspace_id"],
                                    "controller")
                                connected = await client.call_tool(
                                    "connect", {"workspace_id": "controller"})
                                bootstrap = connected.structured_content
                                self.assertEqual(bootstrap["status"], "ok")
                                self.assertEqual(bootstrap["runtime_id"],
                                                 ControllerStub.runtime)
                                self.assertEqual(bootstrap["context_id"], "default")
                                executed = await client.call_tool("execute", {
                                    "session_id": bootstrap["session_id"], "code": "6 * 7"})
                                result = executed.structured_content
                                self.assertEqual(result["status"], "ok")
                                self.assertEqual(result["value"], "42")
                                self.assertTrue(result["request_id"])
                                handle = result["handle"]
                                inspected = await client.call_tool("inspect_result", {
                                    "session_id": bootstrap["session_id"],
                                    "handle": handle, "max_chars": 64})
                                self.assertEqual(inspected.structured_content["value"], "42")
                                reconciled = await client.call_tool("reconcile", {
                                    "workspace_id": "controller",
                                    "runtime_id": bootstrap["runtime_id"],
                                    "request_id": result["request_id"]})
                                self.assertEqual(reconciled.structured_content["status"], "recorded")
                                self.assertEqual(reconciled.structured_content["result"]["value"], "42")
                                disconnected = await client.call_tool("disconnect", {
                                    "session_id": bootstrap["session_id"]})
                                self.assertEqual(disconnected.structured_content["status"], "ok")

                asyncio.run(exercise())
                self.assertEqual(len(ControllerStub.posts), 1)
                trace_files = list(trace_dir.glob("*.jsonl"))
                self.assertTrue(trace_files)
                trace_text = "\n".join(path.read_text() for path in trace_files)
                self.assertNotIn("6 * 7", trace_text)
                self.assertIn("request_admitted", trace_text)
        finally:
            controller.shutdown()
            controller.server_close()
            http_thread.join(timeout=2)


if __name__ == "__main__":
    unittest.main()
