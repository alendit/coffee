import hashlib
import importlib.util
import json
import os
from pathlib import Path
from contextlib import redirect_stderr, redirect_stdout
from io import StringIO
import shlex
import shutil
import subprocess
import sys
import tempfile
import unittest
import zlib
from unittest import mock

from tools.serve_dashboard import resolve_web_root as resolve_dashboard_root
from tools.browser_source import assemble_browser_app
from tools.ota_bundle import COMPONENTS, assemble_bootstrap
from tools import release_payload


ROOT = Path(__file__).resolve().parents[1]
DEPLOY_SCRIPT = ROOT / "tools" / "deploy-workspace.py"
PERSONALIZER = ROOT / "tools" / "personalize-release.py"
BUNDLE_BUILDER = ROOT / "tools" / "build_release_bundle.py"
NATIVE_MANIFEST = ROOT / "firmware" / "native_transport" / "manifest.py"
NATIVE_FATFS_PATCH = (
    ROOT / "firmware" / "native_transport" / "uiflow-native-fatfs.patch")


def load_script(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def sha256(path):
    digest = hashlib.sha256()
    with path.open("rb") as source:
        for block in iter(lambda: source.read(1024 * 1024), b""):
            digest.update(block)
    return digest.hexdigest()


class AtomicReleaseTests(unittest.TestCase):
    def test_stage_requires_locked_minifier_before_committing_a_version_stamp(self):
        builder = load_script("coffee_bundle_builder", BUNDLE_BUILDER)
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            project = root / "project"
            (project / "web").mkdir(parents=True)
            (project / "web" / "app.js").write_text(
                "console.log('test');\n", encoding="utf-8")
            missing_minifier = root / "missing-minifier"
            with mock.patch.object(builder, "MINIFIER_ROOT", missing_minifier), \
                    mock.patch.object(builder, "prepare_build") as prepare:
                with self.assertRaisesRegex(ValueError,
                    "npm ci --prefix .*missing-minifier"):
                    builder.stage(type("Args", (), {
                        "project": str(project), "workspace": str(root / "workspace"),
                    })())
                prepare.assert_not_called()

    def test_minified_browser_release_payload_is_deterministic_and_runs(self):
        builder = load_script("coffee_bundle_builder", BUNDLE_BUILDER)
        source = assemble_browser_app(ROOT / "web")
        first = builder.minify_browser_app(source)
        second = builder.minify_browser_app(source)
        self.assertEqual(first, second,
                         "the locked minifier output is deterministic")
        self.assertGreaterEqual(len(source) - len(first),
            builder.MIN_BROWSER_APP_SAVINGS_BYTES,
            "the generated browser asset meets the main-image size target")

        sources = builder.release_sources(ROOT)
        files = builder.embedded_sources(sources)
        packed_app = files["browser/app.js.z"]
        self.assertEqual(zlib.decompress(packed_app), first,
                         "release sources ship the generated minified asset in its deflate form")
        payload, release_id, entries = builder.build_payload(files)
        parsed_id, parsed_files = release_payload.parse_payload(payload)
        self.assertEqual(parsed_id, release_id)
        self.assertEqual(parsed_files, files,
                         "the embedded payload round trips the exact shipped bytes")
        self.assertEqual(zlib.decompress(parsed_files["controller/main.py.z"]),
                         sources["controller/main.py"],
                         "controller source is packed as the embedded inspection asset")
        app_entry = next(item for item in entries
                         if item["path"] == "browser/app.js.z")
        self.assertEqual(app_entry["bytes"], len(packed_app))
        self.assertEqual(app_entry["sha256"], hashlib.sha256(packed_app).hexdigest(),
                         "the release manifest hashes the compressed artifact")

        node = shutil.which("node")
        self.assertIsNotNone(node, "the generated app acceptance uses Node.js")
        with tempfile.TemporaryDirectory() as temporary:
            app_path = Path(temporary) / "app.js"
            app_path.write_bytes(first)
            syntax = subprocess.run([node, "--check", str(app_path)],
                capture_output=True, text=True, timeout=10)
            self.assertEqual(syntax.returncode, 0, syntax.stdout + syntax.stderr)
            environment = dict(os.environ)
            environment.pop("COFFEE_MONITOR_STATE_PATH", None)
            environment["COFFEE_BROWSER_APP_PATH"] = str(app_path)
            browser = subprocess.run([node, str(ROOT / "tools/test_browser_app.js")],
                cwd=ROOT, env=environment, capture_output=True, text=True,
                timeout=30)
            self.assertEqual(browser.returncode, 0,
                             browser.stdout + browser.stderr)

    def test_native_sd_build_supports_ota_transaction_filenames(self):
        patch = NATIVE_FATFS_PATCH.read_text(encoding="utf-8")
        self.assertIn("CONFIG_FATFS_LFN_HEAP=y", patch)
        self.assertRegex(patch, r"(?m)^\+CONFIG_FATFS_MAX_LFN=128$")

    def test_native_manifest_extends_required_uiflow_startup_manifest(self):
        source = NATIVE_MANIFEST.read_text(encoding="utf-8")
        self.assertIn(
            'include("$(MPY_DIR)/../m5stack/boards/manifest.py")', source)

    def _bundle(self, root, personalized=True):
        root.mkdir(parents=True, exist_ok=True)
        components = {}
        for name in COMPONENTS:
            path = root / "bootstrap" / {
                "partition_table": "partition-table.bin",
                "user_fs": "user-fs.bin",
            }.get(name, name + ".bin")
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(name.encode("ascii"))
            components[name] = path
        bootstrap = root / "bootstrap.bin"
        component_metadata = assemble_bootstrap(
            components, bootstrap, ROOT / "firmware" / "partitions_coffee_ota.csv")
        ota = root / "ota"
        ota.mkdir()
        ota_main = ota / "main.bin"
        ota_main.write_bytes(components["main"].read_bytes())
        ota_manifest = {
            "artifact_schema": "coffee-cores3-ota-v1",
            "release_id": "a" * 64,
            "firmware": {"path": "main.bin", "bytes": ota_main.stat().st_size,
                         "sha256": sha256(ota_main)},
        }
        ota_manifest_path = ota / "manifest.json"
        ota_manifest_path.write_text(json.dumps(ota_manifest), encoding="utf-8")
        manifest = {
            "artifact_schema": "coffee-cores3-ota-v1",
            "personalization_required": not personalized,
            "personalized": personalized,
            "preserved_storage": {"offset": "0xf60000", "bytes": "0x0a0000"},
            "release_id": "a" * 64,
            "bootstrap": {"path": "bootstrap.bin", "bytes": bootstrap.stat().st_size,
                          "sha256": sha256(bootstrap),
                          "components": component_metadata},
            "ota": {"manifest": "ota/manifest.json",
                    "manifest_sha256": sha256(ota_manifest_path)},
        }
        manifest_path = root / "manifest.json"
        manifest_path.write_text(json.dumps(manifest), encoding="utf-8")
        files = sorted(path for path in root.rglob("*") if path.is_file() and
                       path.name != "SHA256SUMS")
        (root / "SHA256SUMS").write_text(
            "".join("%s  %s\n" % (sha256(path), path.relative_to(root))
                    for path in files), encoding="utf-8")
        return bootstrap, components

    def test_deploy_selects_personalized_bootstrap_and_preserves_storage(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            bootstrap, _ = self._bundle(root)
            deploy = subprocess.run(
                [sys.executable, str(DEPLOY_SCRIPT), str(root), "--port", "/dev/ttyUSB0"],
                capture_output=True, text=True, check=True)
            self.assertIn(str(bootstrap), deploy.stdout)
            self.assertIn("write-flash 0x0", deploy.stdout)
            self.assertIn("--before no-reset", deploy.stdout)
            self.assertIn("--after watchdog-reset", deploy.stdout)
            self.assertIn("--baud 460800", deploy.stdout)
            self.assertIn("ROM preflight:", deploy.stdout)
            self.assertIn("--after no-reset --no-stub chip-id", deploy.stdout)

            self.assertIn("0xf60000", (root / "manifest.json").read_text())

    def test_execution_probes_before_write(self):
        deploy = load_script("coffee_deploy_manual", DEPLOY_SCRIPT)
        calls = []
        deploy.execute_deployment(
            Path("firmware.bin"), "/dev/cu.usbmodem101",
            "python -m esptool",
            runner=lambda command, check: calls.append(command))
        self.assertEqual([command[-1] for command in calls],
                         ["chip-id", "firmware.bin"])

    def test_app_repair_writes_only_validated_main_and_recovery_regions(self):
        deploy = load_script("coffee_deploy_repair", DEPLOY_SCRIPT)
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            bootstrap, _ = self._bundle(root)
            root, _ = deploy.validate_bundle(root)
            calls = []
            def runner(command, check):
                calls.append(command)
                if "read-flash" in command:
                    Path(command[-1]).write_bytes((root / "bootstrap/partition-table.bin").read_bytes())
            deploy.execute_deployment(
                bootstrap, "/dev/cu.usbmodem101", "python -m esptool",
                runner=runner,
                repair_root=root)
            self.assertEqual(calls[0][-1], "chip-id")
            write = calls[2][calls[2].index("write-flash") + 1:]
            self.assertEqual(write, ["0x10000", str(root / "bootstrap/main.bin"),
                                     "0xe10000", str(root / "bootstrap/recovery.bin")])

    def test_recovery_only_writes_only_the_fixed_ota_1_region(self):
        deploy = load_script("coffee_deploy_recovery", DEPLOY_SCRIPT)
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            bootstrap, _ = self._bundle(root, personalized=False)
            root, manifest = deploy.validate_bundle(root)
            calls = []
            def runner(command, check):
                calls.append(command)
                if "read-flash" in command:
                    Path(command[-1]).write_bytes((root / "bootstrap/partition-table.bin").read_bytes())
            deploy.execute_deployment(
                bootstrap, "/dev/cu.usbmodem101", "python -m esptool",
                runner=runner,
                recovery_root=root)

            self.assertEqual(calls[0][-1], "chip-id")
            write = calls[2][calls[2].index("write-flash") + 1:]
            recovery = str(root / "bootstrap/recovery.bin")
            self.assertEqual(write, ["0xe10000", recovery])
            self.assertIn("watchdog-reset", calls[2])
            self.assertEqual(manifest["bootstrap"]["components"]["recovery"]["sha256"],
                             sha256(root / "bootstrap/recovery.bin"))
            self.assertNotIn(str(root / "bootstrap/main.bin"), write)
            self.assertNotIn("0xf60000", write)

    def test_app_only_flash_rejects_the_previous_partition_table_before_writing(self):
        deploy = load_script("coffee_deploy_layout", DEPLOY_SCRIPT)
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            bootstrap, _ = self._bundle(root)
            calls = []
            def runner(command, check):
                calls.append(command)
                if "read-flash" in command:
                    Path(command[-1]).write_bytes(b"previous partition table")
            with self.assertRaisesRegex(ValueError, "layout migration"):
                deploy.execute_deployment(bootstrap, "port", "esptool",
                                          runner=runner, recovery_root=root)
            self.assertFalse(any("write-flash" in command for command in calls))

            dry_run = subprocess.run(
                [sys.executable, str(DEPLOY_SCRIPT), str(root), "--port",
                 "/dev/cu.usbmodem101", "--recovery-only"],
                capture_output=True, text=True, check=True)
            self.assertIn("Selected recovery image SHA-256:", dry_run.stdout)
            self.assertIn("write-flash 0xe10000", dry_run.stdout)
            self.assertNotIn("write-flash 0x0 ", dry_run.stdout)
            self.assertNotIn(str(root / "bootstrap/main.bin"), dry_run.stdout)

    def test_recovery_only_and_app_repair_are_mutually_exclusive(self):
        stderr = StringIO()
        with mock.patch.object(sys, "argv", [
                str(DEPLOY_SCRIPT), "/does/not/need/to/exist",
                "--repair-apps", "--recovery-only"]), \
                redirect_stderr(stderr), self.assertRaises(SystemExit) as caught:
            deploy = load_script("coffee_deploy_recovery_exclusive", DEPLOY_SCRIPT)
            deploy.main()
        self.assertEqual(caught.exception.code, 2)
        self.assertIn("not allowed with argument --repair-apps", stderr.getvalue())

    def test_recovery_only_rejects_a_tampered_recovery_component(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            self._bundle(root)
            recovery = root / "bootstrap/recovery.bin"
            recovery.write_bytes(recovery.read_bytes()[:-1] + b"x")
            result = subprocess.run(
                [sys.executable, str(DEPLOY_SCRIPT), str(root), "--port",
                 "/dev/cu.usbmodem101", "--recovery-only"],
                capture_output=True, text=True, check=False)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("bootstrap component checksum mismatch: recovery",
                          result.stderr)
            self.assertNotIn("Command:", result.stdout)

    def test_unpersonalized_bundle_is_refused(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            self._bundle(root, personalized=False)
            for mode in ([], ["--repair-apps"]):
                with self.subTest(mode=mode):
                    result = subprocess.run(
                        [sys.executable, str(DEPLOY_SCRIPT), str(root),
                         "--port", "/dev/ttyUSB0", *mode],
                        capture_output=True, text=True)
                    self.assertNotEqual(result.returncode, 0)
                    self.assertIn("personalize it before USB bootstrap",
                                  result.stderr)
                    self.assertNotIn("Command:", result.stdout)

    def test_personalizer_rejects_executable_secret_source(self):
        personalizer = load_script("coffee_personalizer", PERSONALIZER)
        with tempfile.TemporaryDirectory() as temporary:
            secret_file = Path(temporary) / "coffee_secrets.py"
            secret_file.write_text(
                "SSID = __import__('os').system('true')\n", encoding="utf-8")
            secret_file.chmod(0o600)
            with self.assertRaises(ValueError):
                personalizer.read_private_secrets(secret_file)

    def test_personalizer_reads_only_literal_private_inputs(self):
        personalizer = load_script("coffee_personalizer", PERSONALIZER)
        with tempfile.TemporaryDirectory() as temporary:
            secret_file = Path(temporary) / "coffee_secrets.py"
            secret_file.write_text(
                'SSID = "machine-wifi"\n'
                'WIFI_PASSWORD = "private-password"\n'
                'WEBREPL_PASSWORD = "legacy-recovery"\n', encoding="utf-8")
            secret_file.chmod(0o600)
            api_file = Path(temporary) / "workspace_secrets.py"
            api_file.write_text('TOKEN = "' + ("a" * 64) + '"\n', encoding="utf-8")
            api_file.chmod(0o600)
            one = personalizer.collect_secrets(secret_file, api_file)
            two = personalizer.collect_secrets(secret_file, api_file)
            self.assertEqual(one, two)
            self.assertEqual(one["SSID"], "machine-wifi")
            self.assertEqual(one["TOKEN"], "a" * 64)
            self.assertEqual(one["WEBREPL_PASSWORD"], "legacy-recovery")

    def test_personalizer_fails_closed_without_private_credentials(self):
        personalizer = load_script("coffee_personalizer", PERSONALIZER)
        with mock.patch.dict(os.environ, {}, clear=True):
            with self.assertRaises(ValueError):
                personalizer.collect_secrets(None)

    def test_personalization_stages_private_values_without_logging_them(self):
        personalizer = load_script("coffee_personalizer", PERSONALIZER)
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            base = root / "base"
            component_paths = {}
            for name in COMPONENTS:
                output_name = {
                    "partition_table": "partition-table.bin",
                    "user_fs": "user-fs.bin",
                }.get(name, name + ".bin")
                path = base / "bootstrap" / output_name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_bytes(name.encode("ascii"))
                component_paths[name] = path
            base_bootstrap = base / "bootstrap.bin"
            component_metadata = assemble_bootstrap(
                component_paths, base_bootstrap,
                ROOT / "firmware" / "partitions_coffee_ota.csv")
            ota_dir = base / "ota"
            ota_dir.mkdir()
            ota_main = ota_dir / "main.bin"
            ota_main.write_bytes(component_paths["main"].read_bytes())
            ota_manifest = {
                "artifact_schema": "coffee-cores3-ota-v1",
                "release_id": "c" * 64,
                "firmware": {"path": "main.bin", "bytes": ota_main.stat().st_size,
                             "sha256": sha256(ota_main)},
            }
            (ota_dir / "manifest.json").write_text(json.dumps(ota_manifest))
            manifest = {
                "artifact_schema": "coffee-cores3-ota-v1",
                "personalization_required": True,
                "personalized": False,
                "release_id": "c" * 64,
                "preserved_storage": {"offset": "0xf60000", "bytes": "0x0a0000"},
                "bootstrap": {"path": "bootstrap.bin",
                              "bytes": base_bootstrap.stat().st_size,
                              "sha256": sha256(base_bootstrap),
                              "components": component_metadata},
                "ota": {"manifest": "ota/manifest.json",
                        "manifest_sha256": sha256(ota_dir / "manifest.json")},
                "build_name": "build-coffee-atomic",
            }
            manifest_path = base / "manifest.json"
            manifest_path.write_text(json.dumps(manifest), encoding="utf-8")
            (base / "DEPLOYMENT.md").write_text("private bootstrap", encoding="utf-8")
            base_files = sorted(path for path in base.rglob("*") if path.is_file() and
                                path.name != "SHA256SUMS")
            (base / "SHA256SUMS").write_text(
                "".join("%s  %s\n" % (sha256(path), path.relative_to(base))
                        for path in base_files), encoding="utf-8")
            secrets_file = root / "coffee_secrets.py"
            secrets_file.write_text(
                'SSID = "private-wifi"\nWIFI_PASSWORD = "private-wifi-password"\n'
                'WEBREPL_PASSWORD = "legacy-webrepl"\n',
                encoding="utf-8")
            secrets_file.chmod(0o600)
            api_file = root / "workspace_secrets.py"
            api_file.write_text('TOKEN = "' + "b" * 64 + '"\n', encoding="utf-8")
            api_file.chmod(0o600)
            workspace = root / "workspace"
            m5stack = workspace / "uiflow" / "m5stack"
            staged_user = m5stack / "fs" / "user"
            staged_user.mkdir(parents=True)
            for name in ("boot.py", "main.py", "ota_boot.py", "hardware.json"):
                (staged_user / name).write_text("base " + name, encoding="utf-8")
            build_dir = m5stack / "build-coffee-atomic"
            build_dir.mkdir()
            idf_path = workspace / "esp-idf"
            idf_path.mkdir(parents=True)
            generated = build_dir / "fs-user.bin"

            def fake_make(command, cwd, check):
                self.assertIn("pack_all", command)
                self.assertEqual((staged_user / "coffee_secrets.py").stat().st_mode & 0o777,
                                 0o600)
                self.assertEqual((staged_user / "workspace_secrets.py").stat().st_mode & 0o777,
                                 0o600)
                generated.write_bytes(b"personalized filesystem image")

            output = root / "personalized"
            stdout = StringIO()
            with mock.patch.dict(os.environ, {"IDF_PATH": str(idf_path)}, clear=True), \
                    mock.patch.object(personalizer.subprocess, "run", fake_make), \
                    redirect_stdout(stdout):
                personalizer.personalize(type("Args", (), {
                    "bundle": base,
                    "workspace": workspace,
                    "private_secrets": secrets_file,
                    "api_secrets": api_file,
                    "output": output,
                })())

            self.assertNotIn("private-wifi-password", stdout.getvalue())
            self.assertNotIn("legacy-webrepl", stdout.getvalue())
            self.assertEqual((output / "bootstrap.bin").stat().st_size, 0xF60000)
            self.assertEqual((output / "bootstrap" / "main.bin").read_bytes(),
                             component_paths["main"].read_bytes())
            self.assertEqual((output / "ota" / "main.bin").read_bytes(),
                             ota_main.read_bytes())
            self.assertEqual((output / "bootstrap" / "user-fs.bin").read_bytes(),
                             b"personalized filesystem image")
            self.assertIn("  ota/main.bin\n",
                          (output / "SHA256SUMS").read_text(encoding="utf-8"))
            self.assertEqual((staged_user / "coffee_secrets.py").stat().st_mode & 0o777,
                             0o600)
            self.assertEqual((staged_user / "workspace_secrets.py").stat().st_mode & 0o777,
                             0o600)
            self.assertIn("legacy-webrepl",
                          (output / "recovery" / "legacy-webrepl-password.secret").read_text())
            updated = json.loads((output / "manifest.json").read_text())
            self.assertFalse(updated["personalization_required"])
            self.assertNotIn("private-wifi-password", json.dumps(updated))

    def test_base_stage_contains_stable_launchers_and_embedded_release_without_credentials(self):
        builder = load_script("coffee_bundle_builder", BUNDLE_BUILDER)
        with tempfile.TemporaryDirectory() as temporary:
            workspace = Path(temporary)
            root = workspace / "uiflow" / "m5stack"
            (root / "fs" / "user").mkdir(parents=True)
            (root / "fs" / "user" / "old-app.py").write_text("old", encoding="utf-8")
            board_files = root / "boards" / "M5STACK_CoreS3" / "files"
            (board_files / "system").mkdir(parents=True)
            (board_files / "user").mkdir(parents=True)
            (board_files / "system" / "old.html").write_text("old", encoding="utf-8")
            cmodule = root / "cmodules" / "coffee_uart"
            cmodule.mkdir(parents=True)
            (cmodule / "micropython.cmake").write_text("native", encoding="utf-8")
            sqlite_stage = workspace / "sqlite-stage"
            sqlite_stage.mkdir()
            for name in ("sqlite3.c", "sqlite3.h", "sqlite3ext.h"):
                (sqlite_stage / name).write_text(name, encoding="ascii")
            algorithm_asset = workspace / "algorithm.so"
            algorithm_asset.write_bytes(b"fixture brew plugin")
            with mock.patch.object(builder, "prepare_build", return_value=("20261016123456", "pinned")):
                with mock.patch.object(builder, "build_brew_algorithm",
                                       return_value=algorithm_asset):
                    with mock.patch("tools.stage_sqlite.stage", return_value=sqlite_stage):
                        builder.stage(type("Args", (), {
                            "project": str(ROOT), "workspace": str(workspace),
                        })())
            staged = {path.name for path in (root / "fs" / "user").iterdir()}
            self.assertEqual(staged, {"boot.py", "main.py", "ota_boot.py",
                                      "hardware.json"})
            self.assertNotIn("coffee_secrets.py", staged)
            self.assertNotIn("workspace_secrets.py", staged)
            self.assertNotIn("old-app.py", staged)
            self.assertFalse((root / "fs" / "user" / "browser").exists())
            frozen = root / "coffee-frozen"
            self.assertEqual((frozen / "coffee_main.py").read_bytes(),
                builder.compact_python_indentation(
                    (ROOT / "firmware" / "main.py").read_bytes()))
            self.assertTrue((frozen / "coffee_boot.py").is_file())
            self.assertTrue((frozen / "connection.py").is_file())
            self.assertTrue((cmodule / "coffee_release_assets.h").is_file())
            payload_source = (root / "cmodules" / "coffee_uart" /
                              "coffee_release_payload.c").read_bytes()
            for name in ("sqlite3.c", "sqlite3.h", "sqlite3ext.h"):
                self.assertEqual((cmodule / name).read_text(encoding="ascii"), name)
            self.assertIn(b"coffee_release_payload_id[]", payload_source)
            self.assertIn(b'coffee_firmware_version[] = "20261016123456"', payload_source)
            self.assertNotIn(b"private-wifi-password", payload_source)
            self.assertNotIn(b"coffee_secrets.py", payload_source)
            self.assertFalse((board_files / "system").exists())
            self.assertFalse((board_files / "user").exists())
            staged_profile = json.loads(
                (root / "fs" / "user" / "hardware.json").read_text())
            self.assertEqual(staged_profile["mode"], "bench")
            self.assertTrue(staged_profile["machine_io_enabled"])

    def test_finished_bundle_contains_ota_image_and_bootstrap_offsets(self):
        builder = load_script("coffee_bundle_builder", BUNDLE_BUILDER)
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            project = root / "project"
            firmware_source = project / "firmware"
            web_source = project / "web"
            firmware_source.mkdir(parents=True)
            (firmware_source / "partitions_coffee_ota.csv").write_bytes(
                (ROOT / "firmware" / "partitions_coffee_ota.csv").read_bytes())
            web_source.mkdir()
            for name in builder.BOARD_FILES + ("hardware.json",):
                (firmware_source / name).write_text(name, encoding="utf-8")
            (firmware_source / "version.txt").write_text("20261016123456\n")
            (firmware_source / "hardware.json").write_bytes(
                (ROOT / "firmware" / "hardware.json").read_bytes())
            for name in builder.WEB_FILES:
                text = "console.log('fixture');\n" if name == "app.js" else name
                (web_source / name).write_text(text, encoding="utf-8")
            workspace = root / "workspace"
            algorithm_asset = workspace / "brew-plugin-artifact" / \
                "coffee_brew_algorithm.so"
            algorithm_asset.parent.mkdir(parents=True)
            algorithm_asset.write_bytes(b"fixture brew plugin")
            for relative in (
                    "tools/build-firmware.sh",
                    "tools/build_release_bundle.py",
                    "firmware/native_transport/peripheral-size-fit.patch"):
                path = project / relative
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text("recipe fixture\n", encoding="utf-8")
            release_id = builder.build_payload(
                builder.embedded_sources(
                    builder.release_sources(project, algorithm_asset)))[1]
            components = {}
            for name in ("firmware", "recovery", "bootloader", "partition_table",
                         "nvs", "user_fs"):
                path = root / (name + ".bin")
                path.write_bytes(name.encode("ascii"))
                if name == "firmware":
                    path.write_bytes(
                        b"test-app\0COFFEE_RELEASE_ID:" +
                        release_id.encode("ascii") +
                        b"\0COFFEE_FIRMWARE_VERSION:20261016123456\0")
                if name == "recovery":
                    path.write_bytes(b"recovery-app\0" + b"20261016123456\0")
                components[name] = path
            sdkconfig = components["firmware"].parent / "sdkconfig"
            sdkconfig.write_text(
                "CONFIG_FATFS_MAX_LFN=128\nCONFIG_COMPILER_OPTIMIZATION_PERF=y\n",
                encoding="utf-8")
            (workspace / "uiflow").mkdir(parents=True)
            (workspace / "esp-idf").mkdir()
            uiflow = workspace / "uiflow"
            response = root / "compile-flags.rsp"
            response.write_text("-O2 -O3\n", encoding="utf-8")
            compile_commands = []
            for component, relative in builder.PERIPHERAL_SIZE_TARGETS:
                source = uiflow / relative / (component.replace("-", "_") + ".c")
                source.parent.mkdir(parents=True, exist_ok=True)
                source.write_text("/* compile fixture */\n", encoding="utf-8")
                compile_commands.append({
                    "directory": str(root),
                    "file": str(source),
                    "command": shlex.join([
                        "xtensa-esp32s3-elf-gcc", "@" + str(response),
                        "-Os", "-c", str(source)]),
                })
            native_source = uiflow / builder.COFFEE_NATIVE_SOURCE_ROOT / \
                "coffee_uart.c"
            native_source.parent.mkdir(parents=True, exist_ok=True)
            native_source.write_text("/* native compile fixture */\n",
                                     encoding="utf-8")
            compile_commands.append({
                "directory": str(root),
                "file": str(native_source),
                "command": shlex.join([
                    "xtensa-esp32s3-elf-gcc", "@" + str(response),
                    "-Os", "-c", str(native_source)]),
            })
            (root / "compile_commands.json").write_text(
                json.dumps(compile_commands), encoding="utf-8")
            output = root / "bundle"
            with mock.patch.object(builder, "_git_revision", return_value="pinned"), \
                    mock.patch.object(builder, "verify_build", return_value=("20261016123456", "pinned")), \
                    mock.patch.object(builder, "validate_partition_table_binary"):
                finish_args = type("Args", (), {
                    "project": project,
                    "workspace": workspace,
                    "firmware": components["firmware"],
                    "recovery": components["recovery"],
                    "bootloader": components["bootloader"],
                    "partition_table": components["partition_table"],
                    "nvs": components["nvs"],
                    "user_fs": components["user_fs"],
                    "output": output,
                })()
                builder.finish(finish_args)

            manifest = json.loads((output / "manifest.json").read_text(encoding="utf-8"))
            self.assertEqual(manifest["artifact_schema"], "coffee-cores3-ota-v1")
            self.assertEqual(manifest["firmware_version"], "20261016123456")
            self.assertEqual(manifest["source_revision"], "pinned")
            self.assertIn("--update", manifest["ota_command"].split())
            self.assertIn("--observe-boot", manifest["ota_command"].split())
            instructions = (output / "DEPLOYMENT.md").read_text(encoding="utf-8")
            self.assertIn("--update --machine-off --observe-boot", instructions)
            self.assertIn("installs verified Wi-Fi uploads automatically", instructions)
            ota_manifest = json.loads((output / "ota/manifest.json").read_text())
            self.assertEqual(ota_manifest["firmware_version"], "20261016123456")
            self.assertEqual(ota_manifest["source_revision"], "pinned")
            self.assertEqual(manifest["build_optimization"],
                             ota_manifest["build_optimization"])
            self.assertEqual(manifest["build_optimization"]["profile"],
                             "cores3-peripheral-size-fit-v2")
            self.assertEqual(
                [row["component"] for row in
                 manifest["build_optimization"]["compile_command_evidence"]
                 ["peripheral_components"]],
                ["esp-dl", "esp32-camera", "espressif__esp_jpeg",
                 "human_face_detect", "pedestrian_detect",
                 "human_face_recognition", "espressif__quirc",
                 "audio_pipeline", "espressif__esp_codec_dev", "esp-adf-libs"])
            self.assertEqual(manifest["release_id"],
                             builder.build_payload(builder.embedded_sources(
                                 builder.release_sources(project, algorithm_asset)))[1])
            minified_app = builder.release_sources(
                project, algorithm_asset)["browser/app.js.z"]
            app_source = next(item for item in ota_manifest["sources"]
                              if item["path"] == "browser/app.js.z")
            self.assertEqual(app_source["bytes"], len(minified_app))
            self.assertEqual(app_source["sha256"],
                             hashlib.sha256(minified_app).hexdigest(),
                             "the OTA manifest hashes the exact compressed app bytes")
            self.assertEqual(zlib.decompress(minified_app),
                builder.minify_browser_app(assemble_browser_app(project / "web")))
            self.assertEqual(
                manifest["hardware_profile"]["source"],
                "firmware/hardware.json")
            self.assertEqual(
                manifest["hardware_profile"]["sha256"],
                sha256(firmware_source / "hardware.json"))
            self.assertEqual((output / "ota" / "main.bin").read_bytes(),
                             components["firmware"].read_bytes())
            self.assertIn(b"COFFEE_RELEASE_ID:" + release_id.encode("ascii") + b"\0",
                          (output / "ota" / "main.bin").read_bytes())
            self.assertEqual((output / "bootstrap.bin").stat().st_size, 0xF60000)
            self.assertTrue(manifest["ota"]["manifest_sha256"])
            self.assertIn("ota_update.py",
                          (output / "DEPLOYMENT.md").read_text(encoding="utf-8"))
            sums = (output / "SHA256SUMS").read_text(encoding="utf-8")
            self.assertIn("  ota/main.bin\n", sums)

            sdkconfig.write_text("CONFIG_FATFS_MAX_LFN=64\n", encoding="utf-8")
            insufficient_lfn_output = root / "insufficient-lfn-bundle"
            finish_args.output = insufficient_lfn_output
            with mock.patch.object(builder, "_git_revision", return_value="pinned"), \
                    mock.patch.object(builder, "verify_build", return_value=("20261016123456", "pinned")), \
                    mock.patch.object(builder, "validate_partition_table_binary"):
                with self.assertRaisesRegex(
                        ValueError, "CONFIG_FATFS_MAX_LFN must be at least 128"):
                    builder.finish(finish_args)
            self.assertFalse(insufficient_lfn_output.exists())

            sdkconfig.write_text(
                "CONFIG_FATFS_MAX_LFN=128\nCONFIG_COMPILER_OPTIMIZATION_PERF=y\n",
                encoding="utf-8")
            components["firmware"].write_bytes(b"stale-app")
            stale_output = root / "stale-bundle"
            finish_args.output = stale_output
            with mock.patch.object(builder, "_git_revision", return_value="pinned"), \
                    mock.patch.object(builder, "verify_build", return_value=("20261016123456", "pinned")), \
                    mock.patch.object(builder, "validate_partition_table_binary"):
                with self.assertRaisesRegex(ValueError, "staged release identity"):
                    builder.finish(finish_args)
            self.assertFalse(stale_output.exists())

if __name__ == "__main__":
    unittest.main()
