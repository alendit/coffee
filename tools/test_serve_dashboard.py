"""Focused host launch checks for the off-board dashboard."""
import http.client
import hashlib
import json
from pathlib import Path
import tempfile
import threading
import unittest
import zlib
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

from tools.browser_source import (app_source_refs, assemble_analysis_worker,
                                  assemble_browser_app)
from tools.serve_dashboard import create_server, resolve_web_root
from tools.serve_scale_ui_fixture import create_server as create_scale_fixture_server
from tools.update_dashboard import verify_served_assets


ROOT = Path(__file__).resolve().parents[1]


class DashboardServerTests(unittest.TestCase):
    def test_repository_command_resolves_off_board_web_directory(self):
        self.assertEqual(resolve_web_root(), (ROOT / "web").resolve())

    def test_bundled_command_resolves_sibling_browser_directory(self):
        with tempfile.TemporaryDirectory() as temporary:
            bundle = Path(temporary)
            script = bundle / "serve_dashboard.py"
            script.write_text("", encoding="utf-8")
            browser = bundle / "browser"
            browser.mkdir()
            (browser / "index.html").write_text("dashboard", encoding="utf-8")
            self.assertEqual(resolve_web_root(script_file=script), browser.resolve())

    def test_serves_index_and_worker_from_selected_directory(self):
        with tempfile.TemporaryDirectory() as temporary:
            site = Path(temporary)
            (site / "index.html").write_text("<title>coffee dashboard</title>",
                                             encoding="utf-8")
            (site / "analysis-worker.js").write_text("self.onmessage = () => {};",
                                                       encoding="utf-8")
            server = create_server("127.0.0.1", 0, site)
            worker = threading.Thread(target=server.serve_forever, daemon=True)
            worker.start()
            try:
                connection = http.client.HTTPConnection(
                    "127.0.0.1", server.server_address[1], timeout=3)
                connection.request("GET", "/")
                index = connection.getresponse()
                self.assertEqual(index.status, 200)
                self.assertIn("coffee dashboard", index.read().decode("utf-8"))
                connection.request("GET", "/analysis-worker.js")
                asset = connection.getresponse()
                self.assertEqual(asset.status, 200)
                self.assertIn("self.onmessage", asset.read().decode("utf-8"))
                connection.close()
            finally:
                server.shutdown()
                server.server_close()
                worker.join(timeout=3)

    def test_serves_composed_app_and_authored_units(self):
        expected = assemble_browser_app(ROOT / "web")
        expected_worker = assemble_analysis_worker(ROOT / "web")
        source_refs = app_source_refs(ROOT / "web")
        server = create_server("127.0.0.1", 0, ROOT / "web")
        worker = threading.Thread(target=server.serve_forever, daemon=True)
        worker.start()
        try:
            client = http.client.HTTPConnection(
                "127.0.0.1", server.server_address[1], timeout=3)
            client.request("GET", "/app.js?v=37")
            app = client.getresponse()
            self.assertEqual(app.status, 200)
            self.assertEqual(app.read(), expected)
            self.assertEqual(app.getheader("Content-Length"), str(len(expected)))
            for ref in source_refs:
                client.request("GET", "/" + ref)
                source = client.getresponse()
                self.assertEqual(source.status, 200, ref)
                self.assertEqual(source.read(), (ROOT / "web" / ref).read_bytes(), ref)
            client.request("GET", "/analysis-worker.js?v=6")
            worker_asset = client.getresponse()
            self.assertEqual(worker_asset.status, 200)
            worker_source = worker_asset.read()
            self.assertEqual(worker_source, expected_worker)
            self.assertIn(b"APP_SOURCE_REFS", worker_source)
            client.close()
        finally:
            server.shutdown()
            server.server_close()
            worker.join(timeout=3)

    def test_scale_fixture_serves_dashboard_and_projected_task(self):
        expected = assemble_browser_app(ROOT / "web")
        expected_worker = assemble_analysis_worker(ROOT / "web")
        server = create_scale_fixture_server("127.0.0.1", 0)
        server.fixture_state.set_scenario("brew")
        worker = threading.Thread(target=server.serve_forever, daemon=True)
        worker.start()
        try:
            client = http.client.HTTPConnection(
                "127.0.0.1", server.server_address[1], timeout=3)
            client.request("GET", "/app.js?v=37")
            app = client.getresponse()
            self.assertEqual(app.status, 200)
            self.assertEqual(app.read(), expected)
            client.request("GET", "/analysis-worker.js")
            worker_script = client.getresponse()
            self.assertEqual(worker_script.status, 200)
            self.assertEqual(worker_script.read(), expected_worker)
            client.request("GET", "/v1/state")
            state = client.getresponse()
            self.assertEqual(state.status, 200)
            active_view = json.loads(state.read())["task_view"]
            pump = active_view["pump_strength"]
            self.assertEqual(pump["action_context"]["shot_id"], "fixture-shot-01")
            self.assertEqual(pump["target_percent"], 100)

            def request(method, route, body=None):
                client.request(method, route, json.dumps(body) if body is not None else None,
                               {"Content-Type": "application/json"})
                result = client.getresponse()
                return result.status, json.loads(result.read())

            def job(receipt):
                return request("GET", "/v1/recipes/jobs/%d?runtime_id=fixture-runtime" %
                               receipt["job_id"])[1]["value"]

            route = "/v1/recipes?runtime_id=fixture-runtime"
            status, receipt = request("GET", route)
            self.assertEqual(status, 202)
            self.assertEqual(job(receipt)["items"][0]["name"], "Pinoro")
            hold_recipe = {"runtime_id": "fixture-runtime", "action": "create",
                "recipe_id": "pressure-hold", "name": "Pressure hold",
                "coffee_kind": "espresso", "coffee_beans": "House",
                "coffee_weight_g": 18, "grind_number": 9, "grind_letter": "E",
                "target_time_s": 28, "target_output_g": 36,
                "target_temperature_c": 94, "pump_strength_percent": 100,
                "preinfusion_enabled": True, "preinfusion_start_percent": 30,
                "preinfusion_target_pressure_mbar": 3500,
                "pressurized_bloom_duration_s": 5, "bloom_duration_s": 5}
            status, receipt = request("POST", "/v1/recipes", hold_recipe)
            self.assertEqual(status, 202)
            detail = job(request("GET", route +
                "&recipe_id=pressure-hold&revision=1")[1])
            self.assertEqual(detail["pressurized_bloom_duration_s"], 5)
            self.assertEqual([stage["name"] for stage in
                detail["effective_plan"]["stages"][:3]],
                ["Preinfusion", "Pressurized bloom", "Bloom"])
            legacy_hold = dict(hold_recipe, recipe_id="legacy-hold")
            legacy_hold.pop("pressurized_bloom_duration_s")
            status, receipt = request("POST", "/v1/recipes", legacy_hold)
            self.assertEqual(status, 202)
            legacy_detail = job(request("GET", route +
                "&recipe_id=legacy-hold&revision=1")[1])
            self.assertEqual(legacy_detail["pressurized_bloom_duration_s"], 0)
            profile = {"definition": {"version": 1, "stages": [{
                "name": "Fill", "pump": {"target": "water_flow", "end": 4}, "exits": []}],
                "finish": []}, "origin": "manual", "original": "A profile"}
            body = {"runtime_id": "fixture-runtime", "action": "create",
                    "recipe_id": "stage-plan", "name": "Stage Plan", "profile": profile}
            status, receipt = request("POST", "/v1/recipes", body)
            self.assertEqual(status, 202)
            self.assertEqual(job(receipt)["recipe"]["profile_kind"], "stages")
            self.assertEqual(request("GET", route + "&selected=1")[1]["recipe"]["id"], "fixture-espresso")
            status, receipt = request("GET", route + "&recipe_id=stage-plan&revision=1")
            self.assertEqual(status, 202)
            self.assertEqual(job(receipt)["profile"], profile)
            body.update(action="revise", expected_revision=1, name="Stage Plan Revised")
            status, receipt = request("POST", "/v1/recipes", body)
            self.assertEqual(status, 202)
            self.assertEqual(job(receipt)["recipe"]["revision"], 2)
            status, selected = request("POST", "/v1/task-view/actions", {
                "runtime_id": "fixture-runtime", "action": "select_recipe",
                "recipe_id": "stage-plan", "revision": 2})
            self.assertEqual(status, 200)
            self.assertEqual(selected["task_view"]["view"], "brew")
            self.assertEqual(selected["task_view"]["recipe"]["revision"], active_view["recipe"]["revision"])
            self.assertEqual(selected["task_view"]["recipe"]["id"], active_view["recipe"]["id"])
            self.assertEqual(request("GET", route + "&selected=1")[1]["recipe"]["revision"], 2)
            client.close()
        finally:
            server.shutdown()
            server.server_close()
            worker.join(timeout=3)

    def test_private_proxy_is_loopback_only_and_does_not_expose_token(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            site = root / "site"
            site.mkdir()
            (site / "index.html").write_text("dashboard", encoding="utf-8")
            token_file = root / "token.py"
            token_file.write_text('TOKEN = "private-test-token"\n', encoding="utf-8")
            token_file.chmod(0o600)
            server = create_server(
                "127.0.0.1", 0, site,
                controller_url="http://controller.example", token_file=token_file)
            worker = threading.Thread(target=server.serve_forever, daemon=True)
            worker.start()
            try:
                connection = http.client.HTTPConnection(
                    "127.0.0.1", server.server_address[1], timeout=3)
                connection.request("GET", "/.well-known/coffee-controller")
                response = connection.getresponse()
                self.assertEqual(response.status, 404)
                self.assertEqual(response.getheader("Cache-Control"), "no-store")
                self.assertNotIn(b"private-test-token", response.read())
                connection.close()
            finally:
                server.shutdown()
                server.server_close()
                worker.join(timeout=3)
            with self.assertRaisesRegex(ValueError, "loopback"):
                create_server(
                    "0.0.0.0", 0, site,
                    controller_url="http://controller.example", token_file=token_file)

    def test_serves_compressed_bundle_app_and_source_with_http_deflate(self):
        app = b"console.log('compressed release app');\n"
        source = b"function releaseSource() { return true; }\n"
        packed_app = zlib.compress(app, 9)
        packed_source = zlib.compress(source, 9)
        with tempfile.TemporaryDirectory() as temporary:
            site = Path(temporary)
            (site / "index.html").write_text("dashboard", encoding="utf-8")
            (site / "app.js").write_bytes(b"stale plain app from previous release")
            (site / "app.js.z").write_bytes(packed_app)
            source_dir = site / "app-source"
            source_dir.mkdir()
            (source_dir / "00-runtime.js").write_bytes(b"stale plain source")
            (source_dir / "00-runtime.js.z").write_bytes(packed_source)
            server = create_server("127.0.0.1", 0, site)
            worker = threading.Thread(target=server.serve_forever, daemon=True)
            worker.start()
            try:
                client = http.client.HTTPConnection(
                    "127.0.0.1", server.server_address[1], timeout=3)
                client.request("GET", "/app.js?v=37")
                app_response = client.getresponse()
                self.assertEqual(app_response.status, 200)
                self.assertEqual(app_response.getheader("Content-Encoding"), "deflate")
                self.assertEqual(app_response.getheader("Content-Length"),
                                 str(len(packed_app)))
                self.assertEqual(zlib.decompress(app_response.read()), app)
                client.request("GET", "/app-source/00-runtime.js")
                source_response = client.getresponse()
                self.assertEqual(source_response.status, 200)
                self.assertEqual(source_response.getheader("Content-Encoding"),
                                 "deflate")
                self.assertEqual(zlib.decompress(source_response.read()), source)
                expected_files = [
                    {"path": "browser/app.js.z",
                     "after": hashlib.sha256(packed_app).hexdigest()},
                    {"path": "browser/app.js",
                     "after": hashlib.sha256(app).hexdigest()},
                    {"path": "browser/app-source/00-runtime.js.z",
                     "after": hashlib.sha256(packed_source).hexdigest()},
                    {"path": "browser/app-source/00-runtime.js",
                     "after": hashlib.sha256(source).hexdigest()},
                ]
                verified = verify_served_assets(
                    "http://127.0.0.1:%d" % server.server_address[1],
                    expected_files)
                self.assertEqual({path for path, *_ in verified}, {
                    "/app.js", "/app-source/00-runtime.js"})
                by_path = {path: (wire_hash, decoded_hash, encoding)
                           for path, wire_hash, decoded_hash, encoding in verified}
                self.assertEqual(by_path["/app.js"], (
                    hashlib.sha256(packed_app).hexdigest(),
                    hashlib.sha256(app).hexdigest(), "deflate"))
                self.assertEqual(by_path["/app-source/00-runtime.js"], (
                    hashlib.sha256(packed_source).hexdigest(),
                    hashlib.sha256(source).hexdigest(), "deflate"))
                client.close()
            finally:
                server.shutdown()
                server.server_close()
                worker.join(timeout=3)

    def test_proxies_controller_requests_with_private_authorization(self):
        class ControllerHandler(BaseHTTPRequestHandler):
            authorization = None

            def log_message(self, format_string, *args):
                return

            def do_GET(self):
                type(self).authorization = self.headers.get("Authorization")
                payload = json.dumps({"machine": {"temperature_c": 94.0},
                                      "trace": "x" * (3 * 16384)}).encode()
                self.send_response(200)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(payload)))
                self.end_headers()
                self.wfile.write(payload)

        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            site = root / "site"
            site.mkdir()
            (site / "index.html").write_text("dashboard", encoding="utf-8")
            token_file = root / "token.py"
            token_file.write_text('TOKEN = "private-test-token"\n', encoding="utf-8")
            token_file.chmod(0o600)
            controller = ThreadingHTTPServer(("127.0.0.1", 0), ControllerHandler)
            controller_thread = threading.Thread(
                target=controller.serve_forever, daemon=True)
            controller_thread.start()
            dashboard = create_server(
                "127.0.0.1", 0, site,
                controller_url="http://127.0.0.1:%d" % controller.server_address[1],
                token_file=token_file)
            dashboard_thread = threading.Thread(
                target=dashboard.serve_forever, daemon=True)
            dashboard_thread.start()
            try:
                connection = http.client.HTTPConnection(
                    "127.0.0.1", dashboard.server_address[1], timeout=3)
                connection.request("GET", "/v1/state")
                response = connection.getresponse()
                self.assertEqual(response.status, 200)
                self.assertEqual(json.loads(response.read()), {
                    "machine": {"temperature_c": 94.0},
                    "trace": "x" * (3 * 16384),
                })
                self.assertEqual(
                    ControllerHandler.authorization, "Bearer private-test-token")
                connection.close()
            finally:
                dashboard.shutdown()
                dashboard.server_close()
                dashboard_thread.join(timeout=3)
                controller.shutdown()
                controller.server_close()
                controller_thread.join(timeout=3)

    def test_dashboard_proxies_public_operations_without_token(self):
        class ControllerHandler(BaseHTTPRequestHandler):
            calls = []

            def log_message(self, *args):
                pass

            def do_POST(self):
                body = self.rfile.read(int(self.headers["Content-Length"]))
                self.calls.append((self.path, self.headers.get("Authorization"), body))
                self.send_response(202)
                self.send_header("Content-Length", "2")
                self.end_headers()
                self.wfile.write(b"{}")

        controller = ThreadingHTTPServer(("127.0.0.1", 0), ControllerHandler)
        controller_thread = threading.Thread(target=controller.serve_forever, daemon=True)
        controller_thread.start()
        dashboard = create_server(
            "127.0.0.1", 0, ROOT / "web",
            controller_url="http://127.0.0.1:%d" % controller.server_address[1])
        dashboard_thread = threading.Thread(target=dashboard.serve_forever, daemon=True)
        dashboard_thread.start()
        try:
            client = http.client.HTTPConnection(
                "127.0.0.1", dashboard.server_address[1], timeout=3)
            client.request("GET", "/manifest.webmanifest")
            response = client.getresponse()
            self.assertEqual(response.status, 200)
            self.assertEqual(response.getheader("Content-Type"), "application/manifest+json")
            manifest = json.loads(response.read())
            self.assertEqual(manifest["display"], "standalone")
            for icon in manifest["icons"]:
                client.request("GET", "/" + icon["src"])
                response = client.getresponse()
                self.assertEqual(response.status, 200)
                self.assertEqual(response.getheader("Content-Type"), "image/png")
                self.assertTrue(response.read().startswith(b"\x89PNG\r\n\x1a\n"))
            client.request("POST", "/v1/recipes", body=b'{"name":"Espresso"}',
                           headers={"Content-Type": "application/json"})
            response = client.getresponse()
            self.assertEqual(response.status, 202)
            self.assertEqual(response.read(), b"{}")
            self.assertEqual(ControllerHandler.calls, [
                ("/v1/recipes", None, b'{"name":"Espresso"}')])
            client.close()
        finally:
            dashboard.shutdown()
            dashboard.server_close()
            dashboard_thread.join(timeout=3)
            controller.shutdown()
            controller.server_close()
            controller_thread.join(timeout=3)


if __name__ == "__main__":
    unittest.main()
