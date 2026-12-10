"""Public workspace script through the production compiler and native executor."""

import json
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest
from unittest import mock

from firmware.native_transport import NativeTransport
from firmware.workspace import Workspace
from firmware import workspace as workspace_module


ROOT = Path(__file__).resolve().parents[1]
NATIVE = ROOT / "firmware/native_transport"


class CapturingProfileDriver:
    def __init__(self):
        self.saved = None

    def recipe_profile_save(self, *args):
        self.saved = args
        return 731


class NativeWorkspaceView:
    def __init__(self, transport):
        self.transport = transport

    def __getattr__(self, name):
        if name == "recipe_profile_save":
            return self.transport.recipe_profile_save
        return lambda *args, **kwargs: {}


class WorkspaceRecipePilotTests(unittest.TestCase):
    def test_public_script_save_runs_pressure_bloom_and_native_stop(self):
        compiler = shutil.which("c++") or shutil.which("clang++")
        self.assertIsNotNone(compiler)
        driver = CapturingProfileDriver()
        transport = NativeTransport({}, "a" * 64, "script-pilot", driver)
        workspace = Workspace(
            "script-pilot", NativeWorkspaceView(transport), lambda: {}, {},
            "a" * 64)
        recipes = workspace.framework.area("recipes")
        operation = recipes.describe("profile_save")
        self.assertEqual(operation["name"], "profile_save")
        self.assertEqual(recipes.profile_save.__self__, transport)
        self.assertTrue(any("def pressure_bloom" in example
                            for example in recipes.describe("examples")))
        self.assertIn("workspace_recipes.py", recipes.describe("source_refs"))
        self.assertIn("recipe_profiles.py", recipes.describe("source_refs"))

        code = '''
def pressure_bloom(pressure_bar=3.0, bloom_s=4.0):
    return {
        "origin": "workspace-script",
        "definition": {
            "version": 1,
            "finish": [],
            "stages": [
                {"name": "Pressure acquisition",
                 "pump": {"target": "pressure", "end": pressure_bar},
                 "exits": [{"axis": "pressure", "op": "gte",
                            "value": pressure_bar, "action": "advance"}]},
                {"name": "Bloom", "pump": {"target": "off", "end": 0},
                 "exits": [{"axis": "stage_time", "op": "gte",
                            "value": bloom_s, "action": "advance"}]},
                {"name": "Extraction", "pump": {"target": "drive", "end": 55},
                 "exits": [{"axis": "stage_time", "op": "gte",
                            "value": 20, "action": "finish"}]},
            ],
        },
    }

recipes = workspace.area("recipes")
save_job = recipes.profile_save(
    "pressure-bloom", 0, "Pressure bloom", 18, 36, 25, 94,
    pressure_bloom())
print(save_job["job_id"])
'''
        workspace._worker_started = True
        submitted = workspace.submit(
            "pressure-bloom-script:1", code,
            expected_runtime="script-pilot")
        self.assertEqual(submitted["state"], "queued")
        with mock.patch.object(workspace_module, "_sleep_ms",
                               side_effect=StopIteration):
            with self.assertRaises(StopIteration):
                workspace._worker_main()
        receipt = workspace.job(submitted["job_id"])
        self.assertEqual(receipt["state"], "completed")
        self.assertEqual(receipt["result"]["status"], "ok")
        self.assertEqual(receipt["result"]["output"], "731\n")
        self.assertIsNotNone(driver.saved)
        self.assertEqual(driver.saved[:8], (
            "pressure-bloom", 0, "Pressure bloom", 18.0, 36.0, 25.0,
            94.0, 1))
        packed_program = driver.saved[8]
        self.assertEqual(len(packed_program), 2756)
        self.assertEqual(json.loads(driver.saved[9])[
            "definition"]["stages"][1]["name"], "Bloom")

        with tempfile.TemporaryDirectory(prefix="coffee-script-pilot-") as temp:
            binary = Path(temp) / "native-profile-pilot"
            program_path = Path(temp) / "pressure-bloom.bin"
            program_path.write_bytes(packed_program)
            built = subprocess.run([
                compiler, "-std=c++11", "-Wall", "-Wextra", "-Werror",
                "-I", str(NATIVE),
                str(ROOT / "tools/native_transport/test_recipe_profiles.cpp"),
                str(NATIVE / "brew_pump_decision.cpp"), "-lm", "-o",
                str(binary)], capture_output=True, text=True)
            self.assertEqual(built.returncode, 0, built.stderr)
            outcome = subprocess.run(
                [str(binary), "--script-pilot", str(program_path)],
                capture_output=True, text=True)
            self.assertEqual(outcome.returncode, 0, outcome.stderr)


if __name__ == "__main__":
    unittest.main()
