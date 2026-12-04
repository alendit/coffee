import json
import shlex
import tempfile
import unittest
from pathlib import Path

from tools.build_release_bundle import build_optimization_evidence


class BuildOptimizationProfileTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.root = Path(self.temp.name)
        self.project = self.root / "project"
        self.workspace = self.root / "workspace"
        self.uiflow = self.workspace / "uiflow"
        self.m5stack = self.uiflow / "m5stack"
        self.build = self.m5stack / "build"
        for relative in (
                "tools/build-firmware.sh",
                "tools/build_release_bundle.py",
                "firmware/native_transport/peripheral-size-fit.patch"):
            path = self.project / relative
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text("recipe\n", encoding="utf-8")
        self.build.mkdir(parents=True)
        (self.build / "sdkconfig").write_text(
            "CONFIG_COMPILER_OPTIMIZATION_PERF=y\n", encoding="utf-8")
        self.response_file = self.build / "common-flags.rsp"
        self.response_file.write_text("-O2 -O3\n", encoding="utf-8")
        self.commands = []
        for component, relative in (
                ("esp-dl", "m5stack/components/esp_dl/esp-dl"),
                ("esp32-camera", "m5stack/components/esp32-camera"),
                ("espressif__esp_jpeg",
                 "m5stack/managed_components/espressif__esp_jpeg"),
                ("human_face_detect",
                 "m5stack/components/esp_dl/models/human_face_detect"),
                ("pedestrian_detect",
                 "m5stack/components/esp_dl/models/pedestrian_detect"),
                ("human_face_recognition",
                 "m5stack/components/esp_dl/models/human_face_recognition"),
                ("espressif__quirc",
                 "m5stack/managed_components/espressif__quirc"),
                ("audio_pipeline", "esp-adf/components/audio_pipeline"),
                ("espressif__esp_codec_dev",
                 "m5stack/managed_components/espressif__esp_codec_dev"),
                ("esp-adf-libs", "esp-adf/components/esp-adf-libs")):
            self._add_source(relative, component.replace("-", "_") + ".c")
        self._add_source("m5stack/cmodules/coffee_uart", "coffee_uart.c")
        self._write_commands()

    def tearDown(self):
        self.temp.cleanup()

    def _add_source(self, relative, name, final_flag="-Os"):
        source = self.uiflow / relative / name
        source.parent.mkdir(parents=True, exist_ok=True)
        source.write_text("/* fixture */\n", encoding="utf-8")
        command = ["xtensa-esp32s3-elf-gcc", "@" + str(self.response_file),
                   final_flag, "-c", str(source)]
        self.commands.append({
            "directory": str(self.build),
            "file": str(source),
            "command": shlex.join(command),
        })

    def _write_commands(self):
        (self.build / "compile_commands.json").write_text(
            json.dumps(self.commands), encoding="utf-8")

    def _evidence(self):
        return build_optimization_evidence(
            self.project, self.workspace, self.build, "revision-123")

    def test_records_local_flags_and_preserved_native_module_flags(self):
        evidence = self._evidence()
        self.assertEqual(evidence["profile"], "cores3-peripheral-size-fit-v2")
        components = evidence["compile_command_evidence"]["peripheral_components"]
        self.assertEqual([row["component"] for row in components], [
            "esp-dl", "esp32-camera", "espressif__esp_jpeg",
            "human_face_detect", "pedestrian_detect", "human_face_recognition",
            "espressif__quirc", "audio_pipeline", "espressif__esp_codec_dev",
            "esp-adf-libs"])
        self.assertTrue(all(row["effective_final_optimization_flag"] == "-Os"
                            for row in components))
        self.assertEqual(components[0]["optimization_flag_sequences"],
                         [["-O2", "-O3", "-Os"]])
        native = evidence["compile_command_evidence"]["coffee_native_cmodules"]
        self.assertEqual(native["effective_final_optimization_flag"], "-Os")
        self.assertEqual(native["unique_sources"], 1)
        self.assertTrue(evidence["global_optimization"]["verified"])

    def test_rejects_missing_required_component(self):
        self.commands = [row for row in self.commands
                         if "espressif__esp_jpeg" not in row["file"]]
        self._write_commands()
        with self.assertRaisesRegex(ValueError, "no sources for espressif__esp_jpeg"):
            self._evidence()

    def test_rejects_component_without_final_os_flag(self):
        for row in self.commands:
            if "components/esp32-camera/" in row["file"]:
                row["command"] = row["command"].replace(" -Os ", " -O2 ")
        self._write_commands()
        with self.assertRaisesRegex(ValueError, "esp32-camera does not end"):
            self._evidence()

    def test_rejects_missing_adf_source_component(self):
        self.commands = [row for row in self.commands
                         if "esp-adf/components/esp-adf-libs/" not in row["file"]]
        self._write_commands()
        with self.assertRaisesRegex(ValueError, "no sources for esp-adf-libs"):
            self._evidence()

    def test_rejects_adf_sources_without_final_os_flag(self):
        for row in self.commands:
            if "esp-adf/components/esp-adf-libs/" in row["file"]:
                row["command"] = row["command"].replace(" -Os ", " -O2 ")
        self._write_commands()
        with self.assertRaisesRegex(ValueError, "esp-adf-libs does not end"):
            self._evidence()


if __name__ == "__main__":
    unittest.main()
