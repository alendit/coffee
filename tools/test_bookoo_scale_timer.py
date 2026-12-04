#!/usr/bin/env python3
"""Compile the production BOOKOO timer owner and run phase/ordering witnesses."""
from pathlib import Path
import shutil
import subprocess
import tempfile


ROOT = Path(__file__).resolve().parents[1]
NATIVE = ROOT / "firmware/native_transport"


def main():
    compiler = shutil.which("cc")
    cxx_compiler = shutil.which("c++") or shutil.which("clang++") or \
        shutil.which("g++")
    if compiler is None:
        raise SystemExit("cc is required for the BOOKOO timer host witness")
    if cxx_compiler is None:
        raise SystemExit("c++ is required for the BOOKOO telemetry composition witness")
    with tempfile.TemporaryDirectory(prefix="coffee-bookoo-timer-") as temp:
        timer_object = Path(temp) / "bookoo_scale_timer.o"
        binary = Path(temp) / "test_bookoo_scale_timer"
        built_owner = subprocess.run([
            compiler, "-std=c11", "-Wall", "-Wextra", "-Werror",
            "-I", str(NATIVE), "-c",
            str(NATIVE / "bookoo_scale_timer.c"), "-o", str(timer_object),
        ], text=True, capture_output=True, check=False, timeout=30)
        if built_owner.returncode != 0:
            raise SystemExit(built_owner.stdout + built_owner.stderr)
        built = subprocess.run([
            compiler, "-std=c11", "-Wall", "-Wextra", "-Werror",
            "-I", str(NATIVE),
            str(ROOT / "tools/test_bookoo_scale_timer.c"),
            str(timer_object), "-o", str(binary),
        ], text=True, capture_output=True, check=False, timeout=30)
        if built.returncode != 0:
            raise SystemExit(built.stdout + built.stderr)
        completed = subprocess.run([str(binary)], text=True,
            capture_output=True, check=False, timeout=10)
        if completed.returncode != 0:
            raise SystemExit(completed.stdout + completed.stderr)
        print(completed.stdout, end="")

        composition = Path(temp) / "test_bookoo_timer_telemetry"
        composed = subprocess.run([
            cxx_compiler, "-std=c++11", "-Wall", "-Wextra", "-Werror",
            "-I", str(NATIVE),
            str(ROOT / "tools/native_transport/test_bookoo_timer_telemetry.cpp"),
            str(NATIVE / "shot_recorder.cpp"),
            str(timer_object), "-o", str(composition),
        ], text=True, capture_output=True, check=False, timeout=30)
        if composed.returncode != 0:
            raise SystemExit(composed.stdout + composed.stderr)
        composition_result = subprocess.run([str(composition)], text=True,
            capture_output=True, check=False, timeout=10)
        if composition_result.returncode != 0:
            raise SystemExit(composition_result.stdout +
                             composition_result.stderr)
        print(composition_result.stdout, end="")


if __name__ == "__main__":
    main()
