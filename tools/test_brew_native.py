"""Focused host witnesses for the native brew PID and runtime lifecycle."""

import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

from tools.native_source import extract_function, read_native_source


ROOT = Path(__file__).resolve().parents[1]
NATIVE = ROOT / "firmware/native_transport"


def build_runtime_witness(executable, harness=None, shared=False):
    compiler = os.environ.get("CC", "cc")
    cxx = os.environ.get("CXX", "c++")
    sources = [NATIVE / name for name in (
        "brew_runtime.c", "brew_pid.c", "temperature_learning.c",
        "transport_core.c", "control_core.c")]
    sources.append(harness or ROOT / "tools/native_transport/test_brew_runtime_cycle.c")
    cpp_sources = [NATIVE / "brew_output_stop_decision.cpp"]
    include_flags = ["-I", str(NATIVE), "-I", str(ROOT / "tools/native_transport")]
    with tempfile.TemporaryDirectory(prefix="coffee-brew-runtime-objects-",
                                     dir=executable.parent) as object_dir:
        objects = []
        for index, source in enumerate(sources):
            output = Path(object_dir) / ("c-%02d.o" % index)
            hooks = (["-Dcoffee_brew_pid_step=test_pid_step",
                      "-Dcoffee_brew_pid_reset=test_pid_reset"]
                     if source.name == "brew_runtime.c" else [])
            subprocess.run([compiler, "-std=c11", "-O2", "-Wall", "-Wextra",
                "-Werror", "-DCOFFEE_BREW_RUNTIME_HOST_TEST=1", *hooks,
                "-fPIC", *include_flags, "-c", str(source), "-o", str(output)],
                check=True, cwd=ROOT, capture_output=True, text=True)
            objects.append(str(output))
        for index, source in enumerate(cpp_sources):
            output = Path(object_dir) / ("cpp-%02d.o" % index)
            subprocess.run([cxx, "-std=c++11", "-O2", "-Wall", "-Wextra",
                "-Werror", "-fPIC", *include_flags, "-c", str(source), "-o", str(output)],
                check=True, cwd=ROOT, capture_output=True, text=True)
            objects.append(str(output))
        subprocess.run([cxx, *(["-shared"] if shared else []),
            *objects, "-lm", "-o", str(executable)],
            check=True, cwd=ROOT, capture_output=True, text=True)


