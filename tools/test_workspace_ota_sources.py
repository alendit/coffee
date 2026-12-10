"""Workspace source slices use embedded source, with a development file fallback."""

from pathlib import Path
import tempfile
from types import SimpleNamespace
import unittest
from unittest import mock

from firmware import workspace as workspace_module
from firmware.workspace_framework import MAX_SOURCE_SLICE


ROOT = Path(__file__).resolve().parents[1]


class SourceNative:
    def __getattr__(self, _name):
        return lambda *args, **kwargs: {}


class WorkspaceOtaSourceTests(unittest.TestCase):
    def workspace(self):
        instance = workspace_module.Workspace.__new__(
            workspace_module.Workspace)
        instance.workspace_id = "controller"
        instance.runtime_id = "runtime-source-check"
        instance.profile_revision = "c" * 64
        instance.profile = {}
        instance.native = SourceNative()
        instance.display_ui = None
        instance.control_service = None
        instance.machine_data = None
        instance.brew_temperature = None
        instance.brew_temperature_ui = None
        instance.scale_service = None
        instance.preferences = None
        return instance

    def test_published_area_sources_are_registered_and_bounded(self):
        instance = self.workspace()
        with mock.patch.object(workspace_module._release_assets, "available",
                               return_value=False):
            framework = instance._build_framework()
            registered = set(framework.describe("source_refs"))
            advertised = set()
            for area in framework.areas():
                advertised.update(framework.area(area["id"]).describe(
                    "source_refs"))

            self.assertTrue(advertised.issubset(registered))
            self.assertEqual(framework.describe("identity"), {
                "workspace_id": "controller",
                "runtime_id": "runtime-source-check",
                "source_revision": "c" * 64})

            for reference in registered:
                decoded = (ROOT / "firmware" / reference).read_text()
                offset = 0
                pieces = []
                while True:
                    page = framework.source(reference, offset,
                                            MAX_SOURCE_SLICE)
                    pieces.append(page["text"])
                    self.assertEqual(page["offset"], offset)
                    self.assertLessEqual(len(page["text"]), MAX_SOURCE_SLICE)
                    if not page["has_more"]:
                        break
                    self.assertGreater(page["next_offset"], offset)
                    offset = page["next_offset"]
                self.assertEqual("".join(pieces), decoded, reference)

    def test_source_slices_read_connection_and_transport_from_development_path(self):
        with tempfile.TemporaryDirectory() as temporary:
            controller = Path(temporary) / "controller"
            controller.mkdir(parents=True)
            for name, text in (
                    ("connection.py", "development connection source"),
                    ("native_transport.py", "release native transport source"),
                    ("display_ui.py", "release display source")):
                (controller / name).write_text(text, encoding="utf-8")
            instance = self.workspace()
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

            self.assertEqual(connection["text"], "development connection source")
            self.assertEqual(native["text"], "release native transport source")
            self.assertEqual(display["text"], "release display source")
            self.assertEqual(connection["offset"], 0)
            self.assertFalse(connection["has_more"])

    def test_workspace_area_reads_source_embedded_in_release(self):
        instance = self.workspace()
        with mock.patch.object(workspace_module._release_assets, "available",
                               return_value=True), \
                mock.patch.object(workspace_module._release_assets, "source_bytes",
                                  return_value=b"embedded source") as reader:
            framework = instance._build_framework()
            page = framework.source("connection.py")
        self.assertEqual(page["text"], "embedded source")
        self.assertEqual(page["source_ref"], "connection.py")
        reader.assert_called_once()
        self.assertEqual(reader.call_args.args[0], "connection.py")


if __name__ == "__main__":
    unittest.main()
