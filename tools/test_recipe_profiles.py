"""Recorded source profile through admission and the production pump decision."""
import json
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile
import unittest
from tools.rust_host import rust_link_args

from firmware.recipe_profiles import (PROGRAM_V1_SIZE, PROGRAM_VERSION,
                                      compile_definition, prepare_profile,
                                      staged_plan_pages)

ROOT = Path(__file__).resolve().parents[1]
NATIVE = ROOT / "firmware/native_transport"


def browser_imports():
    node = shutil.which("node")
    if node is None:
        raise RuntimeError("Node is required for the production browser import witness")
    script = '''
        import fs from "node:fs";
        const source = fs.readFileSync("web/app-source/recipe-import.js", "utf8");
        const {importRecipe} = await import("data:text/javascript;base64," +
            Buffer.from(source).toString("base64"));
        const results = process.argv.slice(1).map(filename =>
            importRecipe(fs.readFileSync(filename, "utf8"), filename));
        process.stdout.write(JSON.stringify(results));
    '''
    names = ("gaggiuino-blooming", "gaggimate-gagne", "decent-gentle")
    paths = [ROOT / "tools/fixtures/recipe_profiles" / (name + ".json") for name in names]
    result = subprocess.run([node, "--input-type=module", "-e", script, *map(str, paths)],
                            cwd=ROOT, check=True, capture_output=True, text=True)
    return json.loads(result.stdout)


def time_scope_definition():
    return {"version": 1, "finish": [], "stages": [
        {"name": "Early time", "pump": {"target": "time", "output_g": 12,
            "duration_s": 6}, "exits": [{"axis": "stage_time", "op": "gte",
                "value": 2, "action": "advance"}]},
        {"name": "Excluded", "pump": {"target": "off", "end": 0},
            "exits": [{"axis": "stage_time", "op": "gte", "value": 5,
                "action": "advance"}]},
        {"name": "Selected drive", "pump": {"target": "drive", "end": 55},
            "exits": [{"axis": "stage_time", "op": "gte", "value": 3,
                "action": "advance"}]},
        {"name": "Counted time", "pump": {"target": "time", "output_g": 12,
            "duration_s": 12, "count_time_from": [0, 2]}, "exits": []},
    ]}


def pressure_ramp_definition():
    stages = []
    for name, target in (("Ramp up", 9), ("Ramp down", 3)):
        stages.append({"name": name, "pump": {"target": "pressure",
            "start": {"source": "actual"}, "end": target,
            "curve": "linear", "axis": "stage_time", "span": 10},
            "exits": [{"axis": "stage_time", "op": "gte", "value": 10,
                       "action": "advance"}]})
    stages.append({"name": "Rest", "pump": {"target": "off", "end": 0}, "exits": []})
    return {"version": 1, "finish": [], "stages": stages}


