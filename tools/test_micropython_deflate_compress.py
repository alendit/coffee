"""Prove the owned source compile definition enables DeflateIO writes."""

import json
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
NATIVE_CMAKE = ROOT / "firmware/native_transport/micropython.cmake"
BUILD_SCRIPT = ROOT / "tools/build-firmware.sh"
DEFINITION = re.compile(
    r'(?ms)^set_source_files_properties\(\s*'
    r'"\$\{MICROPY_DIR\}/extmod/moddeflate\.c"\s*'
    r'PROPERTIES COMPILE_DEFINITIONS '
    r'"MICROPY_PY_DEFLATE_COMPRESS=1"\s*\)')


class MicroPythonDeflateCompileTests(unittest.TestCase):
    def test_owned_cmake_definition_reaches_only_moddeflate_compile(self):
        cmake_source = NATIVE_CMAKE.read_text(encoding="utf-8")
        match = DEFINITION.search(cmake_source)
        self.assertIsNotNone(match, "owned CMake definition must target moddeflate.c")
        self.assertIn("MicroPython extmod/moddeflate.c is required", cmake_source)

        build_script = BUILD_SCRIPT.read_text(encoding="utf-8")
        self.assertIn('firmware/native_transport/micropython.cmake', build_script)
        self.assertIn('USER_C_MODULES', build_script)

        cmake = shutil.which("cmake")
        self.assertIsNotNone(cmake)
        with tempfile.TemporaryDirectory(
                prefix="coffee-micropython-deflate-cmake-",
                dir="/private/tmp") as temporary:
            root = Path(temporary)
            micropython_dir = root / "micropython"
            extmod = micropython_dir / "extmod"
            extmod.mkdir(parents=True)
            source = extmod / "moddeflate.c"
            source_text = (
                "#if !defined(MICROPY_PY_DEFLATE_COMPRESS) || "
                "MICROPY_PY_DEFLATE_COMPRESS != 1\n"
                "#error DeflateIO compression writer is disabled\n"
                "#endif\nint main(void) { return 0; }\n"
            )
            source.write_text(source_text, encoding="utf-8")
            (extmod / "moddeflate_negative.c").write_text(
                source_text, encoding="utf-8")
            cmake_lists = (
                "cmake_minimum_required(VERSION 3.16)\n"
                "project(coffee_deflate_compile_probe C)\n"
                "set(CMAKE_EXPORT_COMPILE_COMMANDS ON)\n"
                "set(MICROPY_DIR \"${CMAKE_CURRENT_SOURCE_DIR}/micropython\")\n"
                "add_executable(moddeflate_negative \"${MICROPY_DIR}/extmod/moddeflate_negative.c\")\n"
                + match.group(0) + "\n"
                "add_executable(moddeflate_probe \"${MICROPY_DIR}/extmod/moddeflate.c\")\n")
            (root / "CMakeLists.txt").write_text(cmake_lists, encoding="utf-8")

            build = root / "build"
            configured = subprocess.run(
                [cmake, "-S", str(root), "-B", str(build)],
                capture_output=True, text=True, timeout=30)
            self.assertEqual(configured.returncode, 0,
                             configured.stdout + configured.stderr)
            negative = subprocess.run(
                [cmake, "--build", str(build), "--target", "moddeflate_negative"],
                capture_output=True, text=True, timeout=30)
            self.assertNotEqual(negative.returncode, 0,
                                "negative control must fail without the source flag")
            self.assertIn("DeflateIO compression writer is disabled",
                          negative.stdout + negative.stderr)

            enabled = subprocess.run(
                [cmake, "--build", str(build), "--target", "moddeflate_probe"],
                capture_output=True, text=True, timeout=30)
            self.assertEqual(enabled.returncode, 0,
                             enabled.stdout + enabled.stderr)
            compile_commands = json.loads(
                (build / "compile_commands.json").read_text(encoding="utf-8"))
            moddeflate_command = next(
                item["command"] for item in compile_commands
                if item["file"] == str(source))
            self.assertIn("-DMICROPY_PY_DEFLATE_COMPRESS=1",
                          moddeflate_command)


if __name__ == "__main__":
    unittest.main()
