"""Compile and run the production display-rotation/dimension mapping."""
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
NATIVE = ROOT / "firmware" / "native_transport"
SOURCE = ROOT / "tools" / "native_transport" / "test_display_geometry.cpp"
C_SOURCE = ROOT / "tools" / "native_transport" / "test_display_geometry.c"
ROTATION_STATE_SOURCE = ROOT / "tools" / "native_transport" / \
    "test_display_rotation_state.cpp"
sys.path.insert(0, str(ROOT))
from firmware import display_dimensions
from tools.data_plane_test_source import data_plane_source_for_test


def main():
    assert display_dimensions.DEFAULT_ROTATION == 1
    assert display_dimensions.dimensions_for_rotation(1) == (320, 240)
    compiler = os.environ.get("CXX") or shutil.which("c++") or \
        shutil.which("clang++") or shutil.which("g++")
    if compiler is None:
        raise RuntimeError("a C++ compiler is required for display geometry checks")
    with tempfile.TemporaryDirectory(prefix="coffee-display-geometry-") as directory:
        executable = Path(directory) / "test_display_geometry"
        built = subprocess.run([
            compiler, "-std=c++11", "-Wall", "-Wextra", "-Werror",
            "-I", str(NATIVE), str(SOURCE), "-o", str(executable)],
            text=True, capture_output=True, check=False)
        if built.returncode != 0:
            raise RuntimeError(built.stderr)
        completed = subprocess.run([str(executable)], capture_output=True,
                                   check=False, timeout=5)
        if completed.returncode != 0:
            raise RuntimeError("display geometry witness failed")
        c_compiler = os.environ.get("CC") or shutil.which("cc") or \
            shutil.which("clang") or shutil.which("gcc")
        if c_compiler is None:
            raise RuntimeError("a C compiler is required for the C ABI geometry check")
        c_executable = Path(directory) / "test_display_geometry_c"
        c_built = subprocess.run([c_compiler, "-std=c99", "-Wall", "-Wextra",
            "-Werror", "-I", str(NATIVE), str(C_SOURCE), "-o", str(c_executable)],
            text=True, capture_output=True, check=False)
        if c_built.returncode != 0:
            raise RuntimeError(c_built.stderr)
        c_completed = subprocess.run([str(c_executable)], capture_output=True,
                                     check=False, timeout=5)
        if c_completed.returncode != 0:
            raise RuntimeError("C display geometry witness failed")
        rotation_state_code = data_plane_source_for_test(__file__, 'main')
        for production_call in (
                '#include "display_rotation_state.hpp"',
                "coffee_display_rotation::request(&s_display_rotation_state",
                "coffee_display_rotation::begin_apply(",
                "coffee_display_rotation::complete_apply(",
                "coffee_display_rotation::poll_touch_pause("):
            if production_call not in rotation_state_code:
                raise RuntimeError(
                    "display rotation state witness is not connected to production: " +
                    production_call)
        if "display_rotation_clear_touch_pause" in rotation_state_code:
            raise RuntimeError(
                "unconditional completion could drop a newer rotation request")
        rotation_state_executable = Path(directory) / "test_display_rotation_state"
        rotation_state_built = subprocess.run([
            compiler, "-std=c++11", "-Wall", "-Wextra", "-Werror",
            "-I", str(NATIVE), str(ROTATION_STATE_SOURCE),
            "-o", str(rotation_state_executable)], text=True,
            capture_output=True, check=False)
        if rotation_state_built.returncode != 0:
            raise RuntimeError(rotation_state_built.stdout +
                               rotation_state_built.stderr)
        rotation_state_completed = subprocess.run(
            [str(rotation_state_executable)], capture_output=True,
            text=True, check=False, timeout=5)
        if rotation_state_completed.returncode != 0:
            raise RuntimeError(rotation_state_completed.stdout +
                               rotation_state_completed.stderr)
    print("display rotation geometry and latest-request checks passed")


if __name__ == "__main__":
    main()