class RecipeProfilesTests(unittest.TestCase):
    def test_genuine_browser_imports_use_the_native_brew_pump_cycle(self):
        cc = shutil.which("c++") or shutil.which("clang++")
        self.assertIsNotNone(cc)
        with tempfile.TemporaryDirectory(prefix="coffee-recipe-profile-") as directory:
            programs = []
            for index, recipe in enumerate(browser_imports()):
                profile = recipe["profile"]
                self.assertEqual(prepare_profile(profile), (2, b""))
                for adaptation in profile["adaptations"]:
                    adaptation["accepted"] = True
                kind, packed = prepare_profile(profile)
                self.assertEqual(kind, 1, profile["draft_reasons"])
                program = Path(directory) / ("%d.bin" % index)
                program.write_bytes(packed)
                programs.append(str(program))
            time_definition = {"version": 1, "finish": [], "stages": [{
                "name": "Time priority", "pump": {"target": "time",
                    "output_g": 12.0, "duration_s": 4.0}, "exits": []}]}
            kind, packed = prepare_profile({"definition": time_definition})
            self.assertEqual(kind, 1)
            self.assertEqual(len(packed), 2788)
            self.assertEqual(struct.unpack_from("<I", packed)[0], PROGRAM_VERSION)
            plan_rows = [row for _, rows in staged_plan_pages(time_definition, 93.0)
                         for row in rows]
            self.assertIn(("Target", "Cup 12 g by 4 s"), plan_rows)
            program = Path(directory) / "time.bin"
            program.write_bytes(packed)
            programs.append(str(program))
            scope_kind, scope_packed = prepare_profile({
                "definition": time_scope_definition()})
            self.assertEqual(scope_kind, 1)
            scope_program = Path(directory) / "time-scope.bin"
            scope_program.write_bytes(scope_packed)
            programs.append(str(scope_program))
            pressure_program = Path(directory) / "pressure-ramps.bin"
            pressure_program.write_bytes(compile_definition(pressure_ramp_definition()))
            programs.append(str(pressure_program))
            binary = Path(directory) / "native-profile"
            built = subprocess.run([cc, "-std=c++11", "-Wall", "-Wextra", "-Werror",
                "-I", str(NATIVE), str(ROOT / "tools/native_transport/test_recipe_profiles.cpp"),
                str(NATIVE / "brew_pump_decision.cpp"), *rust_link_args(), "-o", str(binary)],
                capture_output=True, text=True)
            self.assertEqual(built.returncode, 0, built.stderr)
            outcome = subprocess.run([str(binary), *programs],
                                     capture_output=True, text=True)
            self.assertEqual(outcome.returncode, 0, outcome.stderr)

    def test_time_target_requires_positive_output_and_duration(self):
        definition = {"version": 1, "finish": [], "stages": [{
            "name": "Time priority", "pump": {"target": "time",
                "output_g": 12.0, "duration_s": 4.0}, "exits": []}]}
        for field in ("output_g", "duration_s"):
            invalid = {**definition, "stages": [dict(definition["stages"][0], pump={
                **definition["stages"][0]["pump"], field: 0})]}
            with self.assertRaisesRegex(ValueError, "Stage 1: Invalid recipe profile quantity"):
                compile_definition(invalid)

    def test_time_count_scope_uses_unique_preceding_stage_indices(self):
        definition = time_scope_definition()
        packed = compile_definition(definition)
        self.assertEqual(len(packed), 2788)
        self.assertEqual(PROGRAM_V1_SIZE, 2756)
        self.assertEqual(struct.unpack_from("<16H", packed, PROGRAM_V1_SIZE),
                         (0, 0, 0, 5) + (0,) * 12)
        rows = [row for _, page in staged_plan_pages(definition, 93.0) for row in page]
        self.assertIn(("Count time", "1 Early time"), rows)
        self.assertIn(("Count time", "3 Selected drive"), rows)

        time_pump = definition["stages"][3]["pump"]
        for references in ([3], [4], [-1], [0, 0], [True], ["0"], None):
            invalid = {**definition, "stages": [*definition["stages"]]}
            invalid["stages"][3] = {**definition["stages"][3],
                "pump": {**time_pump, "count_time_from": references}}
            with self.assertRaisesRegex(ValueError, "Stage 4: Invalid count-time stage references"):
                compile_definition(invalid)

        invalid = {**definition, "stages": [*definition["stages"]]}
        invalid["stages"][2] = {**definition["stages"][2],
            "pump": {"target": "drive", "end": 55, "count_time_from": [0]}}
        with self.assertRaisesRegex(ValueError, "Stage 3: Unexpected recipe profile fields"):
            compile_definition(invalid)

    def test_pump_off_stage_can_be_counted_by_a_later_time_stage(self):
        definition = {"version": 1, "finish": [], "stages": [
            {"name": "Pump off", "pump": {"target": "off", "end": 0}, "exits": []},
            {"name": "Time", "pump": {"target": "time", "output_g": 12,
                "duration_s": 4, "count_time_from": [0]}, "exits": []},
        ]}
        packed = compile_definition(definition)
        self.assertEqual(struct.unpack_from("<16H", packed, PROGRAM_V1_SIZE)[1], 1)

    def test_unaccepted_mapping_has_no_executable_program(self):
        definition = browser_imports()[0]["profile"]["definition"]
        profile = {"definition": definition, "draft_reasons": [],
                   "adaptations": [{"message": "Use estimated inlet water", "accepted": False}]}
        self.assertEqual(prepare_profile(profile), (2, b""))
        profile["adaptations"][0]["accepted"] = True
        self.assertEqual(prepare_profile(profile), (1, compile_definition(definition)))

        definition["stages"][0]["pump"].update(curve="linear",
            start={"source": "previous_command"}, axis="stage_time", span=2)
        with self.assertRaisesRegex(ValueError, "Stage 1: Previous command"):
            prepare_profile(profile)
