"""Host witness for the production ADS1110 conversion/state-machine code."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile


ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
from tools.rust_host import rust_link_args


NATIVE = ROOT / "firmware" / "native_transport"
TEST = ROOT / "tools" / "native_transport" / "test_pressure_sensor.cpp"


def main():
    with tempfile.TemporaryDirectory(prefix="coffee-pressure-test-") as directory:
        executable = Path(directory) / "test_pressure_sensor"
        cxx_compiler = os.environ.get("CXX", "c++")
        subprocess.run([
            cxx_compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror",
            "-I", str(NATIVE), str(TEST), *rust_link_args(), "-o", str(executable),
        ], check=True)
        subprocess.run([str(executable)], check=True)


if __name__ == "__main__":
    main()
