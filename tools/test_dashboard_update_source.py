"""Dashboard patches preserve the exact release source representation."""
import asyncio
import ast
import base64
import hashlib
import io
import json
import subprocess
import sys
import tempfile
from zipfile import ZipFile
import zlib
import types
from types import SimpleNamespace
import unittest
from unittest.mock import patch
from pathlib import Path

from tools import update_dashboard
from tools.build_release_bundle import (compact_python_indentation,
                                        minify_analysis_worker,
                                        minify_browser_app, release_sources)
from tools.browser_source import (MAX_SOURCE_BYTES, app_source_refs,
                                  assemble_browser_app)
from firmware import connection

ROOT = Path(__file__).resolve().parents[1]
LEGACY_DASHBOARD = ROOT / "tools/fixtures/dashboard-20261116153659.zip"


class DashboardUpdateSourceTests(unittest.TestCase):
    def _fixture_revisions(self):
        # Use the captured release inputs and the committed current source.
        # The updater exercises its real Git reads in a temporary repository.
        project = Path(self.enterContext(tempfile.TemporaryDirectory()))
        with ZipFile(LEGACY_DASHBOARD) as archive:
            archive.extractall(project)
        subprocess.run(["git", "init", "-q"], cwd=project, check=True)
        subprocess.run(["git", "add", "--", "firmware", "web"], cwd=project, check=True)
        subprocess.run([
            "git", "-c", "user.name=Dashboard Test", "-c", "user.email=test@example.invalid",
            "commit", "-qm", "Legacy dashboard release"], cwd=project, check=True)
        legacy = subprocess.check_output(
            ["git", "rev-parse", "HEAD"], cwd=project, text=True).strip()
        subprocess.run(["git", "fetch", "-q", "--depth=1", "--no-tags", str(ROOT), "HEAD"],
                       cwd=project, check=True)
        current = subprocess.check_output(
            ["git", "rev-parse", "FETCH_HEAD"], cwd=project, text=True).strip()
        self.enterContext(patch.object(update_dashboard, "ROOT", project))
        return legacy, current

    def test_multiline_imports_and_reexports_are_discovered_and_bundled(self):
        with tempfile.TemporaryDirectory() as directory:
            web = Path(directory) / "web"
            modules = web / "app-source"
            modules.mkdir(parents=True)
            (web / "app.js").write_text(
                'import {\n  value,\n} from "./app-source/entry.js";\n'
                'export {\n  value,\n};\n', encoding="utf-8")
            (modules / "entry.js").write_text(
                'export {\n  value,\n} from "./leaf.js";\n', encoding="utf-8")
            (modules / "leaf.js").write_text(
                "export const value = 42;\n", encoding="utf-8")

            self.assertEqual(app_source_refs(web),
                ("app-source/entry.js", "app-source/leaf.js"))
            bundle = assemble_browser_app(web)
            bundle_path = Path(directory) / "app.js"
            bundle_path.write_bytes(bundle)
            result = subprocess.run(["node", "-e",
                "if (require(process.argv[1]).value !== 42) process.exit(1);",
                str(bundle_path)], cwd=ROOT, capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_legacy_python_owner_family_requires_deferred_staged_update(self):
        legacy, current = self._fixture_revisions()
        files = update_dashboard.plan(legacy, current, minify_browser=True)
        self.assertTrue(update_dashboard.requires_deferred_python_activation(
            legacy, current, files))
        self.assertIsNotNone(update_dashboard.python_activation_error(
            legacy, current, False, files))
        self.assertIsNone(update_dashboard.python_activation_error(
            legacy, current, True, files))

        commands = list(update_dashboard.commands(files, current,
                                                  defer_python=True))
        self.assertLessEqual(max(len(code.encode()) for code in commands), 4096)

        source_ref = app_source_refs(ROOT / "web")[0]
        source_asset = "browser/" + source_ref
        browser_paths = {"browser/app.js", "browser/app.js.z",
                         source_asset, source_asset + ".z"}
        stage_items = [item for item in files if item["path"] in browser_paths
                       or item["path"].startswith("controller/")]
        legacy_connection_source = update_dashboard.source(
            legacy, "firmware/connection.py")
        legacy_connection_tree = ast.parse(legacy_connection_source)
        route_assignment = next(node for node in legacy_connection_tree.body
            if isinstance(node, ast.Assign) and any(
                isinstance(target, ast.Name) and target.id == "_UI_ASSETS"
                for target in node.targets))
        legacy_routes = ast.literal_eval(route_assignment.value)

        def materialize_base(root):
            (root / "controller").mkdir(parents=True)
            # Use the controller sources shipped in the captured release so a
            # cold import after staging can exercise its complete import path.
            with ZipFile(LEGACY_DASHBOARD) as archive:
                for entry in archive.namelist():
                    if entry.startswith("firmware/") and entry.endswith(".py"):
                        (root / "controller" / Path(entry).name).write_bytes(archive.read(entry))
            (root / "browser").mkdir()
            originals = {}
            for item in stage_items:
                if item["before"] is None:
                    continue
                local = next(local for local, remote in update_dashboard.FILES
                             if remote == item["path"])
                before_bytes = update_dashboard.source(legacy, local)
                if local == "web/app.js" and item["path"] == "browser/app.js":
                    before_bytes = minify_browser_app(before_bytes)
                elif local in update_dashboard.APP_SOURCE_LOCALS and \
                        item["path"].endswith(".z"):
                    before_bytes = zlib.compress(before_bytes, 9)
                self.assertEqual(hashlib.sha256(before_bytes).hexdigest(),
                                 item["before"])
                path = root / item["path"]
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_bytes(before_bytes)
                originals[item["path"]] = before_bytes
            return originals

        def run_file_update(root, items, *, activate):
            original_files = materialize_base(root)
            self.assertFalse((root / "browser/app-source").exists(),
                             "legacy filesystem starts without the nested asset directory")
            connection_module = types.ModuleType("connection")
            connection_module.__file__ = str(root / "controller/connection.py")
            connection_module.server_ready = lambda: True
            connection_module._OUTPUT_STOP_RUNTIME_ENABLED = False
            connection_module._UI_ASSETS = dict(legacy_routes)
            modules = {name: types.ModuleType(name) for name in (
                "coffee_control", "machine_data", "display_ui_runtime")}
            modules["connection"] = connection_module
            modules["ubinascii"] = SimpleNamespace(
                hexlify=lambda value: value.hex().encode(),
                a2b_base64=base64.b64decode)
            with patch.dict(sys.modules, modules):
                commands = list(update_dashboard.commands(
                    items, current, defer_python=True))
                self.assertLessEqual(max(len(code.encode()) for code in commands),
                                     4096)
                namespace = {"exec": lambda *_a, **_k:
                    (_ for _ in ()).throw(AssertionError(
                        "deferred staging executed a Python module"))}
                prepared = activated = False
                for code in commands:
                    if code == update_dashboard.PREPARE:
                        if not activate:
                            with self.assertRaisesRegex(AssertionError,
                                    "staged hash mismatch"):
                                exec(code, namespace)
                            return connection_module, original_files
                        exec(code, namespace)
                        prepared = True
                        for item in items:
                            active_path = root / item["path"]
                            staged_path = Path(str(active_path) + ".workspace-new")
                            self.assertEqual(hashlib.sha256(
                                staged_path.read_bytes()).hexdigest(), item["after"])
                            if item["path"] in original_files:
                                self.assertEqual(active_path.read_bytes(),
                                                 original_files[item["path"]])
                            else:
                                self.assertFalse(active_path.exists())
                    elif code == update_dashboard.ACTIVATE:
                        self.assertTrue(prepared)
                        exec(code, namespace)
                        activated = True
                    else:
                        exec(code, namespace)
                if activate:
                    self.assertTrue(activated)
                return connection_module, original_files

        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            connection_module, old_files = run_file_update(
                root, stage_items, activate=True)
            for item in stage_items:
                self.assertEqual(hashlib.sha256((root / item["path"]).read_bytes()).hexdigest(),
                                 item["after"], item["path"])
            subprocess.run([sys.executable, "-I", "-B", "-c",
                            "import sys; sys.path.insert(0, sys.argv[1]); "
                            "import connection, coffee_control, native_transport",
                            str(root / "controller")], check=True)
            self.assertIn("/" + source_ref, connection_module._UI_ASSETS)
            self.assertEqual(connection_module._UI_ASSETS["/app.js"],
                legacy_routes["/app.js"], "plain legacy app URL remains served during restart")
            self.assertEqual(connection_module.server_ready(), True)

        bad_items = [dict(item) for item in stage_items]
        bad_source = next(item for item in bad_items
                          if item["path"] == source_asset)
        bad_source["after"] = "0" * 64
        bad_items.remove(bad_source)
        bad_items.append(bad_source)
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            connection_module, old_files = run_file_update(root, bad_items,
                                                           activate=False)
            self.assertEqual(connection_module._UI_ASSETS, legacy_routes)
            self.assertEqual((root / "browser/app.js").read_bytes(),
                             old_files["browser/app.js"])
            self.assertEqual((root / "controller/connection.py").read_bytes(),
                             old_files["controller/connection.py"])
            self.assertFalse((root / source_asset).exists())

    def test_browser_source_units_are_compressed_released_and_served(self):
        refs = app_source_refs(ROOT / "web")
        app = minify_browser_app(assemble_browser_app(ROOT / "web"))
        files = release_sources(ROOT)
        self.assertEqual(zlib.decompress(files["browser/app.js.z"]), app)
        self.assertEqual(connection._UI_ASSETS["/app.js"][2], "deflate")
        update_sources = {local for local, _remote in update_dashboard.FILES}
        self.assertTrue({"web/" + ref for ref in refs}.issubset(update_sources))
        raw_total = packed_total = 0
        for ref in refs:
            raw = (ROOT / "web" / ref).read_bytes()
            packed = files["browser/" + ref + ".z"]
            self.assertLessEqual(len(raw), MAX_SOURCE_BYTES)
            self.assertEqual(zlib.decompress(packed), raw)
            raw_total += len(raw)
            packed_total += len(packed)
            route = connection._UI_ASSETS["/" + ref]
            self.assertEqual(route[0], ref)
            self.assertEqual(route[2], "deflate")
        self.assertLess(packed_total, raw_total)

        release_assets = dict(files)
        release_assets["browser/app.js"] = b"stale plain app from previous release"
        opened_paths = []
        def open_asset(path):
            opened_paths.append(path)
            return io.BytesIO(release_assets[path])
        release = SimpleNamespace(available=lambda: True, open_asset=open_asset)
        payload = io.BytesIO()
        async def drain():
            return None
        writer = SimpleNamespace(write=payload.write, drain=drain)
        with patch.object(connection, "_release_assets", release):
            handled = asyncio.run(connection._serve_ui_asset(
                writer, "/" + refs[0], None))
        self.assertTrue(handled)
        headers, body = payload.getvalue().split(b"\r\n\r\n", 1)
        self.assertIn(b"Content-Encoding: deflate", headers)
        self.assertEqual(zlib.decompress(body), (ROOT / "web" / refs[0]).read_bytes())

        payload = io.BytesIO()
        writer = SimpleNamespace(write=payload.write, drain=drain)
        with patch.object(connection, "_release_assets", release):
            handled = asyncio.run(connection._serve_ui_asset(writer, "/app.js", None))
        self.assertTrue(handled)
        headers, body = payload.getvalue().split(b"\r\n\r\n", 1)
        self.assertIn(b"Content-Type: application/javascript; charset=utf-8", headers)
        self.assertIn(b"Content-Encoding: deflate", headers)
        self.assertIn(("Content-Length: %d" % len(files["browser/app.js.z"])).encode(),
                      headers)
        self.assertEqual(opened_paths[-1], "browser/app.js.z",
                         "the current compressed asset wins when an old plain app.js remains")
        self.assertEqual(body, files["browser/app.js.z"])
        self.assertEqual(zlib.decompress(body), app)

    def test_embedded_worker_update_matches_legacy_release_hash_and_served_bytes(self):
        legacy, current = self._fixture_revisions()
        worker_local = "web/analysis-worker.js"
        legacy_source = update_dashboard.source(legacy, worker_local)
        current_source = update_dashboard.source(current, worker_local)
        legacy_release_asset = minify_analysis_worker(legacy_source)
        current_release_asset = minify_analysis_worker(current_source)

        files = update_dashboard.plan(legacy, current, minify_browser=True)
        worker_item = next(item for item in files
                           if item["path"] == "browser/analysis-worker.js")
        self.assertEqual(worker_item["before"],
            hashlib.sha256(legacy_release_asset).hexdigest(),
            "the updater baseline matches the minified legacy release Worker")
        self.assertEqual(worker_item["after"],
            hashlib.sha256(current_release_asset).hexdigest(),
            "the new Worker hash covers its generated static source list")

        commands = update_dashboard.embedded_commands([worker_item], current,
            minify_browser=True, directory="/flash/worker-update")
        encoded_chunks = []
        for command in commands:
            if "ubinascii.a2b_base64(" in command:
                literal = command.split("ubinascii.a2b_base64(", 1)[1].split(")", 1)[0]
                encoded_chunks.append(ast.literal_eval(literal))
        transfer = b"".join(base64.b64decode(chunk)
                             for chunk in encoded_chunks)
        staged = zlib.decompress(transfer)
        self.assertEqual(staged, current_release_asset,
            "embedded minify mode stages the same Worker bytes as its after hash")

        release_files = release_sources(ROOT, minified_app=b"app-test",
            minified_analysis_worker=current_release_asset)
        self.assertEqual(release_files["browser/analysis-worker.js"], staged)
        payload = io.BytesIO()
        async def drain():
            return None
        writer = SimpleNamespace(write=payload.write, drain=drain)
        release = SimpleNamespace(available=lambda: True,
            open_asset=lambda path: io.BytesIO({
                "browser/analysis-worker.js": staged}[path]))
        with patch.object(connection, "_release_assets", release):
            self.assertTrue(asyncio.run(connection._serve_ui_asset(
                writer, "/analysis-worker.js", None)))
        headers, served = payload.getvalue().split(b"\r\n\r\n", 1)
        self.assertIn(("Content-Length: %d" % len(staged)).encode(), headers)
        self.assertEqual(served, staged,
            "the device Worker route serves the updater's after-hash bytes verbatim")

    def test_browser_update_composes_legacy_and_modular_git_revisions(self):
        refs = app_source_refs(ROOT / "web")
        with tempfile.TemporaryDirectory() as directory:
            project = Path(directory)
            subprocess.run(["git", "init", "-q"], cwd=project, check=True)
            subprocess.run(["git", "config", "user.email", "test@example.invalid"],
                           cwd=project, check=True)
            subprocess.run(["git", "config", "user.name", "Browser Source Test"],
                           cwd=project, check=True)
            web = project / "web"
            web.mkdir()
            with ZipFile(LEGACY_DASHBOARD) as archive:
                legacy = archive.read("web/app.js")
            (web / "app.js").write_bytes(legacy)
            subprocess.run(["git", "add", "web/app.js"], cwd=project, check=True)
            subprocess.run(["git", "commit", "-qm", "legacy app"],
                           cwd=project, check=True)
            legacy_revision = subprocess.check_output(
                ["git", "rev-parse", "HEAD"], cwd=project, text=True).strip()

            (web / "app.js").write_bytes((ROOT / "web/app.js").read_bytes())
            for ref in refs:
                target = web / ref
                target.parent.mkdir(parents=True, exist_ok=True)
                target.write_bytes((ROOT / "web" / ref).read_bytes())
            subprocess.run(["git", "add", "web"], cwd=project, check=True)
            subprocess.run(["git", "commit", "-qm", "modular app"],
                           cwd=project, check=True)
            modular_revision = subprocess.check_output(
                ["git", "rev-parse", "HEAD"], cwd=project, text=True).strip()

            files = (("web/app.js", "browser/app.js.z"),
                     ("web/app.js", "browser/app.js")) + tuple(
                pair for ref in refs for pair in (
                    ("web/" + ref, "browser/" + ref + ".z"),
                    ("web/" + ref, "browser/" + ref)))
            with patch.object(update_dashboard, "ROOT", project), \
                 patch.object(update_dashboard, "FILES", files):
                self.assertEqual(update_dashboard.source(
                    legacy_revision, "web/app.js"), legacy)
                old_to_new = update_dashboard.plan(legacy_revision, modular_revision)
                new_paths = {item["path"] for item in old_to_new}
                self.assertEqual(new_paths, {"browser/app.js.z", "browser/app.js"} | {
                    path for ref in refs for path in (
                        "browser/" + ref + ".z", "browser/" + ref)})
                composed = assemble_browser_app(web)
                app_item = next(item for item in old_to_new
                                if item["path"] == "browser/app.js.z")
                self.assertIsNone(app_item["before"],
                    "a legacy monolith adds the new compressed app asset on transition")
                app_bytes = zlib.compress(
                    update_dashboard.minify_browser_app(composed), 9)
                self.assertEqual(app_item["after"], hashlib.sha256(app_bytes).hexdigest())
                legacy_plain = next(item for item in old_to_new
                                    if item["path"] == "browser/app.js")
                self.assertEqual(legacy_plain["before"],
                    hashlib.sha256(legacy).hexdigest(),
                    "the default option preserves the raw legacy app before hash")
                self.assertEqual(legacy_plain["after"], hashlib.sha256(
                    update_dashboard.minify_browser_app(composed)).hexdigest(),
                    "both delivery paths carry the new minified app bytes")
                minified_old_to_new = update_dashboard.plan(
                    legacy_revision, modular_revision, minify_browser=True)
                minified_legacy_plain = next(item for item in minified_old_to_new
                    if item["path"] == "browser/app.js")
                self.assertEqual(minified_legacy_plain["before"], hashlib.sha256(
                    update_dashboard.minify_browser_app(legacy)).hexdigest(),
                    "--minify-browser uses the historical minified before hash")
                update_commands = list(update_dashboard.embedded_commands(
                    old_to_new, modular_revision,
                    directory=str(project / "workspace-update")))
                self.assertLessEqual(max(len(code.encode())
                                         for code in update_commands), 4096)

                changed_ref = next(ref for ref in refs
                    if b"coffee.controller.analysis.v1" in
                    (ROOT / "web" / ref).read_bytes())
                source_path = web / changed_ref
                changed_source = source_path.read_bytes().replace(
                    b"coffee.controller.analysis.v1",
                    b"coffee.controller.analysis.v2", 1)
                self.assertNotEqual(changed_source, source_path.read_bytes())
                source_path.write_bytes(changed_source)
                subprocess.run(["git", "add", "web/" + changed_ref],
                               cwd=project, check=True)
                subprocess.run(["git", "commit", "-qm", "edit one source component"],
                               cwd=project, check=True)
                edited_revision = subprocess.check_output(
                    ["git", "rev-parse", "HEAD"], cwd=project,
                    text=True).strip()
                new_to_new = update_dashboard.plan(modular_revision, edited_revision)
                self.assertEqual({item["path"] for item in new_to_new}, {
                    "browser/app.js.z", "browser/app.js",
                    "browser/" + changed_ref + ".z", "browser/" + changed_ref})
                self.assertIsNone(update_dashboard.python_activation_error(
                    modular_revision, edited_revision, False, new_to_new),
                    "browser-only updates do not require Python restart admission")

    def test_embedded_browser_stages_and_activates_verified_assets(self):
        source_ref = "app-source/config.js"
        local_path = "web/" + source_ref
        release_path = "browser/" + source_ref + ".z"
        source_url = "/" + source_ref
        versions = {"before": b"old browser app", "after": b"".join(
            hashlib.sha256(str(index).encode()).digest() for index in range(1024)) +
            b"const browserAsset = 'repeated browser source';\n" * 4000}
        compressed = zlib.compress(versions["after"], 9)
        self.assertLess(len(compressed), len(versions["after"]) / 2)
        assets = {release_path: zlib.compress(versions["before"], 9),
                  "browser/style.css": b"unchanged style"}
        original = lambda name: io.BytesIO(assets[name])
        release = SimpleNamespace(available=lambda: True, open_asset=original)
        modules = {"connection": SimpleNamespace(_release_assets=release),
                   "ubinascii": SimpleNamespace(a2b_base64=base64.b64decode,
                                                hexlify=lambda b: b.hex().encode()),
                   "deflate": SimpleNamespace(ZLIB=15, DeflateIO=lambda raw, kind:
                       io.BytesIO(zlib.decompress(raw.read())))}
        with tempfile.TemporaryDirectory() as directory, \
                patch.dict(sys.modules, modules), \
                patch.object(update_dashboard, "FILES", ((local_path, release_path),)), \
                patch.object(update_dashboard, "APP_SOURCE_LOCALS",
                             frozenset({local_path})), \
                patch.object(update_dashboard, "source", side_effect=lambda revision, *a, **k:
                             versions[revision]):
            files = update_dashboard.plan("before", "after")
            commands = list(update_dashboard.embedded_commands(files, "after", directory=directory))
            self.assertLessEqual(max(len(code.encode()) for code in commands), 4096)
            namespace = {}
            for code in commands[:-1]:
                exec(code, namespace)
                self.assertLessEqual(sum(path.stat().st_size for path in
                    Path(directory).iterdir()), len(compressed),
                    "staging keeps only the compressed replacement on flash")
            self.assertIs(release.open_asset, original, "staging does not activate partial updates")
            replacement = Path(namespace["_dashboard_files"][0]["replacement"])
            replacement.write_bytes(zlib.compress(b"corrupted stage"))
            with self.assertRaisesRegex(AssertionError, "replacement changed"):
                exec(commands[-1], namespace)
            self.assertIs(release.open_asset, original)
            replacement.write_bytes(zlib.compress(compressed, 9))
            exec(commands[-1], namespace)
            with release.open_asset(release_path) as active:
                self.assertEqual(active.read(), compressed)
            self.assertEqual(release.open_asset("browser/style.css").read(), b"unchanged style")
            # Exercise the production HTTP reader's length/rewind/chunk contract.
            response = io.BytesIO()
            async def drain():
                pass
            writer = SimpleNamespace(write=response.write, drain=drain)
            with patch.object(connection, "_release_assets", release):
                self.assertTrue(asyncio.run(
                    connection._serve_ui_asset(writer, source_url, None)))
            head, body = response.getvalue().split(b"\r\n\r\n", 1)
            self.assertIn(("Content-Length: %d" % len(compressed)).encode(), head)
            self.assertIn(b"Content-Encoding: deflate", head)
            self.assertEqual(body, compressed)
            self.assertEqual(zlib.decompress(body), versions["after"])
            receipt = Path(directory, "dashboard-after.json").read_text()
            self.assertIn('"runtime_only": true', receipt)
            release.open_asset = release._workspace_dashboard_original_open
            self.assertEqual(zlib.decompress(release.open_asset(release_path).read()),
                             versions["before"])

            assets[release_path] = zlib.compress(b"another running version", 9)
            for code in commands[:1]:
                exec(code, namespace)
            with self.assertRaisesRegex(AssertionError, "live asset differs"):
                exec(commands[1], namespace)
            self.assertIs(release.open_asset, original)

    def test_legacy_embedded_update_keeps_plain_routes_and_adds_source_routes(self):
        source_ref = "app-source/00-scope-config.js"
        app_local, source_local = "web/app.js", "web/" + source_ref
        app_raw, app_z = "browser/app.js", "browser/app.js.z"
        source_raw, source_z = "browser/" + source_ref, \
            "browser/" + source_ref + ".z"
        old_app = b"console.log('legacy app');\n"
        new_app = b"console.log('modular app');\n"
        new_source = b"function sourceUnit() { return 7; }\n"

        def source_for(revision, path, missing_ok=False):
            if path == app_local:
                return old_app if revision == "legacy" else new_app
            if path == source_local:
                if revision == "legacy":
                    return None
                return new_source
            raise KeyError(path)

        def template_for(revision, path, missing_ok=False):
            if path != app_local:
                return None
            return b"// legacy monolithic app\n" if revision == "legacy" else \
                b"/* @include app-source/00-scope-config.js */\n"

        files = ((app_local, app_z), (app_local, app_raw),
                 (source_local, source_z), (source_local, source_raw))
        with ZipFile(LEGACY_DASHBOARD) as archive:
            legacy_revision_source = archive.read("firmware/connection.py")
        legacy_tree = ast.parse(legacy_revision_source)
        route_assignment = next(node for node in legacy_tree.body
            if isinstance(node, ast.Assign) and any(
                isinstance(target, ast.Name) and target.id == "_UI_ASSETS"
                for target in node.targets))
        legacy_routes = ast.literal_eval(route_assignment.value)
        self.assertIn("/app.js", legacy_routes)
        self.assertNotIn("/" + source_ref, legacy_routes)
        legacy_serve_node = next(node for node in legacy_tree.body
            if isinstance(node, ast.AsyncFunctionDef) and
            node.name == "_serve_ui_asset")

        assets = {"browser/app.js": old_app}
        original_open = lambda path: io.BytesIO(assets[path])
        release = SimpleNamespace(available=lambda: True, open_asset=original_open)
        legacy_connection = types.ModuleType("connection")
        legacy_connection._release_assets = release
        legacy_connection._UI_ASSETS = dict(legacy_routes)
        legacy_connection.send_stream_response = connection.send_stream_response
        legacy_connection.WRITE_TIMEOUT_MS = connection.WRITE_TIMEOUT_MS
        legacy_connection._reply = connection._reply
        legacy_connection._error = connection._error
        legacy_module = ast.Module(body=[legacy_serve_node], type_ignores=[])
        exec(compile(ast.fix_missing_locations(legacy_module),
                     "pre-task connection.py", "exec"), legacy_connection.__dict__)

        modules = {"connection": legacy_connection,
            "ubinascii": SimpleNamespace(a2b_base64=base64.b64decode,
                hexlify=lambda value: value.hex().encode()),
            "deflate": SimpleNamespace(ZLIB=15, DeflateIO=lambda raw, kind:
                io.BytesIO(zlib.decompress(raw.read())))}
        with patch.dict(sys.modules, modules), \
             patch.object(update_dashboard, "FILES", files), \
             patch.object(update_dashboard, "APP_SOURCE_LOCALS",
                          frozenset({source_local})), \
             patch.object(update_dashboard, "source", side_effect=source_for), \
             patch.object(update_dashboard, "raw_source", side_effect=template_for), \
             patch.object(update_dashboard, "minify_browser_app", side_effect=lambda value: value):
            planned = update_dashboard.plan("legacy", "modular")
            by_path = {item["path"]: item for item in planned}
            self.assertEqual(by_path[app_raw]["before"],
                             hashlib.sha256(old_app).hexdigest())
            self.assertIsNone(by_path[app_z]["before"])
            self.assertIsNone(by_path[source_raw]["before"])

            def embedded_codes(directory):
                return list(update_dashboard.embedded_commands(
                    planned, "modular", directory=directory))

            with tempfile.TemporaryDirectory() as temporary:
                baseline_codes = embedded_codes(str(Path(temporary) / "baseline"))
                baseline_namespace = {}
                exec(baseline_codes[0], baseline_namespace)
                exec(baseline_codes[1], baseline_namespace)
                old_routes = dict(legacy_connection._UI_ASSETS)
                assets[app_raw] = b"concurrently changed plain app"
                with self.assertRaisesRegex(AssertionError, "live asset differs"):
                    exec(baseline_codes[2], baseline_namespace)
                self.assertIs(release.open_asset, original_open)
                self.assertEqual(legacy_connection._UI_ASSETS, old_routes)
                assets[app_raw] = old_app

            success_directory = tempfile.TemporaryDirectory()
            self.addCleanup(success_directory.cleanup)
            codes = embedded_codes(str(Path(success_directory.name) / "update"))
            namespace = {}
            for code in codes[:-1]:
                exec(code, namespace)
            old_routes = dict(legacy_connection._UI_ASSETS)
            staged = {item["path"]: item for item in namespace["_dashboard_files"]}
            replacement = Path(staged[app_z]["replacement"])
            correct_transfer = replacement.read_bytes()
            replacement.write_bytes(zlib.compress(b"corrupt app", 9))
            with self.assertRaisesRegex(AssertionError, "replacement changed"):
                exec(codes[-1], namespace)
            self.assertIs(release.open_asset, original_open)
            self.assertEqual(legacy_connection._UI_ASSETS, old_routes)
            replacement.write_bytes(correct_transfer)
            exec(codes[-1], namespace)

            self.assertEqual(assets[app_raw], old_app,
                "stale plain storage remains unchanged behind the update overlay")
            self.assertEqual(legacy_connection._UI_ASSETS["/" + source_ref],
                (source_ref, "application/javascript; charset=utf-8"))
            with release.open_asset(app_raw) as active:
                self.assertEqual(active.read(), new_app)
            with release.open_asset(source_raw) as active:
                self.assertEqual(active.read(), new_source)
            with release.open_asset(app_z) as active:
                self.assertEqual(zlib.decompress(active.read()), new_app)
            with release.open_asset(source_z) as active:
                self.assertEqual(zlib.decompress(active.read()), new_source)

            async def drain():
                return None
            async def response_for(handler, path):
                payload = io.BytesIO()
                writer = SimpleNamespace(write=payload.write, drain=drain)
                self.assertTrue(await handler(writer, path, None))
                head, body = payload.getvalue().split(b"\r\n\r\n", 1)
                return head, body

            for path, expected in (("/app.js", new_app),
                                   ("/" + source_ref, new_source)):
                head, body = asyncio.run(response_for(
                    legacy_connection._serve_ui_asset, path))
                self.assertEqual(body, expected)
                self.assertNotIn(b"Content-Encoding: deflate", head)

            with patch.object(connection, "_release_assets", release):
                head, body = asyncio.run(response_for(
                    connection._serve_ui_asset, "/app.js"))
                self.assertIn(b"Content-Encoding: deflate", head)
                self.assertEqual(zlib.decompress(body), new_app)

    def test_setup_rejects_frozen_release_before_staging(self):
        connection = SimpleNamespace(__file__="connection.py", server_ready=lambda: True)
        modules = {name: SimpleNamespace() for name in
                   ("coffee_control", "machine_data", "display_ui_runtime", "ubinascii")}
        modules["connection"] = connection
        with patch.dict(sys.modules, modules):
            with self.assertRaisesRegex(ValueError, "browser assets are embedded"):
                exec(update_dashboard.SETUP, {})
            connection.__file__ = "/flash/releases/example/controller/connection.py"
            namespace = {}
            exec(update_dashboard.SETUP, namespace)
            self.assertEqual(namespace["_dashboard_root"], "/flash/releases/example")
            self.assertEqual(namespace["_dashboard_files"], [])

    def test_patch_applies_to_compacted_release_without_changing_browser_bytes(self):
        versions = {'before': b'def value():\n    return 1\n',
                    'after': b'def value():\n    return 2\n'}
        files = (('firmware/connection.py', 'controller/connection.py'),
                 ('web/app.js', 'browser/test.js'))
        for compact in (False, True):
            with patch.object(update_dashboard, 'FILES', files), patch.object(
                    update_dashboard, 'source', side_effect=lambda rev, *a, **k: versions[rev]):
                plan = update_dashboard.plan('before', 'after', compact)
            for item in plan:
                transform = compact_python_indentation if compact and \
                    item['path'].endswith('.py') else lambda source: source
                before, after = (transform(versions[rev]) for rev in ('before', 'after'))
                result = before
                for start, end, encoded in reversed(item['edits']):
                    result = result[:start] + base64.b64decode(encoded) + result[end:]
                self.assertEqual(result, after)
                self.assertEqual(item['before'], hashlib.sha256(before).hexdigest())
                self.assertEqual(item['after'], hashlib.sha256(after).hexdigest())

    def test_destination_release_declares_python_activation(self):
        files = [{"path": "controller/coffee_control.py"}]
        releases = {
            (policy, "firmware/runtime.json"):
            json.dumps({"dashboard_python_activation": policy}).encode()
            for policy in ("live", "restart", "typo")
        }

        def manifest(revision, path, missing_ok=False):
            return releases[revision, path]

        with patch.object(update_dashboard, "source", side_effect=manifest):
            self.assertTrue(update_dashboard.requires_deferred_python_activation(
                "live", "restart", files))
            self.assertFalse(update_dashboard.requires_deferred_python_activation(
                "restart", "live", files))
            with self.assertRaisesRegex(ValueError, "unknown dashboard_python_activation"):
                update_dashboard.requires_deferred_python_activation("live", "typo", files)

    def test_output_stop_startup_state_migration_requires_deferred_activation(self):
        old_control = b"class ControlService:\n    def __init__(self):\n        pass\n"
        new_control = old_control + \
            b"    self._output_stop_persist_completion_pending = False\n"
        versions = {
            "before": {"firmware/coffee_control.py": old_control},
            "after": {"firmware/coffee_control.py": new_control},
        }

        def source_for(revision, path, missing_ok=False):
            value = versions[revision].get(path)
            if value is None and not missing_ok:
                raise KeyError(path)
            return value

        files = [
            {"path": "controller/brew_temperature.py", "before": "a" * 64,
             "after": "b" * 64, "edits": []},
            {"path": "browser/app.js", "before": "c" * 64,
             "after": "d" * 64, "edits": []},
        ]
        controller_files = [files[0]]
        browser_files = [files[1]]
        with patch.object(update_dashboard, "source", side_effect=source_for):
            self.assertFalse(update_dashboard.requires_deferred_python_activation(
                "after", "before", controller_files))
            self.assertTrue(update_dashboard.requires_deferred_python_activation(
                "before", "after", controller_files))
            message = update_dashboard.python_activation_error(
                "before", "after", False, controller_files)
            self.assertIn("Use --defer-python", message)
            self.assertIsNone(update_dashboard.python_activation_error(
                "before", "after", True, controller_files))
            self.assertFalse(update_dashboard.requires_deferred_python_activation(
                "before", "after", browser_files),
                "browser-only changes stay live-activatable")
            self.assertIsNone(update_dashboard.python_activation_error(
                "before", "after", False, browser_files))
