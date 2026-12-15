"""Retained display layout, native bindings, and source-editor behavior."""
import json
import hashlib
from pathlib import Path
import tempfile
import threading
import unittest
from unittest import mock

from firmware import display_dimensions, display_ui
from firmware import display_ui_runtime as display_ui_runtime_module
from firmware.display_ui_runtime import DisplayUIRuntime, MAX_EDIT_CHUNK_BYTES


ROOT = Path(__file__).resolve().parents[1]


class DisplayUiBaselineTests(unittest.TestCase):
    @staticmethod
    def layout(rotation):
        width, height = display_dimensions.dimensions_for_rotation(rotation)
        snapshot = {"display_geometry": {
            "rotation": rotation, "width": width, "height": height,
            "generation": 1}}
        commands = display_ui.compose(snapshot, wifi_connected=True,
            lcc_active=True, gicar_active=False, firmware_version="test")
        return commands, width, height

    def test_retained_layout_fits_native_limits_in_both_orientations(self):
        for rotation in (0, 1):
            with self.subTest(rotation=rotation):
                commands, width, height = self.layout(rotation)
                self.assertEqual(commands[0], ["fillScreen", display_ui.BACKGROUND])
                self.assertLessEqual(len(commands), 320)
                depth = 0
                for command in commands:
                    if command[0] == "when":
                        depth += 1
                    elif command[0] == "endWhen":
                        depth -= 1
                        self.assertGreaterEqual(depth, 0)
                    elif command[0] == "drawValue":
                        # A long fallback rejects the whole retained layout.
                        self.assertLess(len(command[3].encode("utf-8")), 8)
                        self.assertTrue(0 <= command[4] < width)
                        self.assertTrue(0 <= command[5] < height)
                self.assertEqual(depth, 0)

    def test_visible_readings_follow_the_page(self):
        for rotation in (0, 1):
            commands, width, _ = self.layout(rotation)

            def page(*flags):
                visible, values, operations = [True], set(), set()
                indicators = set()
                for command in commands:
                    if command[0] == "when":
                        visible.append(visible[-1] and (command[1] in flags) == command[2])
                    elif command[0] == "endWhen":
                        visible.pop()
                    elif visible[-1]:
                        operations.add(command[0])
                        if command[0] == "drawValue":
                            values.add(command[1])
                        for item in command[1:]:
                            if isinstance(item, list):
                                indicators.add(item[0])
                                if command[0] in ("drawSmoothLine", "fillCircle"):
                                    self.assertTrue(width * 0.6 < command[1] < width)
                                    self.assertTrue(0 <= command[2] < 40)
                self.assertEqual(indicators, {"wifi", "bluetooth_color", "pump_color",
                                              "pressure_color", "lcc", "gicar"}, flags)
                self.assertIn("firmware", values)
                self.assertIn("drawSmoothLine", operations)
                return values, operations

            with self.subTest(rotation=rotation):
                standby, commands_shown = page("standby")
                self.assertIn("firmware", standby)
                self.assertIn("drawStatistics", commands_shown)
                # The default footer used to add permanent override status.
                # Enabling a control must leave the same readings visible.
                for mode, extra, states in (
                        ("ready_page", "recipe_name", ((), ("override",))),
                        ("steam", "display_elapsed", ((), ("steam_override",),
                                                     ("steam_override", "steam_active")))):
                    for flags in states:
                        values, ops = page("common_page", mode, *flags)
                        self.assertEqual(values, {"firmware", "thermal_title", "thermal_reading",
                                                  "thermal_warning", "reading_heat",
                                                  "display_target", extra})
                        self.assertEqual("drawReadyGraph" in ops, mode == "ready_page")
                        self.assertEqual("drawTemperatureGraph" in ops, mode == "steam")
                cleaning, _ = page("common_page", "ready_page", "cleaning")
                self.assertIn("cleaning_label", cleaning)
                fault, _ = page("common_page", "ready_page", "thermal_warning")
                self.assertIn("thermal_warning", fault)
                self.assertIn("reading_heat", fault)
                self.assertNotIn("recipe_name", fault)
                recipe, _ = page("common_page", "ready_page", "navigation", "recipes")
                self.assertTrue({"recipe_name", "recipe_footer"} <= recipe)
                live = ("common_page", "shot_page", "brew")
                shot, ops = page(*live, "bluetooth")
                self.assertTrue({"objective_reading", "stage_caption", "display_elapsed",
                                 "shot_warning", "shot_target", "shot_secondary",
                                 "flow", "temperature", "shot_pump"} <= shot)
                self.assertIn("drawLiveGraph", ops)
                self.assertNotIn("thermal_title", shot)
                staged, _ = page(*live, "bluetooth", "staged")
                self.assertIn("flow", staged)
                loading, _ = page(*live, "bluetooth", "shot_loading")
                self.assertNotIn("flow", loading)
                disconnected, _ = page(*live)
                self.assertNotIn("flow", disconnected)
                self.assertIn("shot_secondary", disconnected)
                result, _ = page("common_page", "shot_page", "review_page", "result")
                self.assertTrue({"timestamp", "review_hint", "review_stop"} <= result)
                history, _ = page("common_page", "shot_page", "review_page", "history")
                self.assertTrue({"yield_g", "history_position", "review_stop"} <= history)
                details, _ = page("common_page", "shot_page", "review_page", "history", "review_details")
                self.assertTrue({"temperature_label", "pump_range", "average_flow"} <= details)

    def test_settings_layout_remains_a_live_editable_builtin_page(self):
        from firmware import brew_temperature_display
        snapshot = {
            "display_geometry": {"rotation": 1, "width": 320, "height": 240},
            "brew_temperature": {"sensor_temperature_c": 100.0,
                "brew_reference_temperature_c": 94.0,
                "boiler_target_temperature_c": 104.0,
                "estimated_flow_ml_s": 2.0},
            "brew_temperature_ui": {"page": "settings", "page_index": 0,
                "page_count": 5, "enabled": False, "control_phase": "armed",
                "save_state": "saved", "fields": []},
        }
        commands = brew_temperature_display.compose_settings(snapshot)
        strings = [command[1] for command in commands if command[0] == "drawString"]
        self.assertIn("BREW SETTINGS", strings)
        self.assertIn("RAW", strings)
        self.assertIn("BREW", strings)
        self.assertTrue(any(command[:2] == ["drawString", "< Back"]
                            for command in commands))


