"""Build and run the bounded pump-strength state and UART protocol witness."""

from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest
from tools.rust_host import rust_link_args


ROOT = Path(__file__).resolve().parents[1]


class PumpStrengthTests(unittest.TestCase):
    def test_flow_settings_admission_is_available_to_c_binding(self):
        # coffee_uart.c admits these settings in C, while the pump owner is C++.
        # Compiling only the C++ owner missed an unavailable C validator.
        source = """#include "pump_strength_status.h"
int main(void) {
    coffee_pump_flow_settings_t settings = {
        .enabled = 1, .delay_ms = 2750,
        .drive_exponent = 1.7822627f,
        .pressure_coefficient_per_bar = .1591696f,
        .delay_learning_rate = .1f,
        .log_flow_observation_noise_sd = .08f,
        .learning_window_shots = 10,
        .max_pressure_mbar = 9000,
        .handoff_pressure_mbar = 4000
    };
    if (!coffee_pump_flow_settings_valid(&settings)) return 1;
    settings.drive_exponent = 11;
    if (coffee_pump_flow_settings_valid(&settings)) return 2;
    settings.drive_exponent = 1.7822627f;
    settings.pressure_coefficient_per_bar = 2.1f;
    if (coffee_pump_flow_settings_valid(&settings)) return 3;
    settings.pressure_coefficient_per_bar = .1591696f;
    settings.handoff_pressure_mbar = 499;
    if (coffee_pump_flow_settings_valid(&settings)) return 4;
    settings.handoff_pressure_mbar = 4000;
    if (coffee_pump_flow_settings_valid(NULL)) return 5;
    coffee_pump_flow_learning_state_t learning = {
        .valid = 1, .delay_ms = 2367, .mean_drive_exponent = 2.4f,
        .mean_pressure_coefficient_per_bar = .14f,
        .covariance_nn = 4.0f, .covariance_kk = .25f
    };
    if (!coffee_pump_flow_learning_state_valid(&learning)) return 6;
    if (coffee_pump_flow_learning_state_valid(NULL)) return 7;
    learning.covariance_nk = 2.0f;
    if (coffee_pump_flow_learning_state_valid(&learning)) return 8;
    learning.covariance_nk = 0;
    learning.delay_log_evidence[10] = NAN;
    return coffee_pump_flow_learning_state_valid(&learning) ? 9 : 0;
}
"""
        with tempfile.TemporaryDirectory(prefix="coffee-pump-c-admission-") as directory:
            binary = Path(directory) / "admission"
            compiled = subprocess.run([
                "cc", "-std=c11", "-Wall", "-Wextra", "-Werror",
                "-I", str(ROOT / "firmware/native_transport"),
                "-x", "c", "-", "-x", "none", *rust_link_args(), "-o", str(binary)],
                input=source, text=True, capture_output=True)
            self.assertEqual(compiled.returncode, 0, compiled.stdout + compiled.stderr)
            subprocess.run([str(binary)], check=True)

    def test_task_runs_through_interface_changes_calibration_and_recovery(self):
        from tools.check_rust_parity import build_dimmer
        with tempfile.TemporaryDirectory(prefix="coffee-dimmer-") as directory:
            task = Path(directory) / "dimmer"
            build_dimmer(task, ROOT, rust_link_args()[0])
            for args in ([], ["lifetime"]):
                subprocess.run([task, *args], check=True, stdout=subprocess.DEVNULL, timeout=30)

    def test_native_override_fences_and_recipe_handoff(self):
        compiler = shutil.which("c++") or shutil.which("g++") or \
            shutil.which("clang++")
        self.assertIsNotNone(compiler)
        with tempfile.TemporaryDirectory(prefix="coffee-pump-strength-") as directory:
            binary = Path(directory) / "pump-strength-test"
            compile_result = subprocess.run([
                compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror",
                "-I", str(ROOT / "firmware" / "native_transport"),
                str(ROOT / "tools" / "native_transport" /
                    "test_pump_strength.cpp"), *rust_link_args(), "-o", str(binary),
            ], cwd=ROOT, text=True, capture_output=True, timeout=120)
            self.assertEqual(compile_result.returncode, 0,
                             compile_result.stdout + compile_result.stderr)
            result = subprocess.run([str(binary)], cwd=ROOT, text=True,
                                    capture_output=True, timeout=30)
            self.assertEqual(result.returncode, 0,
                             result.stdout + result.stderr)


if __name__ == "__main__":
    unittest.main()
