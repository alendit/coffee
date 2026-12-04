"""The app confirms only after all required runtime owners stay healthy."""

import unittest
from unittest.mock import patch
from types import SimpleNamespace

from firmware.ota_health import healthy_for_confirmation
from firmware.workspace import Workspace


class OtaHealthTests(unittest.TestCase):
    def test_running_transport_can_confirm_without_uart_activity(self):
        self.assertTrue(healthy_for_confirmation(
            True,
            {"state": "ready"},
            {"state": "running", "stopped": False},
            {"storage_state": "ready", "storage_error": None},
            True))

    def test_confirmation_rejects_missing_server_worker_transport_or_storage(self):
        healthy = ({"state": "ready"}, {"state": "running", "stopped": False},
                   {"storage_state": "ready", "storage_error": None})
        self.assertFalse(healthy_for_confirmation(False, *healthy, True))
        self.assertFalse(healthy_for_confirmation(True, {"state": "stopped"},
                                                  *healthy[1:], True))
        self.assertFalse(healthy_for_confirmation(True, healthy[0],
                                                  {"state": "fault", "stopped": True},
                                                  healthy[2], True))
        self.assertFalse(healthy_for_confirmation(True, healthy[0], healthy[1],
                                                  {"storage_state": "degraded"}, True))

    def test_disabled_machine_profile_does_not_claim_or_require_uart_running(self):
        self.assertTrue(healthy_for_confirmation(
            True, {"state": "ready"}, {"state": "stopped", "stopped": True},
            {"storage_state": "ready", "storage_error": None}, False))

    def test_real_worker_idle_and_status_contention_can_confirm(self):
        native = SimpleNamespace(**{name: lambda *args: None for name in (
            "job", "log_files", "uart_capture_settings", "flow_debug_capture_settings",
            "request_log_range", "enqueue_command",
            "command_status", "display_capture_request",
            "display_capture_status", "display_capture_read",
            "display_capture_release", "display_ui_wake",
            "recipe_selected", "recipe_page", "recipe_detail",
            "recipe_create", "recipe_revise", "recipe_archive",
            "recipe_select", "shot_job", "shot_page", "shot_detail",
            "pump_strength_status", "pump_strength_override",
            "pump_strength_reset",
            "shot_samples", "shot_scale_events", "shot_health",
            "shot_live_summary",
            "runtime_profile_snapshot")})
        worker = Workspace('health-test', native, lambda: {}, {}, 'revision')
        # Run the actual worker initialization and stop at its first idle wait.
        with patch('firmware.workspace._sleep_ms', side_effect=StopIteration):
            with self.assertRaises(StopIteration):
                worker._worker_main()
        transport = {"state": "running", "stopped": False}
        storage = {"storage_state": "ready", "storage_error": None}
        self.assertTrue(healthy_for_confirmation(
            True, worker.status(), transport, storage, True))
        worker._lock.acquire()
        try:
            status = worker.status()
            self.assertTrue(status['inspection_busy'])
            self.assertTrue(healthy_for_confirmation(
                True, status, transport, storage, True))
            worker._worker_error = 'worker failure'
            self.assertFalse(healthy_for_confirmation(
                True, worker.status(), transport, storage, True))
        finally:
            worker._lock.release()


if __name__ == "__main__":
    unittest.main()