class FakeDisplayNative:
    def __init__(self):
        self.frame = None
        self.frames = []
        self.busy = False
        self.lcc_bytes = 0
        self.gicar_bytes = 0

    def snapshot(self):
        return {"temperature_c": 93.0, "sample_age_ms": 100,
                "effective_target_temperature_c": 94.0,
                "heater_percent": 50, "timer_text": "READY",
                "steam_mode": False, "steam_mode_known": True,
                "temperature_graph_60s": [92.0],
                "heater_graph_60s": [50], "lcc_bytes": self.lcc_bytes,
                "gicar_bytes": self.gicar_bytes,
                "display_geometry": {"rotation": 0, "width": 240,
                    "height": 320, "generation": 1}}

    def display_ui_validate(self, commands, geometry_generation=None):
        return isinstance(commands, (list, tuple)) and bool(commands) and \
            commands[0][0] == "fillScreen" and len(commands) <= 320

    def display_ui_publish(self, commands, geometry_generation=None):
        if self.busy:
            raise RuntimeError("mailbox busy")
        self.frame = json.loads(json.dumps(commands))
        self.frames.append(self.frame)
        return {"published": True, "command_count": len(commands)}

    def data_status(self):
        return {"display_ui_available": int(self.frame is not None),
                "display_ui_stale": int(self.frame is None),
                "display_ui_generation": len(self.frames),
                "display_ui_errors": 0,
                "display_ui_command_count": len(self.frame or [])}


