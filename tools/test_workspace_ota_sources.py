"""Workspace source slices use embedded source, with a development file fallback."""

from pathlib import Path
import tempfile
from types import SimpleNamespace
import unittest
from unittest import mock

from firmware import workspace as workspace_module


class WorkspaceOtaSourceTests(unittest.TestCase):
    def test_source_slices_read_connection_and_transport_from_development_path(self):
        with tempfile.TemporaryDirectory() as temporary:
            controller = Path(temporary) / "controller"
            controller.mkdir(parents=True)
            for name, text in (
                    ("workspace.py", "release workspace source"),
                    ("connection.py", "release connection source"),
                    ("native_transport.py", "release native transport source"),
                    ("display_ui.py", "release display baseline"),
                    ("display_ui_runtime.py", "release display runtime")):
                (controller / name).write_text(text, encoding="utf-8")
            owner_texts = {
                name: "owner source " + name
                for name in workspace_module.workspace_controller_files()
                if name != "workspace_framework.py" and not (controller / name).exists()}
            for name, text in owner_texts.items():
                (controller / name).write_text(text, encoding="utf-8")

            instance = workspace_module.Workspace.__new__(workspace_module.Workspace)
            instance.workspace_id = "controller"
            instance.runtime_id = "runtime"
            instance.profile_revision = "b" * 64
            instance.profile = {}
            instance.native = SimpleNamespace(
                job=lambda job_id: {}, log_files=lambda: [],
                uart_capture_settings=lambda *args: {"enabled": False},
                flow_debug_capture_settings=lambda *args: {"enabled": False},
                request_log_range=lambda *args: {},
                enqueue_command=lambda *args: {},
                command_status=lambda *args: {},
                display_capture_request=lambda *args: {},
                display_capture_status=lambda *args: {},
                display_capture_read=lambda *args: {},
                display_capture_release=lambda *args: {},
                display_ui_wake=lambda *args: {},
                recipe_selected=lambda *args: {},
                recipe_page=lambda *args: {},
                recipe_detail=lambda *args: {},
                recipe_create=lambda *args: {},
                recipe_revise=lambda *args: {},
                recipe_archive=lambda *args: {},
                recipe_select=lambda *args: {},
                pump_strength_status=lambda: {},
                pump_flow_configure=lambda *args: True,
                pump_strength_override=lambda *args: True,
                pump_strength_reset=lambda *args: True,
                shot_job=lambda *args: {},
                shot_page=lambda *args: {},
                shot_detail=lambda *args: {},
                shot_samples=lambda *args: {},
                shot_scale_events=lambda *args: {},
                shot_health=lambda *args: {},
                shot_live_summary=lambda *args: {},
                runtime_profile_snapshot=lambda: {})
            instance.machine_snapshot = lambda: {}
            instance.config_get = lambda: {}
            instance.config_set_target = lambda value: {}
            instance.health_snapshot = lambda: {}

            with mock.patch.object(workspace_module, "__file__",
                                   str(controller / "workspace.py")):
                framework = instance._build_framework()
                connection = framework.source("connection.py", limit=128)
                native = framework.source("native_transport.py", limit=128)
                display = framework.source("display_ui.py", limit=128)
                owners = {name: framework.source(name, limit=128)
                          for name in owner_texts}

            self.assertEqual(connection["text"], "release connection source")
            self.assertEqual(native["text"], "release native transport source")
            self.assertEqual(display["text"], "release display baseline")
            self.assertEqual(connection["offset"], 0)
            self.assertFalse(connection["has_more"])
            for name, text in owner_texts.items():
                self.assertEqual(owners[name]["text"], text)
            self.assertIn("connection_routes_config.py",
                          framework.area("configuration").describe("source_refs"))
            self.assertIn("native_transport_profile.py",
                          framework.area("machine").describe("source_refs"))
            self.assertIn("native_transport_recipes.py",
                          framework.area("recipes").describe("source_refs"))
            self.assertIn("coffee_control_pump_flow.py",
                          framework.area("pump").describe("source_refs"))
            self.assertIn("connection_routes_shots.py",
                          framework.area("shots").describe("source_refs"))

    def test_embedded_source_is_used_without_an_extracted_directory(self):
        with mock.patch.object(workspace_module._release_assets, "available",
                               return_value=True), \
                mock.patch.object(workspace_module._release_assets, "source_bytes",
                                  return_value=b"embedded source") as reader:
            self.assertEqual(workspace_module._source_text(
                "/nonexistent/controller/connection.py"), "embedded source")
        reader.assert_called_once_with("connection.py",
                                        workspace_module.framework_module.MAX_SOURCE_BYTES)


if __name__ == "__main__":
    unittest.main()
