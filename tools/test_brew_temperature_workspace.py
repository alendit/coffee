"""Workspace configuration operations delegate to the shared settings owner."""

import unittest

from firmware.workspace import Workspace, WorkspaceError


class SharedSettingsOwner:
    runtime_id = "runtime-workspace"

    def __init__(self):
        self.calls = []

    def current(self):
        return {"revision": 6, "settings": {"target_temperature_c": 94.0},
                "enabled": False, "steam_enabled": False}

    def update_target_compat(self, temperature_c, wait=False):
        self.calls.append(("target", temperature_c, wait))
        return {"job_id": 11, "state": "queued"}

    def apply_config_request(self, settings, revision, request_id,
                             runtime_id, enabled, steam_enabled=None,
                             preheat_enabled=None):
        self.calls.append(("update", settings, revision, request_id,
                           runtime_id, enabled, steam_enabled,
                           preheat_enabled))
        return {"state": "queued", "config_job_id": 12}

    def request_update(self, settings, revision, request_id, runtime_id,
                       enable_after=None):
        self.calls.append(("enabled", settings, revision, request_id,
                           runtime_id, enable_after))
        return {"state": "completed", "config_job_id": None}

    def job(self, job_id):
        self.calls.append(("job", job_id))
        return {"config_job_id": job_id, "state": "completed"}


class NativeTarget:
    def __init__(self):
        self.calls = []

    def set_target(self, value):
        self.calls.append(value)
        return {"job_id": 99, "state": "queued"}


class BrewTemperatureWorkspaceTests(unittest.TestCase):
    def setUp(self):
        self.workspace = Workspace.__new__(Workspace)
        self.workspace.brew_temperature = SharedSettingsOwner()
        self.workspace.native = NativeTarget()

    def test_current_legacy_target_and_revisioned_updates_share_one_owner(self):
        current = self.workspace.config_get()
        self.assertEqual(current["revision"], 6)
        self.assertEqual(current["minimum_temperature_c"], 0)
        target = self.workspace.config_set_target(96.0)
        self.assertEqual(target["job_id"], 11)
        update = self.workspace.config_update(
            {"steam_target_c": 140.0}, 6, "workspace-save-1",
            "runtime-workspace", True, True, True)
        enabled = self.workspace.config_set_enabled(
            False, 6, "workspace-toggle-1", "runtime-workspace")
        job = self.workspace.config_job(12)
        self.assertEqual(update["config_job_id"], 12)
        self.assertEqual(enabled["state"], "completed")
        self.assertEqual(job["state"], "completed")
        self.assertEqual([call[0] for call in self.workspace.brew_temperature.calls],
                         ["target", "update", "enabled", "job"])
        self.assertTrue(self.workspace.brew_temperature.calls[1][-1])
        self.assertTrue(self.workspace.brew_temperature.calls[1][-2])
        self.assertEqual(self.workspace.native.calls, [],
                         "workspace settings cannot bypass the shared owner")

    def test_target_mutation_fails_closed_when_shared_owner_is_missing(self):
        self.workspace.brew_temperature = None
        with self.assertRaises(WorkspaceError) as raised:
            self.workspace.config_set_target(96.0)
        self.assertEqual(raised.exception.code, "configuration_unavailable")
        self.assertEqual(self.workspace.native.calls, [])


if __name__ == "__main__":
    unittest.main()