class NativeBrewTests(unittest.TestCase):
    def test_32_bit_brew_stop_bindings_reach_native_command(self):
        compiler = shutil.which("c++") or shutil.which("clang++") or \
            shutil.which("g++")
        self.assertIsNotNone(compiler)
        source = read_native_source("coffee_uart.c")
        binding = extract_function(source, "static mp_uint_t control_integer(", last=True)
        stop = extract_function(source, "static mp_obj_t coffee_uart_brew_weight_stop(", last=True)
        output_stop = extract_function(source, "static mp_obj_t coffee_uart_brew_output_stop(", last=True)
        harness = r'''
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <setjmp.h>
typedef int32_t mp_int_t;
typedef uint32_t mp_uint_t;
typedef void *mp_obj_t;
#define mp_const_true ((mp_obj_t)(uintptr_t)1U)
#define mp_const_false ((mp_obj_t)(uintptr_t)2U)
#define MP_ERROR_TEXT(value) value
static int command_count;
static jmp_buf invalid_value;
static bool expect_invalid;
static uint32_t received_timeout;
typedef struct {
    int kind;
    int owner_id;
    char session_id[24];
    char stop_shot_id[40];
    uint32_t stop_run_generation;
    uint32_t stop_lifecycle_epoch;
    bool stop_enabled;
    int32_t stop_runout_cg, stop_delay_ms, stop_learned_correction_cg;
    uint32_t stop_scale_generation, stop_connection_generation;
    uint32_t stop_target_cg;
} coffee_brew_command_t;
static coffee_brew_command_t received_command;
enum { COFFEE_BREW_CMD_WEIGHT_STOP = 7, COFFEE_BREW_OWNER_ID = 9,
       COFFEE_BREW_CMD_OUTPUT_STOP = 8 };
static void mp_raise_ValueError(const char *message) {
    (void)message;
    if (expect_invalid) longjmp(invalid_value, 1);
    assert(false);
}
static void mp_raise_TypeError(const char *message) {
    (void)message;
    assert(false);
}
typedef struct Integer { mp_int_t value; } Integer;
static mp_int_t mp_obj_get_int(mp_obj_t object) {
    return ((struct Integer *)object)->value;
}
static bool mp_obj_is_true(mp_obj_t object) {
    return object == mp_const_true;
}
static void copy_text_arg(char *destination, size_t size,
                          mp_obj_t object, bool allow_none) {
    (void)object;
    (void)allow_none;
    assert(size > 5);
    memcpy(destination, "test", 5);
}
static mp_obj_t brew_issue_command(coffee_brew_command_t *command,
                                   uint32_t timeout) {
    ++command_count;
    received_command = *command;
    received_timeout = timeout;
    return (mp_obj_t)(uintptr_t)77U;
}
''' + binding + "\n" + stop + "\n" + output_stop + r'''
static mp_obj_t object(Integer *value) {
    return (mp_obj_t)value;
}
int main() {
    Integer run = {244788426}, epoch = {245855155}, timeout = {800};
    mp_obj_t args[5] = {0, 0, object(&run), object(&epoch), object(&timeout)};
    assert(coffee_uart_brew_weight_stop(5, args) ==
           (mp_obj_t)(uintptr_t)77U);
    assert(command_count == 1 && received_timeout == 800);
    assert(received_command.kind == COFFEE_BREW_CMD_WEIGHT_STOP &&
           received_command.owner_id == COFFEE_BREW_OWNER_ID &&
           received_command.stop_run_generation == 244788426U &&
           received_command.stop_lifecycle_epoch == 245855155U);
    Integer runout = {200}, delay = {500}, correction = {0};
    Integer generation = {1}, connection = {2}, target = {4000};
    mp_obj_t settings[11] = {mp_const_true, 0, object(&run), object(&epoch),
        object(&runout), object(&delay), object(&correction), object(&generation),
        object(&connection), object(&target), object(&timeout)};
    const int corrections[] = {-1000, -56, 0, 56, 1000};
    for (unsigned i = 0; i < sizeof(corrections) / sizeof(corrections[0]); ++i) {
        correction.value = corrections[i];
        assert(coffee_uart_brew_output_stop(11, settings) ==
               (mp_obj_t)(uintptr_t)77U);
        assert(received_command.kind == COFFEE_BREW_CMD_OUTPUT_STOP &&
               received_command.stop_enabled &&
               received_command.stop_learned_correction_cg == corrections[i] &&
               received_command.stop_target_cg == 4000 &&
               received_command.stop_run_generation == 244788426U);
    }
    const int invalid_corrections[] = {-1001, 1001};
    expect_invalid = true;
    for (unsigned i = 0; i < 2; ++i) {
        correction.value = invalid_corrections[i];
        if (setjmp(invalid_value) == 0) {
            coffee_uart_brew_output_stop(11, settings);
            assert(false);
        }
    }
    settings[6] = mp_const_true;
    if (setjmp(invalid_value) == 0) {
        coffee_uart_brew_output_stop(11, settings);
        assert(false);
    }
    assert(command_count == 6);
}
'''
        with tempfile.TemporaryDirectory(
                prefix="coffee-brew-stop-binding-32-") as directory:
            root = Path(directory)
            c_source = root / "binding.c"
            executable = root / "binding"
            c_source.write_text(harness, encoding="utf-8")
            c_compiler = shutil.which("cc") or shutil.which("clang")
            self.assertIsNotNone(c_compiler)
            built = subprocess.run([c_compiler, "-std=c11", "-Wall",
                "-Wextra", "-Werror", str(c_source), "-o", str(executable)],
                cwd=ROOT, capture_output=True, text=True)
            self.assertEqual(built.returncode, 0, built.stderr)
            completed = subprocess.run([str(executable)], capture_output=True)
            self.assertEqual(completed.returncode, 0, completed.stderr)

    def test_cpp_runtime_consumer_links_to_real_c_runtime_definition(self):
        c_compiler = os.environ.get("CC", "cc")
        cpp_compiler = shutil.which("c++") or shutil.which("clang++") or \
            shutil.which("g++")
        section_gc = "-Wl,-dead_strip" if sys.platform == "darwin" else \
            "-Wl,--gc-sections"
        self.assertIsNotNone(cpp_compiler)
        with tempfile.TemporaryDirectory(
                prefix="coffee-brew-runtime-link-") as tmp:
            tmp = Path(tmp)
            runtime_object = tmp / "brew_runtime.o"
            caller_source = tmp / "runtime_status.cpp"
            executable = tmp / "runtime_status"
            caller_source.write_text(r'''#include "brew_runtime.h"
int main() {
    coffee_brew_status_t status = {};
    coffee_brew_runtime_status(&status);
    return status.management_busy ? 1 : 0;
}
''', encoding="utf-8")
            compiled = subprocess.run([
                c_compiler, "-std=c11", "-Wall", "-Wextra", "-Werror",
                "-DCOFFEE_BREW_RUNTIME_HOST_TEST=1", "-ffunction-sections",
                "-fdata-sections", "-I", str(NATIVE),
                "-I", str(ROOT / "tools/native_transport"),
                "-c", str(NATIVE / "brew_runtime.c"), "-o",
                str(runtime_object)], cwd=ROOT, capture_output=True, text=True)
            self.assertEqual(compiled.returncode, 0,
                             compiled.stdout + compiled.stderr)
            linked = subprocess.run([
                cpp_compiler, "-std=c++11", "-Wall", "-Wextra", "-Werror",
                "-ffunction-sections", "-fdata-sections", section_gc,
                "-I", str(NATIVE), str(caller_source), str(runtime_object),
                "-o", str(executable)], cwd=ROOT,
                capture_output=True, text=True)
            self.assertEqual(linked.returncode, 0,
                             linked.stdout + linked.stderr)
            completed = subprocess.run([str(executable)], cwd=ROOT,
                                       capture_output=True, text=True)
            self.assertEqual(completed.returncode, 0,
                             completed.stdout + completed.stderr)

    def test_linked_pid_with_serialized_settings(self):
        from firmware.brew_temperature import BrewTemperatureService

        config = BrewTemperatureService._native_config_bytes({
            "target_temperature_c": 94, "kp": 0.2, "ki": 0.07, "kd": 12,
            "e_c": 10, "flow_ml_s": 2})
        with tempfile.TemporaryDirectory(prefix="coffee-brew-pid-") as tmp:
            executable = Path(tmp) / "test_brew_pid"
            subprocess.run([os.environ.get("CC", "cc"), "-std=c11", "-O2",
                "-Wall", "-Wextra", "-Werror", "-pthread", "-I", str(NATIVE),
                str(ROOT / "tools/native_transport/test_brew_pid.c"),
                str(NATIVE / "brew_pid.c"), "-lm", "-o", str(executable)],
                check=True, cwd=ROOT)
            subprocess.run([str(executable)], input=config, check=True, timeout=5)

    def test_command_timeout_does_not_reclaim_task_owned_request(self):
        with tempfile.TemporaryDirectory(prefix="coffee-brew-slot-") as tmp:
            executable = Path(tmp) / "test_brew_command_slot"
            compiler = os.environ.get("CC", "cc")
            subprocess.run([compiler, "-std=c11", "-O2", "-Wall", "-Wextra",
                            "-Werror", "-pthread", "-I", str(NATIVE),
                            str(ROOT / "tools/native_transport/test_brew_command_slot.c"),
                            "-o", str(executable)], check=True, cwd=ROOT,
                           capture_output=True, text=True)
            result = subprocess.run([str(executable)], check=True,
                                    capture_output=True, text=True)
            self.assertIn("PASS timeout retains task ownership", result.stdout)

    def test_native_safety_gates_cover_freshness_phase_and_revocation(self):
        with tempfile.TemporaryDirectory(prefix="coffee-brew-safety-") as tmp:
            executable = Path(tmp) / "test_brew_safety"
            compiler = os.environ.get("CC", "cc")
            subprocess.run([compiler, "-std=c11", "-O2", "-Wall", "-Wextra",
                            "-Werror", "-I", str(NATIVE),
                            str(ROOT / "tools/native_transport/test_brew_safety.c"),
                            "-lm", "-o", str(executable)], check=True,
                           cwd=ROOT, capture_output=True, text=True)
            result = subprocess.run([str(executable)], check=True,
                                    capture_output=True, text=True)
            self.assertIn("PASS freshness, phase, steam", result.stdout)

    def test_steam_pid_has_raw_target_bounded_output_and_antiwindup(self):
        with tempfile.TemporaryDirectory(prefix="coffee-steam-pid-") as tmp:
            executable = Path(tmp) / "test_steam_temperature_pid"
            compiler = os.environ.get("CC", "cc")
            subprocess.run([compiler, "-std=c11", "-O2", "-Wall", "-Wextra",
                "-Werror", "-I", str(NATIVE),
                str(ROOT / "tools/native_transport/test_steam_temperature_pid.c"),
                "-lm", "-o", str(executable)], check=True, cwd=ROOT,
                capture_output=True, text=True)
            result = subprocess.run([str(executable)], check=True,
                                    capture_output=True, text=True)
            self.assertIn("PASS steam PID raw target", result.stdout)

    def test_production_runtime_cycles_with_fake_platform(self):
        with tempfile.TemporaryDirectory(prefix="coffee-brew-runtime-cycle-") as tmp:
            executable = Path(tmp) / "test_brew_runtime_cycle"
            build_runtime_witness(executable)
            result = subprocess.run([str(executable)], check=False, cwd=ROOT,
                                    capture_output=True, text=True)
            self.assertEqual(result.returncode, 0,
                             result.stdout + result.stderr)
            self.assertIn("PASS production brew_runtime", result.stdout)


if __name__ == "__main__":
    unittest.main()