class DisplayUiRuntimeTests(unittest.TestCase):
    BASELINE = ROOT / "firmware/display_ui.py"
    RUNTIME = "runtime-1"
    SOURCE = ("def compose(snapshot, wifi_connected=False, lcc_active=False, "
              "gicar_active=False, firmware_version='test'):\n"
              "    return [['fillScreen', 1], ['drawString', 'edited', 8, 6], "
              "['drawValue', 'temperature', '%.1f C', '--.- C', 8, 37, False]]\n").encode()

    def setUp(self):
        display_dimensions.configure(0, 240, 320, 1)
        display_ui._configure_dimensions({"display_geometry": {
            "rotation": 0, "width": 240, "height": 320, "generation": 1}})

    def test_start_installs_baseline_synchronously_without_python_worker(self):
        with tempfile.TemporaryDirectory(prefix="coffee-ui-native-start-") as directory:
            runtime = self.make_runtime(directory)
            with mock.patch.object(display_ui_runtime_module._thread,
                                   "start_new_thread") as start_worker:
                status = runtime.start()
                start_worker.assert_not_called()
            self.assertEqual(status["worker_state"], "native")
            self.assertTrue(runtime.native.frame)
            self.assertEqual(len(runtime.native.frames), 1)

    def make_runtime(self, directory, native=None, runtime_id=RUNTIME,
                     release_id="release-a", runtime_class=DisplayUIRuntime,
                     clock_ms=None):
        return runtime_class(native or FakeDisplayNative(), runtime_id, release_id,
                             "20261016232029", overlay_dir=str(directory),
                             baseline_path=str(self.BASELINE), clock_ms=clock_ms)

    def test_embedded_baseline_remains_readable_and_editable_without_source_files(self):
        baseline = self.BASELINE.read_bytes()
        with tempfile.TemporaryDirectory() as directory, \
                mock.patch.object(display_ui_runtime_module._release_assets,
                                  "available", return_value=True), \
                mock.patch.object(display_ui_runtime_module._release_assets,
                                  "source_bytes", return_value=baseline) as source:
            runtime = DisplayUIRuntime(FakeDisplayNative(), self.RUNTIME, "release-a",
                "test", overlay_dir=directory)
            self.assertEqual(runtime._baseline_bytes, baseline)
            self.assertIs(runtime._baseline_compose, display_ui.compose)
            status = runtime.start()
            self.assertEqual(status["worker_state"], "native")
            self.assertTrue(runtime.native.frame)
            self.assertEqual(runtime.source("baseline")["text"],
                             baseline.decode()[:512])
        source.assert_called_with("display_ui.py", display_ui_runtime_module.MAX_SOURCE_BYTES)

    def test_task_state_still_routes_through_the_active_editable_composer(self):
        with tempfile.TemporaryDirectory(prefix="coffee-ui-task-route-") as directory:
            runtime = self.make_runtime(directory)
            seen = []
            def editable(snapshot, *_args):
                ui = snapshot.get("brew_temperature_ui", {})
                seen.append(ui.get("task_view", {}).get("view"))
                return [["fillScreen", 1], ["drawString", "custom", 8, 6]]
            snapshot = {"brew_temperature_ui": {
                "task_view": {"view": "ready"}}, "lcc_bytes": 0,
                "gicar_bytes": 0}
            commands = runtime._compose_routed(editable, snapshot, 100)
            self.assertEqual(seen, ["ready"])
            self.assertEqual(commands[1][1], "custom")

    def transfer(self, runtime, source=None, transfer_id="a" * 32):
        source = source or self.SOURCE
        revision = runtime.status()["active_revision"]
        runtime.replace_begin(transfer_id, runtime.runtime_id, revision,
                             len(source), hashlib.sha256(source).hexdigest())
        for offset in range(0, len(source), MAX_EDIT_CHUNK_BYTES):
            runtime.replace_write(transfer_id, runtime.runtime_id, offset,
                                  source[offset:offset + MAX_EDIT_CHUNK_BYTES])
        return transfer_id, revision

    def test_display_ui_error_does_not_call_missing_exception_init(self):
        with tempfile.TemporaryDirectory(prefix="coffee-ui-error-init-") as directory:
            runtime = self.make_runtime(directory)
            error_type = display_ui_runtime_module.DisplayUIError
            with mock.patch.dict(display_ui_runtime_module.__dict__,
                                 {"Exception": None}):
                with self.assertRaises(error_type) as raised:
                    runtime._prepare_source(b"def compose(:\n")
            self.assertEqual(raised.exception.code, "source_execution_failed")
            self.assertEqual(raised.exception.message, "SyntaxError")
            self.assertEqual(str(raised.exception), "SyntaxError")

    def test_empty_pending_override_skips_lock_and_pending_source_still_loads(self):
        class CountedLock:
            def __init__(self):
                self.lock = threading.Lock()
                self.acquires = 0
                self.releases = 0

            def acquire(self, *args):
                self.acquires += 1
                return self.lock.acquire(*args)

            def release(self):
                self.releases += 1
                self.lock.release()

        with tempfile.TemporaryDirectory(prefix="coffee-ui-empty-load-") as directory:
            runtime = self.make_runtime(directory)
            runtime._baseline_published = True
            lock = CountedLock()
            runtime._lock = lock
            self.assertFalse(runtime._load_pending_override())
            self.assertEqual((lock.acquires, lock.releases), (0, 0))

            runtime._pending_saved_source = self.SOURCE
            runtime._pending_saved_revision = hashlib.sha256(self.SOURCE).hexdigest()
            runtime._pending_saved_transfer_id = "a" * 32
            self.assertTrue(runtime._load_pending_override())
            self.assertEqual((lock.acquires, lock.releases), (2, 2))
            self.assertEqual(runtime._active_source, "override")
            self.assertEqual(runtime._active_revision,
                             hashlib.sha256(self.SOURCE).hexdigest())

    def test_preview_commit_reboot_and_reset_keep_overlay_separate_from_release(self):
        with tempfile.TemporaryDirectory(prefix="coffee-ui-state-") as directory:
            native = FakeDisplayNative()
            runtime = self.make_runtime(directory, native)
            runtime.start()
            baseline_frame = json.loads(json.dumps(native.frame))
            baseline_count = len(native.frames)
            transfer_id, revision = self.transfer(runtime)
            preview = runtime.replace_preview(transfer_id, self.RUNTIME, revision)
            self.assertTrue(preview["valid"])
            self.assertFalse(preview["persisted"])
            self.assertEqual(runtime.status()["active_revision"], revision)
            self.assertEqual(list(Path(directory).glob("source-*.py")), [])
            self.assertEqual(native.frame, baseline_frame)
            self.assertEqual(len(native.frames), baseline_count)

            committed = runtime.replace_commit(transfer_id, self.RUNTIME, revision)
            self.assertTrue(committed["committed"], repr(committed))
            self.assertEqual(len(native.frames), baseline_count + 1)
            self.assertEqual(native.frame[1][1], "edited")
            self.assertEqual(runtime.status()["active_source"], "override")
            saved = runtime.source("saved", 0, 512)
            self.assertIn("def compose", saved["text"])

            rebooted = self.make_runtime(directory, FakeDisplayNative(),
                                         runtime_id="runtime-2", release_id="release-b")
            self.assertEqual(rebooted.status()["active_source"], "baseline")
            self.assertEqual(rebooted.status()["load_state"], "pending")
            rebooted_status = rebooted.start()
            self.assertTrue(rebooted._baseline_published)
            self.assertEqual(rebooted_status["active_revision"], committed["active_revision"])
            self.assertEqual(rebooted_status["active_source"], "override")
            self.assertEqual(rebooted.native.frame[1][1], "edited")
            baseline_frame = json.loads(json.dumps(rebooted.native.frames[0]))
            frame_count = len(rebooted.native.frames)
            reset = rebooted.reset("runtime-2", committed["active_revision"])
            self.assertTrue(reset["reset"])
            self.assertEqual(len(rebooted.native.frames), frame_count + 1)
            self.assertEqual(rebooted.native.frame, baseline_frame)
            self.assertEqual(rebooted.status()["active_source"], "baseline")
            self.assertFalse(rebooted.status()["saved_override"])
            self.assertEqual({path.name for path in Path(directory).glob("source-*.py")},
                             {"source-%s.py" % transfer_id})

    def test_reset_uses_initialized_baseline_without_reprepare_and_persists(self):
        with tempfile.TemporaryDirectory(prefix="coffee-ui-reset-baseline-") as directory:
            runtime = self.make_runtime(directory)
            runtime.start()
            self.assertEqual(runtime.baseline_path, str(self.BASELINE))
            self.assertIs(runtime._baseline_compose, display_ui.compose)
            self.assertEqual(runtime._baseline_revision,
                hashlib.sha256(runtime._baseline_bytes).hexdigest())
            transfer_id, revision = self.transfer(runtime)
            committed = runtime.replace_commit(
                transfer_id, self.RUNTIME, revision)
            self.assertTrue(committed["committed"])

            with mock.patch.object(runtime, "_prepare_source",
                                   side_effect=AssertionError(
                                       "reset must use the initialized baseline")) as prepare:
                reset = runtime.reset(self.RUNTIME,
                                      committed["active_revision"])
            self.assertTrue(reset["reset"])
            prepare.assert_not_called()
            self.assertIs(runtime._active_compose, runtime._baseline_compose)
            marker = runtime._marker(runtime._marker_index)
            self.assertEqual(marker["state"], "baseline")
            self.assertFalse(runtime.status()["saved_override"])

            rebooted = self.make_runtime(directory, runtime_id="runtime-2")
            self.assertEqual(rebooted.status()["active_source"], "baseline")
            self.assertEqual(rebooted.status()["active_revision"],
                             rebooted._baseline_revision)
            self.assertFalse(rebooted.status()["saved_override"])
            self.assertEqual(rebooted.start()["worker_state"], "native")
            self.assertTrue(rebooted.native.frame)

    def test_invalid_source_and_storage_failure_preserve_active_revision_and_frame(self):
        class FailingMarkerRuntime(DisplayUIRuntime):
            def _write_marker(self, *args, **kwargs):
                raise OSError("simulated marker storage failure")

        with tempfile.TemporaryDirectory(prefix="coffee-ui-invalid-") as directory:
            native = FakeDisplayNative()
            runtime = self.make_runtime(directory, native)
            runtime.start()
            old_frame = json.loads(json.dumps(native.frame))
            old_revision = runtime.status()["active_revision"]
            bad_source = b"def compose(:\n"
            transfer_id, revision = self.transfer(
                runtime, bad_source, "b" * 32)
            preview = runtime.replace_preview(transfer_id, self.RUNTIME, revision)
            self.assertFalse(preview["valid"])
            failed = runtime.replace_commit(transfer_id, self.RUNTIME, revision)
            self.assertFalse(failed["committed"])
            self.assertEqual(runtime.status()["active_revision"], old_revision)
            self.assertEqual(native.frame, old_frame)
            runtime.replace_abort(transfer_id, self.RUNTIME)

            commands_source = (
                "def compose(snapshot, wifi_connected=False, lcc_active=False, "
                "gicar_active=False, firmware_version='test'):\n"
                "    return [['drawString', 'missing clear', 8, 6]]\n").encode()
            transfer_id, revision = self.transfer(
                runtime, commands_source, "b" * 32)
            preview = runtime.replace_preview(transfer_id, self.RUNTIME, revision)
            self.assertFalse(preview["valid"])
            failed = runtime.replace_commit(transfer_id, self.RUNTIME, revision)
            self.assertFalse(failed["committed"])
            self.assertEqual(runtime.status()["active_revision"], old_revision)
            self.assertEqual(native.frame, old_frame)
            runtime.replace_abort(transfer_id, self.RUNTIME)

            failing = self.make_runtime(directory, native, runtime_class=FailingMarkerRuntime)
            good_id, good_revision = self.transfer(failing, self.SOURCE, "c" * 32)
            failed = failing.replace_commit(good_id, self.RUNTIME, good_revision)
            self.assertFalse(failed["committed"])
            self.assertEqual(failing.status()["active_revision"], old_revision)
            self.assertEqual(native.frame, old_frame)

    def test_invalid_persisted_source_stays_for_fallback_until_replacement(self):
        with tempfile.TemporaryDirectory(prefix="coffee-ui-fallback-") as directory:
            runtime = self.make_runtime(directory)
            transfer_id, revision = self.transfer(runtime)
            committed = runtime.replace_commit(transfer_id, self.RUNTIME, revision)
            self.assertTrue(committed["committed"])
            marker_paths = list(Path(directory).glob("state*.json"))
            self.assertEqual(len(marker_paths), 1)
            marker = json.loads(marker_paths[0].read_text())
            invalid_source = b"def compose(:\n"
            (Path(directory) / marker["filename"]).write_bytes(invalid_source)
            marker["sha256"] = hashlib.sha256(invalid_source).hexdigest()
            marker_paths[0].write_text(json.dumps(marker))

            recovered = self.make_runtime(directory, runtime_id="runtime-2")
            status = recovered.status()
            self.assertEqual(status["active_source"], "baseline")
            self.assertTrue(status["saved_override"])
            self.assertEqual(status["load_state"], "pending")
            self.assertIsNone(status["load_error"])
            recovered.start()
            status = recovered.status()
            self.assertEqual(status["active_source"], "baseline")
            self.assertEqual(status["load_state"], "failed")
            self.assertIn("SyntaxError", status["load_error"])
            self.assertEqual(recovered.source("saved")["text"], "def compose(:\n")
            reset = recovered.reset("runtime-2", status["active_revision"])
            self.assertTrue(reset["reset"])
            self.assertEqual(list(Path(directory).glob("source-*.py")), [
                Path(directory) / marker["filename"]])
            after_boot = self.make_runtime(directory, runtime_id="runtime-3")
            after_boot.start()
            self.assertEqual(after_boot.status()["active_source"], "baseline")
            self.assertFalse(after_boot.status()["saved_override"])
            new_id, baseline_revision = self.transfer(
                after_boot, self.SOURCE, "d" * 32)
            replacement = after_boot.replace_commit(
                new_id, "runtime-3", baseline_revision)
            self.assertTrue(replacement["committed"])
            self.assertFalse((Path(directory) / marker["filename"]).exists())
            self.assertTrue((Path(directory) / ("source-%s.py" % new_id)).exists())

    def test_transfer_checks_runtime_revision_hash_and_chunk_boundaries(self):
        with tempfile.TemporaryDirectory(prefix="coffee-ui-bounds-") as directory:
            runtime = self.make_runtime(directory)
            revision = runtime.status()["active_revision"]
            digest = hashlib.sha256(self.SOURCE).hexdigest()
            with self.assertRaisesRegex(Exception, "another runtime"):
                runtime.replace_begin("d" * 32, "other", revision,
                                      len(self.SOURCE), digest)
            with self.assertRaisesRegex(Exception, "active display source changed"):
                runtime.replace_begin("d" * 32, self.RUNTIME, "0" * 64,
                                      len(self.SOURCE), digest)
            with self.assertRaisesRegex(Exception, "1..20480"):
                runtime.replace_begin("d" * 32, self.RUNTIME, revision,
                                      20 * 1024 + 1, digest)
            transfer_id = "d" * 32
            runtime.replace_begin(transfer_id, self.RUNTIME, revision,
                                  len(self.SOURCE), digest)
            with self.assertRaisesRegex(Exception, "acknowledged offset"):
                runtime.replace_write(transfer_id, self.RUNTIME, 1, b"x")
            with self.assertRaisesRegex(Exception, "1..1024"):
                runtime.replace_write(transfer_id, self.RUNTIME, 0, b"x" * 1025)
            runtime.replace_write(transfer_id, self.RUNTIME, 0, self.SOURCE)
            status = runtime.edit_status(transfer_id, self.RUNTIME)
            self.assertEqual(status["received_bytes"], len(self.SOURCE))

    def test_maximum_source_and_chunk_sizes_are_accepted_and_begin_reconciles(self):
        with tempfile.TemporaryDirectory(prefix="coffee-ui-max-source-") as directory:
            runtime = self.make_runtime(directory)
            source = b"#" + b"x" * (20 * 1024 - 1)
            transfer_id = "f" * 32
            revision = runtime.status()["active_revision"]
            digest = hashlib.sha256(source).hexdigest()
            begun = runtime.replace_begin(transfer_id, self.RUNTIME, revision,
                                          len(source), digest)
            self.assertEqual(begun["received_bytes"], 0)
            runtime.replace_write(transfer_id, self.RUNTIME, 0, source[:1024])
            reconciled = runtime.replace_begin(transfer_id, self.RUNTIME, revision,
                                               len(source), digest)
            self.assertEqual(reconciled["received_bytes"], 1024)
            for offset in range(1024, len(source), 1024):
                runtime.replace_write(transfer_id, self.RUNTIME, offset,
                                      source[offset:offset + 1024])
            status = runtime.edit_status(transfer_id, self.RUNTIME)
            self.assertEqual(status["received_bytes"], 20 * 1024)
            self.assertEqual(status["state"], "complete")

    def test_marker_failure_can_retry_same_transfer_without_replacing_source(self):
        class FailOnceMarkerRuntime(DisplayUIRuntime):
            def __init__(self, *args, **kwargs):
                self.fail_next_marker = True
                super().__init__(*args, **kwargs)

            def _write_marker(self, *args, **kwargs):
                if self.fail_next_marker:
                    self.fail_next_marker = False
                    raise OSError("simulated marker interruption")
                return super()._write_marker(*args, **kwargs)

        with tempfile.TemporaryDirectory(prefix="coffee-ui-marker-retry-") as directory:
            native = FakeDisplayNative()
            runtime = self.make_runtime(directory, native,
                                        runtime_class=FailOnceMarkerRuntime)
            runtime.start()
            old_frame = json.loads(json.dumps(native.frame))
            old_revision = runtime.status()["active_revision"]
            transfer_id, revision = self.transfer(runtime, self.SOURCE, "5" * 32)
            source_path = Path(directory) / ("source-%s.py" % transfer_id)
            first = runtime.replace_commit(transfer_id, self.RUNTIME, revision)
            self.assertFalse(first["committed"])
            self.assertEqual(source_path.read_bytes(), self.SOURCE)
            self.assertEqual(runtime.status()["active_revision"], old_revision)
            self.assertEqual(native.frame, old_frame)
            self.assertEqual(list(Path(directory).glob("state*.json")), [])

            retry = runtime.replace_commit(transfer_id, self.RUNTIME, revision)
            self.assertTrue(retry["committed"])
            self.assertEqual(source_path.read_bytes(), self.SOURCE)
            self.assertEqual(runtime.status()["active_revision"],
                             hashlib.sha256(self.SOURCE).hexdigest())
            self.assertEqual(len(list(Path(directory).glob("state*.json"))), 1)

    def test_repeated_edits_keep_only_files_referenced_by_two_markers(self):
        def source_for(label, color):
            return ("def compose(snapshot, wifi_connected=False, lcc_active=False, "
                    "gicar_active=False, firmware_version='test'):\n"
                    "    return [['fillScreen', %d], ['drawString', '%s', 8, 6]]\n" %
                    (color, label)).encode()

        with tempfile.TemporaryDirectory(prefix="coffee-ui-retention-") as directory:
            runtime = self.make_runtime(directory)
            runtime.start()
            committed = []
            for index in range(5):
                transfer_id = "%032x" % (index + 1)
                source = source_for("edit-%d" % index, index + 2)
                transfer_id, revision = self.transfer(runtime, source, transfer_id)
                result = runtime.replace_commit(transfer_id, self.RUNTIME, revision)
                self.assertTrue(result["committed"])
                committed.append(transfer_id)
                marker_filenames = set()
                for marker_index in (0, 1):
                    marker = runtime._marker(marker_index)
                    if marker is not None and marker["state"] == "override":
                        marker_filenames.add(marker["filename"])
                stored_filenames = {path.name for path in Path(directory).glob("source-*.py")}
                self.assertEqual(stored_filenames, marker_filenames)
                self.assertLessEqual(len(stored_filenames), 2)
            self.assertEqual({path.name for path in Path(directory).glob("source-*.py")}, {
                "source-%s.py" % committed[-1], "source-%s.py" % committed[-2]})

    def test_failed_marker_abort_cleanup_preserves_both_selected_sources(self):
        class ToggleMarkerRuntime(DisplayUIRuntime):
            def __init__(self, *args, **kwargs):
                self.fail_next_marker = False
                super().__init__(*args, **kwargs)

            def _write_marker(self, *args, **kwargs):
                if self.fail_next_marker:
                    self.fail_next_marker = False
                    raise OSError("simulated marker interruption")
                return super()._write_marker(*args, **kwargs)

        with tempfile.TemporaryDirectory(prefix="coffee-ui-prune-failed-marker-") as directory:
            runtime = self.make_runtime(directory, runtime_class=ToggleMarkerRuntime)
            first_id, revision = self.transfer(runtime, self.SOURCE, "1" * 32)
            first = runtime.replace_commit(first_id, self.RUNTIME, revision)
            self.assertTrue(first["committed"])
            second_source = self.SOURCE.replace(b"edited", b"second")
            second_id, revision = self.transfer(runtime, second_source, "2" * 32)
            second = runtime.replace_commit(second_id, self.RUNTIME, revision)
            self.assertTrue(second["committed"])
            first_path = Path(directory) / ("source-%s.py" % first_id)
            second_path = Path(directory) / ("source-%s.py" % second_id)
            self.assertTrue(first_path.exists())
            self.assertTrue(second_path.exists())

            third_source = self.SOURCE.replace(b"edited", b"third!")
            third_id, revision = self.transfer(runtime, third_source, "3" * 32)
            runtime.fail_next_marker = True
            failed = runtime.replace_commit(third_id, self.RUNTIME, revision)
            self.assertFalse(failed["committed"])
            third_path = Path(directory) / ("source-%s.py" % third_id)
            self.assertTrue(third_path.exists())

            real_remove = display_ui_runtime_module.os.remove

            def fail_orphan_remove(path):
                if path == str(third_path):
                    raise OSError("simulated cleanup interruption")
                return real_remove(path)

            with mock.patch.object(display_ui_runtime_module.os, "remove",
                                   side_effect=fail_orphan_remove):
                aborted = runtime.replace_abort(third_id, self.RUNTIME)
            self.assertTrue(aborted["aborted"])
            self.assertIn("cleanup interruption", aborted["cleanup_error"])
            self.assertTrue(first_path.exists())
            self.assertTrue(second_path.exists())
            self.assertTrue(third_path.exists())
            for marker_index in (0, 1):
                marker = runtime._marker(marker_index)
                self.assertIn(marker["filename"], (first_path.name, second_path.name))

            retry_id, _retry_revision = self.transfer(runtime, third_source, third_id)
            self.assertEqual(retry_id, third_id)
            aborted_retry = runtime.replace_abort(retry_id, self.RUNTIME)
            self.assertTrue(aborted_retry["aborted"])
            self.assertIsNone(aborted_retry["cleanup_error"])
            self.assertFalse(third_path.exists())
            self.assertTrue(first_path.exists())
            self.assertTrue(second_path.exists())

    def test_reset_cas_is_rechecked_after_candidate_validation(self):
        class PausingNative(FakeDisplayNative):
            def __init__(self):
                super().__init__()
                self.pause_color = None
                self.validation_entered = threading.Event()
                self.validation_release = threading.Event()

            def display_ui_validate(self, commands, geometry_generation=None):
                if self.pause_color is not None and commands[0][1] == self.pause_color:
                    self.validation_entered.set()
                    if not self.validation_release.wait(3):
                        raise AssertionError("candidate validation barrier was not released")
                return super().display_ui_validate(commands, geometry_generation)

        def source_for(label, color):
            return ("def compose(snapshot, wifi_connected=False, lcc_active=False, "
                    "gicar_active=False, firmware_version='test'):\n"
                    "    return [['fillScreen', %d], ['drawString', '%s', 8, 6]]\n" %
                    (color, label)).encode()

        with tempfile.TemporaryDirectory(prefix="coffee-ui-reset-cas-") as directory:
            native = PausingNative()
            runtime = self.make_runtime(directory, native)
            runtime.start()
            old_id, old_base_revision = self.transfer(
                runtime, source_for("old", 2), "3" * 32)
            old_commit = runtime.replace_commit(
                old_id, self.RUNTIME, old_base_revision)
            self.assertTrue(old_commit["committed"])
            old_revision = old_commit["active_revision"]

            new_id, _new_base_revision = self.transfer(
                runtime, source_for("new", 3), "4" * 32)
            new_result = []
            native.pause_color = 3
            writer = threading.Thread(target=lambda: new_result.append(
                runtime.replace_commit(new_id, self.RUNTIME, old_revision)))
            writer.start()
            self.assertTrue(native.validation_entered.wait(1))
            reset = runtime.reset(self.RUNTIME, old_revision)
            self.assertTrue(reset["reset"])
            native.validation_release.set()
            writer.join(timeout=2)

            self.assertFalse(writer.is_alive())
            self.assertEqual(len(new_result), 1)
            self.assertFalse(new_result[0]["committed"])
            self.assertEqual(runtime.status()["active_source"], "baseline")
            self.assertEqual(runtime.status()["active_revision"],
                             runtime.status()["baseline_revision"])
            self.assertFalse((Path(directory) / ("source-%s.py" % new_id)).exists())

    def test_saved_and_candidate_system_exit_are_contained_and_recoverable(self):
        saved_source = b"raise SystemExit('saved stop')\n"
        with tempfile.TemporaryDirectory(prefix="coffee-ui-saved-exit-") as directory:
            writer = self.make_runtime(directory)
            transfer_id = "9" * 32
            filename = "source-%s.py" % transfer_id
            writer._atomic_file(writer._path(filename), saved_source)
            writer._write_marker("override", filename, transfer_id,
                                 hashlib.sha256(saved_source).hexdigest())

            recovered = self.make_runtime(directory, runtime_id="runtime-2")
            initial = recovered.status()
            self.assertEqual(initial["active_source"], "baseline")
            self.assertEqual(initial["load_state"], "pending")
            self.assertIsNone(initial["load_error"])
            recovered_status = recovered.start()
            self.assertEqual(recovered_status["worker_state"], "native")
            failed_load = recovered.status()
            self.assertEqual(failed_load["active_source"], "baseline")
            self.assertEqual(failed_load["load_state"], "failed")
            self.assertIn("SystemExit", failed_load["load_error"])

        throwing_source = (
            "def compose(snapshot, wifi_connected=False, lcc_active=False, "
            "gicar_active=False, firmware_version='test'):\n"
            "    raise SystemExit('candidate stopped')\n").encode()
        with tempfile.TemporaryDirectory(prefix="coffee-ui-candidate-exit-") as directory:
            native = FakeDisplayNative()
            runtime = self.make_runtime(directory, native)
            runtime.start()
            old_frame = json.loads(json.dumps(native.frame))
            old_revision = runtime.status()["active_revision"]
            transfer_id, revision = self.transfer(runtime, throwing_source, "8" * 32)
            preview = runtime.replace_preview(transfer_id, self.RUNTIME, revision)
            self.assertFalse(preview["valid"])
            committed = runtime.replace_commit(transfer_id, self.RUNTIME, revision)
            self.assertFalse(committed["committed"])
            self.assertIn("SystemExit", committed["error"])
            self.assertEqual(runtime.status()["active_revision"], old_revision)
            self.assertEqual(native.frame, old_frame)
            runtime.replace_abort(transfer_id, self.RUNTIME)

            reset = runtime.reset(self.RUNTIME, old_revision)
            self.assertTrue(reset["reset"])

            good_id, good_revision = self.transfer(
                runtime, self.SOURCE, "7" * 32)
            replacement = runtime.replace_commit(
                good_id, self.RUNTIME, good_revision)
            self.assertTrue(replacement["committed"])
            self.assertEqual(native.frame[1][1], "edited")


if __name__ == "__main__":
    unittest.main()
