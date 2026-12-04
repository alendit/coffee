"""Focused host witnesses for the native brew plugin ABI and lifecycle."""

import ctypes
from contextlib import redirect_stderr, redirect_stdout
import hashlib
import io
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import types
import unittest
from tools.native_source import read_native_source
from unittest import mock

from tools import build_brew_algorithm, build_release_bundle, update_brew_algorithm


ROOT = Path(__file__).resolve().parents[1]
NATIVE = ROOT / "firmware/native_transport"
if str(ROOT / "firmware") not in sys.path:
    sys.path.insert(0, str(ROOT / "firmware"))
import brew_temperature


class Config(ctypes.Structure):
    _fields_ = [("abi_version", ctypes.c_uint32), ("struct_bytes", ctypes.c_uint32)] + [
        (name, ctypes.c_float) for name in (
            "target_temperature_c", "kp", "ki", "kd", "e_c", "flow_ml_s")]


class Input(ctypes.Structure):
    _fields_ = [("sample_rx_us", ctypes.c_uint64),
                ("sensor_temperature_c", ctypes.c_float),
                ("external_feedforward_demand", ctypes.c_float),
                ("idle_duty", ctypes.c_float),
                ("previous_total_demand", ctypes.c_float),
                ("previous_applied_duty", ctypes.c_float),
                ("extraction_active", ctypes.c_uint8),
                ("previous_applied_valid", ctypes.c_uint8),
                ("reserved", ctypes.c_uint8 * 2)]

    def __init__(self, sample_rx_us, sensor_temperature_c,
                 extraction_active, reserved):
        super().__init__(sample_rx_us, sensor_temperature_c, 0.0, 0.038938,
                         0.0, 0.0, extraction_active, 0,
                         (ctypes.c_uint8 * 2)(0, 0))


class Output(ctypes.Structure):
    _fields_ = [(name, ctypes.c_float) for name in (
        "pid_demand", "feedforward_demand", "total_demand",
        "estimated_flow_ml_s")]


def compile_command(source, output, *extra):
    compiler = os.environ.get("CC", "cc")
    result = subprocess.run([compiler, "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
                    "-fPIC", *extra, "-I", str(NATIVE), str(source),
                    "-shared", "-o", str(output)], check=False,
                   cwd=ROOT, capture_output=True, text=True)
    if result.returncode != 0:
        raise AssertionError(result.stderr)


def build_runtime_witness(executable, harness=None, shared=False):
    compiler = os.environ.get("CC", "cc")
    cxx = os.environ.get("CXX", "c++")
    sources = [NATIVE / name for name in (
        "brew_runtime.c", "brew_module.c", "native_module_loader.c",
        "release_asset.c", "temperature_learning.c", "transport_core.c",
        "control_core.c", "brew_elf_check.c",
        "brew_pid_plugin/pid_plugin.c")]
    sources += [ROOT / "tools/native_transport/elf_loader_stub" / name
                for name in ("sdk.c", "empty_image.c")]
    sources.append(harness or ROOT / "tools/native_transport/test_brew_runtime_cycle.c")
    cpp_sources = [NATIVE / "brew_output_stop_decision.cpp"]
    include_flags = ["-I", str(NATIVE), "-I", str(ROOT / "tools/native_transport"),
                     "-I", str(ROOT / "tools/native_transport/elf_loader_stub")]
    with tempfile.TemporaryDirectory(prefix="coffee-brew-runtime-objects-",
                                     dir=executable.parent) as object_dir:
        objects = []
        for index, source in enumerate(sources):
            output = Path(object_dir) / ("c-%02d.o" % index)
            subprocess.run([compiler, "-std=c11", "-O2", "-Wall", "-Wextra",
                "-Werror", "-DCOFFEE_BREW_RUNTIME_HOST_TEST=1",
                "-fPIC", *include_flags, "-c", str(source), "-o", str(output)],
                check=True, cwd=ROOT, capture_output=True, text=True)
            objects.append(str(output))
        for index, source in enumerate(cpp_sources):
            output = Path(object_dir) / ("cpp-%02d.o" % index)
            subprocess.run([cxx, "-std=c++11", "-O2", "-Wall", "-Wextra",
                "-Werror", "-fPIC", *include_flags, "-c", str(source), "-o", str(output)],
                check=True, cwd=ROOT, capture_output=True, text=True)
            objects.append(str(output))
        subprocess.run([cxx, *( ["-shared"] if shared else []),
            *objects, "-lm", "-ldl", "-o", str(executable)],
            check=True, cwd=ROOT, capture_output=True, text=True)


class NativeBrewTests(unittest.TestCase):
    def test_32_bit_brew_stop_bindings_reach_native_command(self):
        compiler = shutil.which("c++") or shutil.which("clang++") or \
            shutil.which("g++")
        self.assertIsNotNone(compiler)
        source = read_native_source((NATIVE / "coffee_uart.c"))

        def extract(signature):
            start = source.rindex(signature)
            opening = source.index("{", start)
            depth = 0
            for index in range(opening, len(source)):
                if source[index] == "{":
                    depth += 1
                elif source[index] == "}":
                    depth -= 1
                    if depth == 0:
                        return source[start:index + 1]
            raise AssertionError("production binding has no closing brace")

        binding = extract("static mp_uint_t control_integer(")
        stop = extract("static mp_obj_t coffee_uart_brew_weight_stop(")
        output_stop = extract("static mp_obj_t coffee_uart_brew_output_stop(")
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
                "-I", str(ROOT / "tools/native_transport/elf_loader_stub"),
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

    def test_python_brew_and_steam_serializers_configure_real_abi3_plugin(self):
        with tempfile.TemporaryDirectory(prefix="coffee-brew-python-abi3-") as tmp:
            plugin = Path(tmp) / "pid.so"
            compile_command(NATIVE / "brew_pid_plugin/pid_plugin.c", plugin)
            library = ctypes.CDLL(str(plugin))
            library.coffee_brew_algorithm_state_size.restype = ctypes.c_uint32
            library.coffee_brew_algorithm_configure.argtypes = [
                ctypes.c_void_p, ctypes.POINTER(Config)]
            state_bytes = library.coffee_brew_algorithm_state_size()
            settings = dict(brew_temperature.DEFAULT_SETTINGS)
            packets = (
                brew_temperature.BrewTemperatureService._native_config_bytes(
                    settings),
                brew_temperature.BrewTemperatureService._native_steam_config_bytes(
                    settings),
            )
            for packet in packets:
                config = Config.from_buffer_copy(packet)
                self.assertEqual(config.abi_version, 3)
                self.assertEqual(config.struct_bytes, ctypes.sizeof(Config))
                self.assertEqual(len(packet), ctypes.sizeof(Config))
                state = ctypes.create_string_buffer(state_bytes)
                self.assertEqual(library.coffee_brew_algorithm_configure(
                    state, ctypes.byref(config)), 0)

    def test_shot_pid_derivative_headroom_and_first_sample(self):
        with tempfile.TemporaryDirectory(prefix="coffee-brew-regression-") as tmp:
            library_path = Path(tmp) / "pid.so"
            compile_command(NATIVE / "brew_pid_plugin/pid_plugin.c", library_path)
            library = ctypes.CDLL(str(library_path))
            library.coffee_brew_algorithm_state_size.restype = ctypes.c_uint32
            library.coffee_brew_algorithm_configure.argtypes = [
                ctypes.c_void_p, ctypes.POINTER(Config)]
            library.coffee_brew_algorithm_step.argtypes = [
                ctypes.c_void_p, ctypes.POINTER(Config), ctypes.POINTER(Input),
                ctypes.POINTER(Output)]

            config = Config(3, ctypes.sizeof(Config), 94, 0.2, 0.07, 12,
                            10, 2)
            state = ctypes.create_string_buffer(
                library.coffee_brew_algorithm_state_size())
            self.assertEqual(library.coffee_brew_algorithm_configure(
                state, ctypes.byref(config)), 0)
            first = Input(1_000_000, 95.0, 1, (ctypes.c_uint8 * 3)(0, 0, 0))
            first.external_feedforward_demand = 0.25
            result = Output()
            self.assertEqual(library.coffee_brew_algorithm_step(
                state, ctypes.byref(config), ctypes.byref(first),
                ctypes.byref(result)), 0)
            self.assertAlmostEqual(result.feedforward_demand, 0.25, places=6)
            self.assertAlmostEqual(result.total_demand, min(1.0,
                first.idle_duty + result.pid_demand + 0.25), places=6)
            second = Input(1_100_000, 95.5, 1, (ctypes.c_uint8 * 3)(0, 0, 0))
            second.external_feedforward_demand = 0.5
            self.assertEqual(library.coffee_brew_algorithm_step(
                state, ctypes.byref(config), ctypes.byref(second),
                ctypes.byref(result)), 0)
            self.assertAlmostEqual(result.feedforward_demand, 0.5, places=6)
            self.assertAlmostEqual(result.total_demand, max(0.0, min(1.0,
                second.idle_duty + result.pid_demand + 0.5)), places=6)
            stale = Input(1_700_001, 95.5, 1, (ctypes.c_uint8 * 3)(0, 0, 0))
            self.assertEqual(library.coffee_brew_algorithm_step(
                state, ctypes.byref(config), ctypes.byref(stale),
                ctypes.byref(result)), -2)

    def test_pid_plugin_matches_reference_traces(self):
        with tempfile.TemporaryDirectory(prefix="coffee-brew-pid-") as tmp:
            library_path = Path(tmp) / "pid.so"
            compile_command(NATIVE / "brew_pid_plugin/pid_plugin.c", library_path)
            library = ctypes.CDLL(str(library_path))
            library.coffee_brew_algorithm_state_size.restype = ctypes.c_uint32
            library.coffee_brew_algorithm_configure.argtypes = [
                ctypes.c_void_p, ctypes.POINTER(Config)]
            library.coffee_brew_algorithm_step.argtypes = [
                ctypes.c_void_p, ctypes.POINTER(Config), ctypes.POINTER(Input),
                ctypes.POINTER(Output)]
            state_size = library.coffee_brew_algorithm_state_size()
            self.assertGreater(state_size, 0)
            self.assertLessEqual(state_size, 256)
            state = ctypes.create_string_buffer(state_size)
            config = Config(3, ctypes.sizeof(Config), 94, 0.2, 0.07, 12,
                            10, 2)
            self.assertEqual(library.coffee_brew_algorithm_configure(
                state, ctypes.byref(config)), 0)
            first = Input(1_000_000, 95.0, 1, (ctypes.c_uint8 * 3)(0, 0, 0))
            first.external_feedforward_demand = 0.25
            result = Output()
            self.assertEqual(library.coffee_brew_algorithm_step(
                state, ctypes.byref(config), ctypes.byref(first),
                ctypes.byref(result)), 0)
            target = 104.0
            self.assertAlmostEqual(result.pid_demand, 1.8, places=5)
            self.assertAlmostEqual(result.feedforward_demand, 0.25, places=5)
            self.assertAlmostEqual(result.total_demand, 1.0, places=5)
            self.assertAlmostEqual(result.estimated_flow_ml_s, 0.0, places=5)

            second = Input(1_100_000, 95.5, 1, (ctypes.c_uint8 * 3)(0, 0, 0))
            second.external_feedforward_demand = 0.25
            self.assertEqual(library.coffee_brew_algorithm_step(
                state, ctypes.byref(config), ctypes.byref(second),
                ctypes.byref(result)), 0)
            self.assertAlmostEqual(result.feedforward_demand, 0.25, places=5)
            self.assertLess(result.pid_demand, 0.0)
            self.assertAlmostEqual(result.total_demand, max(0.0, min(1.0,
                second.idle_duty + result.pid_demand + 0.25)), places=5)

            paused = Input(1_200_000, 96.0, 0,
                           (ctypes.c_uint8 * 3)(0, 0, 0))
            self.assertEqual(library.coffee_brew_algorithm_step(
                state, ctypes.byref(config), ctypes.byref(paused),
                ctypes.byref(result)), 0)
            self.assertNotEqual(result.pid_demand, 0.0)
            self.assertEqual(result.feedforward_demand, 0.0)
            self.assertEqual(result.estimated_flow_ml_s, 0.0)

    def test_total_demand_antiwindup_includes_feedforward(self):
        with tempfile.TemporaryDirectory(prefix="coffee-brew-aw-") as tmp:
            library_path = Path(tmp) / "pid.so"
            compile_command(NATIVE / "brew_pid_plugin/pid_plugin.c", library_path)
            library = ctypes.CDLL(str(library_path))
            library.coffee_brew_algorithm_state_size.restype = ctypes.c_uint32
            library.coffee_brew_algorithm_configure.argtypes = [
                ctypes.c_void_p, ctypes.POINTER(Config)]
            library.coffee_brew_algorithm_step.argtypes = [
                ctypes.c_void_p, ctypes.POINTER(Config), ctypes.POINTER(Input),
                ctypes.POINTER(Output)]
            state = ctypes.create_string_buffer(library.coffee_brew_algorithm_state_size())
            config = Config(3, ctypes.sizeof(Config), 99, 0.1, 0.6, 0,
                            1, 2)
            self.assertEqual(library.coffee_brew_algorithm_configure(
                state, ctypes.byref(config)), 0)
            result = Output()
            first = Input(2_000_000, 99, 1, (ctypes.c_uint8 * 3)(0, 0, 0))
            self.assertEqual(library.coffee_brew_algorithm_step(
                state, ctypes.byref(config), ctypes.byref(first),
                ctypes.byref(result)), 0)
            second = Input(2_500_000, 99, 1, (ctypes.c_uint8 * 3)(0, 0, 0))
            first.external_feedforward_demand = 0.7
            second.external_feedforward_demand = 0.7
            self.assertEqual(library.coffee_brew_algorithm_step(
                state, ctypes.byref(config), ctypes.byref(second),
                ctypes.byref(result)), 0)
            self.assertGreater(result.feedforward_demand, 0.6)
            self.assertAlmostEqual(result.pid_demand, 0.1, places=6)

            interior_state = ctypes.create_string_buffer(
                library.coffee_brew_algorithm_state_size())
            self.assertEqual(library.coffee_brew_algorithm_configure(
                interior_state, ctypes.byref(config)), 0)
            interior_first = Input(3_000_000, 99, 1,
                                   (ctypes.c_uint8 * 3)(0, 0, 0))
            interior_first.external_feedforward_demand = 0.1
            self.assertEqual(library.coffee_brew_algorithm_step(
                interior_state, ctypes.byref(config),
                ctypes.byref(interior_first), ctypes.byref(result)), 0)
            interior_next = Input(3_500_000, 99, 1,
                                  (ctypes.c_uint8 * 3)(0, 0, 0))
            interior_next.external_feedforward_demand = 0.1
            interior_next.previous_total_demand = 0.23904
            interior_next.previous_applied_duty = 0.239
            interior_next.previous_applied_valid = 1
            self.assertEqual(library.coffee_brew_algorithm_step(
                interior_state, ctypes.byref(config),
                ctypes.byref(interior_next), ctypes.byref(result)), 0)
            self.assertAlmostEqual(result.pid_demand, 0.4, places=5,
                msg="interior duty quantization is not physical saturation")

    def test_module_lifecycle_same_name_failure_retry_and_balance(self):
        with tempfile.TemporaryDirectory(prefix="coffee-brew-module-") as tmp:
            tmp = Path(tmp)
            plugin_a = tmp / "a.so"
            plugin_b = tmp / "b.so"
            live = tmp / "algorithm.so"
            compile_command(ROOT / "tools/native_transport/brew_test_plugins/plugin.c",
                            plugin_a, "-DBREW_TEST_OUTPUT=0.25f")
            compile_command(ROOT / "tools/native_transport/brew_test_plugins/plugin.c",
                            plugin_b, "-DBREW_TEST_OUTPUT=0.75f")
            executable = tmp / "test_brew_module"
            compiler = os.environ.get("CC", "cc")
            subprocess.run([compiler, "-std=c11", "-O2", "-Wall", "-Wextra",
                            "-Werror", "-I", str(NATIVE),
                            str(ROOT / "tools/native_transport/test_brew_module.c"),
                            str(NATIVE / "brew_module.c"), "-ldl", "-o", str(executable)],
                           check=True, cwd=ROOT, capture_output=True, text=True)
            result = subprocess.run([str(executable), str(plugin_a), str(plugin_b),
                                     str(live)], check=False, capture_output=True,
                                    text=True)
            self.assertEqual(result.returncode, 0,
                             result.stdout + result.stderr)
            self.assertIn("PASS A->B same path", result.stdout)

    def test_native_plugin_progress_is_independent_of_python_caller_stall(self):
        with tempfile.TemporaryDirectory(prefix="coffee-brew-stall-") as tmp:
            tmp = Path(tmp)
            plugin = tmp / "pid.so"
            compile_command(NATIVE / "brew_pid_plugin/pid_plugin.c", plugin)
            executable = tmp / "test_brew_python_stall"
            compiler = os.environ.get("CC", "cc")
            subprocess.run([compiler, "-std=c11", "-O2", "-Wall", "-Wextra",
                            "-Werror", "-pthread", "-I", str(NATIVE),
                            str(ROOT / "tools/native_transport/test_brew_python_stall.c"),
                            str(NATIVE / "brew_module.c"), "-ldl", "-o", str(executable)],
                           check=True, cwd=ROOT, capture_output=True, text=True)
            result = subprocess.run([str(executable), str(plugin)], check=True,
                                    capture_output=True, text=True, timeout=5)
            self.assertIn("native plugin advanced", result.stdout)

    def test_real_esp32s3_plugin_elf_passes_preflight_and_rejects_damage(self):
        # Frozen output from the pinned Xtensa ESP-IDF project_so target.
        fixture = ROOT / "tools/native_transport/fixtures/brew_algorithm_esp32s3.elf"
        self.assertEqual(hashlib.sha256(fixture.read_bytes()).hexdigest(),
            "e172d6e1472fbb9bfb6ebd73e1d5200f6db4fa784fc5a49a17196432a61cf3d9")
        with tempfile.TemporaryDirectory(prefix="coffee-brew-elf-") as tmp:
            build_brew_algorithm._preflight_with_runtime_validator(
                ROOT, Path(tmp), fixture)
            self.assertTrue((Path(tmp) / "brew-elf-preflight").is_file())

    def test_plugin_import_gate_rejects_unavailable_compiler_runtime_helper(self):
        # This original target artifact imports __divsf3, which loader 1.3.5
        # does not provide. The production build must link the helper in.
        fixture = ROOT / "tools/native_transport/fixtures/brew_algorithm_esp32s3.elf"
        with self.assertRaisesRegex(ValueError,
                                    "not supplied by elf_loader 1.3.5: __divsf3"):
            build_brew_algorithm._validate_plugin_imports(fixture)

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

    def test_asset_sink_backup_and_interruption_recovery(self):
        with tempfile.TemporaryDirectory(prefix="coffee-brew-asset-tx-") as tmp:
            executable = Path(tmp) / "test_brew_asset_transaction"
            compiler = os.environ.get("CC", "cc")
            subprocess.run([compiler, "-std=c11", "-O2", "-Wall", "-Wextra",
                            "-Werror", "-I", str(NATIVE),
                            str(ROOT / "tools/native_transport/test_brew_asset_transaction.c"),
                            "-o", str(executable)], check=True, cwd=ROOT,
                           capture_output=True, text=True)
            result = subprocess.run([str(executable)], check=True,
                                    capture_output=True, text=True)
            self.assertIn("PASS FAT backup/rename", result.stdout)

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

    def test_runtime_cycle_has_no_python_or_management_lock_path(self):
        source = read_native_source((NATIVE / "brew_runtime.c"))
        cycle = source[source.index("static void cycle(void) {"):]
        cycle = cycle[:cycle.index("\nstatic void task_main(")]
        self.assertIn("coffee_brew_module_step", cycle)
        self.assertIn("coffee_data_plane_brew_runtime_snapshot", cycle)
        self.assertNotIn("MP_THREAD_GIL", cycle)
        self.assertNotIn("mp_obj_", cycle)
        self.assertNotIn("xSemaphoreTake", cycle)
        self.assertNotIn("malloc(", cycle)
        main = (ROOT / "firmware/main.py").read_text()
        control_worker = main[main.index("def _control_worker_main():"):]
        control_worker = control_worker[:control_worker.index("\ndef _start_control_worker")]
        self.assertNotIn("_BREW_TEMP.owner_step", control_worker)

    def test_managed_elf_loader_include_and_link_reach_both_usermod_consumers(self):
        fixture = ROOT / "tools/native_transport/cmake/elf_loader_propagation"
        with tempfile.TemporaryDirectory(prefix="coffee-brew-cmake-graph-") as tmp:
            repo = Path(tmp) / "checkout"
            repo.mkdir()
            subprocess.run(["git", "init", "--quiet", str(repo)], check=True,
                           cwd=ROOT, capture_output=True, text=True)
            (repo / ".gitignore").write_text("/build/\n", encoding="utf-8")
            build = repo / "build" / "firmware"
            build.mkdir(parents=True)
            root_probe = subprocess.run(["git", "-C", str(build),
                "rev-parse", "--show-toplevel"], check=True,
                capture_output=True, text=True)
            self.assertEqual(Path(root_probe.stdout.strip()).resolve(),
                             repo.resolve())
            ignored_build = subprocess.run(["git", "-C", str(repo),
                "check-ignore", "--quiet", "build"], check=False)
            self.assertEqual(ignored_build.returncode, 0)
            configure = ["cmake", "-S", str(fixture), "-B", str(build),
                         "-DCOFFEE_SOURCE_ROOT=" + str(ROOT)]
            subprocess.run(configure, check=True, cwd=ROOT,
                           capture_output=True, text=True)
            loader_source = (build / "coffee_elf_loader_patch/src/esp_elf.c"
                             ).read_text()
            managed_source = (build / "managed_components/espressif__elf_loader"
                              / "src/esp_elf.c").read_text()
            self.assertIn("elf_remap_text(elf, symbol_addr)", loader_source)
            self.assertNotIn("(void *)(elf->ptext + symtab[j].value",
                             loader_source)
            self.assertNotIn("elf_remap_text(elf, symbol_addr)", managed_source)
            subprocess.run(configure, check=True, cwd=ROOT,
                           capture_output=True, text=True)
            subprocess.run(["cmake", "--build", str(build)], check=True,
                           cwd=ROOT, capture_output=True, text=True)
            for name in ("micropython_probe", "m5unified_probe",
                         "elf_loader_dynsym_probe"):
                subprocess.run([str(build / name)], check=True, cwd=ROOT,
                               capture_output=True, text=True)
            build_script = (ROOT / "tools/build-firmware.sh").read_text()
            self.assertIn("elf-loader-1.3.5-dynsym-cache-offset.patch",
                          build_script)

    def test_production_runtime_cycles_with_fake_platform(self):
        runtime_source = read_native_source((NATIVE / "brew_runtime.c"))
        self.assertIn("#define BREW_TASK_PERIOD_MS 200U", runtime_source)
        self.assertIn(
            "vTaskDelayUntil(&wake, pdMS_TO_TICKS(BREW_TASK_PERIOD_MS));",
            runtime_source)
        with tempfile.TemporaryDirectory(prefix="coffee-brew-runtime-cycle-") as tmp:
            executable = Path(tmp) / "test_brew_runtime_cycle"
            build_runtime_witness(executable)
            result = subprocess.run([str(executable)], check=False, cwd=ROOT,
                                    capture_output=True, text=True)
            self.assertEqual(result.returncode, 0,
                             result.stdout + result.stderr)
            self.assertIn("PASS production brew_runtime", result.stdout)

    def test_release_payload_accepts_generated_algorithm_asset(self):
        with tempfile.TemporaryDirectory(prefix="coffee-brew-release-") as tmp:
            asset = Path(tmp) / "algorithm.so"
            asset.write_bytes(b"fixture-elf-asset")
            files = build_release_bundle.release_sources(ROOT, asset)
            self.assertEqual(files["controller/brew/algorithm.so"],
                             b"fixture-elf-asset")

    def test_plugin_staging_keeps_project_sources_out_of_repo(self):
        real_run = subprocess.run
        with tempfile.TemporaryDirectory(prefix="coffee-brew-build-stage-") as tmp:
            workspace = Path(tmp)
            fake_idf = workspace / "esp-idf"
            idf_py = fake_idf / "tools/idf.py"
            idf_py.parent.mkdir(parents=True)
            idf_py.write_text("", encoding="utf-8")
            outputs = []

            def fake_build(args, check, cwd):
                self.assertTrue(check)
                staged = Path(args[args.index("-C") + 1])
                build_dir = Path(args[args.index("-B") + 1])
                self.assertEqual(staged.parent.name, "native_transport")
                if args[-2:] == ["set-target", "esp32s3"]:
                    outputs.append(tuple(args))
                    return type("Result", (), {"returncode": 0})()
                self.assertEqual(args[-1], "so")
                plugin_source = staged / "main/pid_plugin.c"
                self.assertTrue(plugin_source.is_file())
                included = (plugin_source.parent / "../../brew_pid_plugin/pid_plugin.c").resolve()
                self.assertTrue(included.is_file())
                build_dir.mkdir(parents=True, exist_ok=True)
                # Compile the staged translation unit to exercise its complete
                # include closure before replacing the target linker below.
                real_run([os.environ.get("CC", "cc"), "-std=c11", "-O2",
                    "-Wall", "-Wextra", "-Werror", "-c", str(plugin_source),
                    "-o", str(build_dir / "pid_plugin.o")], check=True,
                    capture_output=True, text=True)
                elf = bytearray(64)
                elf[:7] = b"\x7fELF\x01\x01\x01"
                elf[16:18] = (3).to_bytes(2, "little")
                elf[18:20] = (94).to_bytes(2, "little")
                (build_dir / "coffee_brew_algorithm.so").write_bytes(elf)
                outputs.append(tuple(args))
                return type("Result", (), {"returncode": 0})()

            with mock.patch.dict(os.environ, {
                    "IDF_PATH": str(fake_idf),
                    "IDF_TOOLS_PATH": str(workspace / "idf-tools")}):
                with mock.patch.object(build_brew_algorithm.subprocess,
                                       "run", side_effect=fake_build):
                    with mock.patch.object(build_brew_algorithm,
                        "_preflight_with_runtime_validator"):
                        with mock.patch.object(build_brew_algorithm,
                            "_validate_plugin_imports"):
                            with mock.patch.object(build_brew_algorithm,
                                "_require_committed_source"):
                                artifact = build_brew_algorithm.build(ROOT, workspace)
            self.assertTrue(artifact.is_file())
            self.assertEqual(artifact.parent.resolve(),
                             (workspace / "brew-plugin-artifact").resolve())
            self.assertEqual(len(outputs), 2)
            self.assertEqual(outputs[0][-2:], ("set-target", "esp32s3"))
            self.assertEqual(outputs[1][-1], "so")
            self.assertEqual(outputs[0][outputs[0].index("-C") + 1],
                             outputs[1][outputs[1].index("-C") + 1])
            self.assertEqual(outputs[0][outputs[0].index("-B") + 1],
                             outputs[1][outputs[1].index("-B") + 1])

    def test_plugin_staging_preserves_plugin_target_failure(self):
        with tempfile.TemporaryDirectory(prefix="coffee-brew-so-failure-") as tmp:
            workspace = Path(tmp)
            fake_idf = workspace / "esp-idf"
            idf_py = fake_idf / "tools/idf.py"
            idf_py.parent.mkdir(parents=True)
            idf_py.write_text("", encoding="utf-8")
            calls = []

            def fail_so_target(args, check, cwd):
                calls.append(tuple(args))
                self.assertTrue(check)
                if args[-2:] == ["set-target", "esp32s3"]:
                    return type("Result", (), {"returncode": 0})()
                self.assertEqual(args[-1], "so")
                error = subprocess.CalledProcessError(74, args)
                raise error

            with mock.patch.dict(os.environ, {
                    "IDF_PATH": str(fake_idf),
                    "IDF_TOOLS_PATH": str(workspace / "idf-tools")}):
                with mock.patch.object(build_brew_algorithm.subprocess,
                                       "run", side_effect=fail_so_target):
                    with mock.patch.object(build_brew_algorithm,
                        "_require_committed_source"):
                        with self.assertRaises(subprocess.CalledProcessError) as caught:
                            build_brew_algorithm.build(ROOT, workspace)
            self.assertEqual(caught.exception.returncode, 74)
            self.assertEqual(len(calls), 2)
            self.assertEqual(calls[-1][-1], "so")

    def test_build_cli_arguments_output_and_child_exit(self):
        with tempfile.TemporaryDirectory(prefix="coffee-brew-cli-") as tmp:
            workspace = Path(tmp)
            artifact = workspace / "coffee_brew_algorithm.so"
            stdout = io.StringIO()
            with mock.patch.object(build_brew_algorithm, "build",
                                   return_value=artifact):
                with redirect_stdout(stdout):
                    code = build_brew_algorithm.main([
                        "--project", str(ROOT), "--workspace", str(workspace)])
            self.assertEqual(code, 0)
            self.assertIn(str(artifact), stdout.getvalue())

            stderr = io.StringIO()
            with mock.patch.object(build_brew_algorithm, "build",
                    side_effect=subprocess.CalledProcessError(
                        73, ["idf.py", "set-target", "esp32s3"])):
                with redirect_stderr(stderr):
                    code = build_brew_algorithm.main([
                        "--project", str(ROOT), "--workspace", str(workspace)])
            self.assertEqual(code, 73)
            self.assertIn("set-target esp32s3", stderr.getvalue())
            self.assertIn("exit 73", stderr.getvalue())

            help_result = subprocess.run([sys.executable,
                str(ROOT / "tools/build_brew_algorithm.py"), "--help"],
                check=True, capture_output=True, text=True)
            self.assertIn("--project", help_result.stdout)
            self.assertIn("--workspace", help_result.stdout)

    def test_build_requires_clean_tracked_source_and_committed_inputs(self):
        with tempfile.TemporaryDirectory(prefix="coffee-brew-clean-source-") as tmp:
            project = Path(tmp)
            for relative in build_brew_algorithm.COMMITTED_BUILD_INPUTS:
                path = project / relative
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text("committed fixture\n", encoding="utf-8")
            subprocess.run(["git", "-C", str(project), "init", "--quiet"],
                           check=True, capture_output=True, text=True)
            subprocess.run(["git", "-C", str(project), "add", *
                            build_brew_algorithm.COMMITTED_BUILD_INPUTS],
                           check=True, capture_output=True, text=True)
            subprocess.run(["git", "-C", str(project), "-c", "user.name=Fixture",
                "-c", "user.email=fixture@example.invalid", "commit", "--quiet",
                "-m", "fixture plugin source"], check=True,
                capture_output=True, text=True)
            build_brew_algorithm._require_committed_source(project)
            dirty_input = project / build_brew_algorithm.COMMITTED_BUILD_INPUTS[0]
            dirty_input.write_text("uncommitted\n", encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "clean committed tracked source"):
                build_brew_algorithm._require_committed_source(project)

    def test_usb_helper_stages_verified_asset_and_restarts_with_image(self):
        with tempfile.TemporaryDirectory(prefix="coffee-brew-usb-") as tmp:
            asset = Path(tmp) / "algorithm.so"
            payload = bytearray(64)
            payload[:7] = b"\x7fELF\x01\x01\x01"
            payload[16:18] = (3).to_bytes(2, "little")
            payload[18:20] = (94).to_bytes(2, "little")
            payload = bytes(payload)
            asset.write_bytes(payload)

            class FakeSession:
                def __init__(self, _port):
                    self.events = [
                        ("READY", {"token": 17, "size": len(payload)}),
                        ("RESULT", {"staged": True,
                                    "sha256": hashlib.sha256(payload).hexdigest()})]
                    self.sent = bytearray()
                    self.script = ""
                    self.closed = False
                    self.restarts = 0

                def enter(self):
                    pass

                def start_script(self, source):
                    self.script = source

                def read_event(self, timeout, prefix):
                    self.assert_prefix = prefix
                    return self.events.pop(0)

                def write_binary(self, chunk):
                    self.sent.extend(chunk)

                def read_script_result(self, timeout):
                    return b""

                def close(self):
                    self.closed = True

                def restart_application(self):
                    self.restarts += 1

            holder = {}
            def create_session(port):
                holder["session"] = FakeSession(port)
                return holder["session"]

            result = update_brew_algorithm.update(
                "/dev/test", asset, session_factory=create_session)
            session = holder["session"]
            self.assertEqual(bytes(session.sent), payload)
            self.assertTrue(session.closed)
            self.assertIn("native.brew_update_begin", session.script)
            self.assertIn("native.brew_asset_commit", session.script)
            self.assertEqual(result["state"], "staged")
            self.assertTrue(result["application_restart_requested"])
            self.assertEqual(session.restarts, 1)

    def test_usb_receiver_stages_binary_without_loading_a_module(self):
        payload = b"fixed\x03brew algorithm asset"
        received = bytearray()
        native = types.ModuleType("coffee_uart")
        native.brew_status = lambda: {"update_reserved": False,
                                      "management_busy": False}
        native.brew_update_begin = lambda _timeout: {
            "command_result": 0, "update_reserved": True, "loaded": False,
            "armed": False, "update_token": 23}
        native.brew_asset_begin = lambda _token, _size, _digest: None
        def write_bytes_only(_token, offset, chunk):
            if type(chunk) is not bytes:
                raise TypeError("brew asset chunk must be bytes")
            received.extend(chunk)
            return offset + len(chunk)
        native.brew_asset_write = write_bytes_only
        native.brew_asset_commit = lambda _token: None
        native.brew_update_end = lambda _token: {"command_result": 0}

        missing = object()
        previous_main = sys.modules.get("main", missing)
        previous_top = sys.modules.get("__main__", missing)
        previous_native = sys.modules.get("coffee_uart", missing)
        previous_micropython = sys.modules.get("micropython", missing)
        interrupt_state = {"value": 3}
        interrupt_calls = []
        micropython = types.ModuleType("micropython")
        def set_keyboard_interrupt(value):
            interrupt_state["value"] = value
            interrupt_calls.append(value)
        micropython.kbd_intr = set_keyboard_interrupt

        class InterruptingBinaryInput:
            def __init__(self, value):
                self.value = value
                self.offset = 0

            def read(self, length):
                chunk = self.value[self.offset:self.offset + length]
                self.offset += len(chunk)
                if b"\x03" in chunk and interrupt_state["value"] != -1:
                    raise KeyboardInterrupt()
                return chunk

        output = io.StringIO()
        namespace = {"__name__": "__main__"}
        try:
            sys.modules["main"] = types.ModuleType("main")
            sys.modules["__main__"] = types.ModuleType("__main__")
            sys.modules["coffee_uart"] = native
            sys.modules["micropython"] = micropython
            with mock.patch.object(sys, "stdin",
                    types.SimpleNamespace(buffer=InterruptingBinaryInput(payload))):
                with redirect_stdout(output):
                    source = update_brew_algorithm.remote_source(
                        len(payload), hashlib.sha256(payload).hexdigest())
                    exec(source, namespace, namespace)
        finally:
            for name, previous in (("main", previous_main),
                                   ("__main__", previous_top),
                                   ("coffee_uart", previous_native),
                                   ("micropython", previous_micropython)):
                if previous is missing:
                    sys.modules.pop(name, None)
                else:
                    sys.modules[name] = previous

        event_lines = [line for line in output.getvalue().splitlines()
                       if line.startswith(update_brew_algorithm.BREW_EVENT_PREFIX.decode("ascii"))]
        event_kinds = [line[len(update_brew_algorithm.BREW_EVENT_PREFIX):].split(":", 1)[0]
                       for line in event_lines]
        self.assertEqual(event_kinds, ["READY", "RESULT"])
        self.assertEqual(bytes(received), payload)
        self.assertEqual(interrupt_calls, [-1, 3])
        result = json.loads(event_lines[-1].split(":", 2)[2])
        self.assertEqual(result, {"staged": True,
                                 "sha256": hashlib.sha256(payload).hexdigest()})

        main_source = (ROOT / "firmware/main.py").read_text(encoding="utf-8")
        self.assertIn("register_active_management_service(_BREW_TEMP)", main_source)
        self.assertIn("register_active_management_service(None)", main_source)

    def test_usb_helper_error_keeps_stock_and_reports_remote_failure(self):
        with tempfile.TemporaryDirectory(prefix="coffee-brew-usb-error-") as tmp:
            asset = Path(tmp) / "algorithm.so"
            payload = bytearray(update_brew_algorithm.TRANSFER_CHUNK_BYTES + 17)
            payload[:7] = b"\x7fELF\x01\x01\x01"
            payload[16:18] = (3).to_bytes(2, "little")
            payload[18:20] = (94).to_bytes(2, "little")
            asset.write_bytes(payload)

            class FailedSession:
                def __init__(self, _port):
                    self.events = [("READY", {"token": 3,
                                                "size": asset.stat().st_size}),
                                   ("ERROR", {"type": "OSError",
                                               "message": "load rejected",
                                               "writer_idle": True,
                                               "reservation_released": True,
                                               "receiver_settled": True})]
                    self.restarts = 0
                    self.enter_count = 0
                    self.timeline = []

                def enter(self):
                    self.enter_count += 1
                    self.timeline.append("enter")
                def start_script(self, _source): pass
                def read_event(self, timeout, prefix):
                    self.timeline.append("event")
                    return self.events.pop(0)
                def write_binary(self, _chunk): self.timeline.append("write")
                def read_script_result(self, timeout):
                    self.timeline.append("script_result")
                    return b""
                def close(self): pass
                def restart_application(self):
                    self.timeline.append("restart")
                    self.restarts += 1

            holder = {}
            def create_session(port):
                holder["session"] = FailedSession(port)
                return holder["session"]

            with self.assertRaisesRegex(update_brew_algorithm.OtaUsbError,
                                        "device rejected algorithm update"):
                update_brew_algorithm.update(
                    "/dev/test", asset,
                    session_factory=create_session)
            self.assertEqual(holder["session"].restarts, 1)
            self.assertEqual(holder["session"].enter_count, 2)
            self.assertEqual(holder["session"].timeline.count("write"), 2,
                             "the test leaves an already-sent binary tail to resynchronize")
            self.assertLess(holder["session"].timeline.index("script_result"),
                            holder["session"].timeline.index("enter", 1))
            self.assertLess(holder["session"].timeline.index("enter", 1),
                            holder["session"].timeline.index("restart"))

            class FailedResyncSession(FailedSession):
                def enter(self):
                    super().enter()
                    if self.enter_count > 1:
                        raise OSError("raw REPL resync failed")

            failed_holder = {}
            def create_failed_resync_session(port):
                failed_holder["session"] = FailedResyncSession(port)
                return failed_holder["session"]

            with self.assertRaisesRegex(update_brew_algorithm.OtaUsbError,
                                        "cleanup ambiguous"):
                update_brew_algorithm.update(
                    "/dev/test", asset,
                    session_factory=create_failed_resync_session)
            self.assertEqual(failed_holder["session"].enter_count, 3)
            self.assertEqual(failed_holder["session"].restarts, 0)

    def test_usb_interruption_runs_native_abort_and_releases_reservation(self):
        with tempfile.TemporaryDirectory(prefix="coffee-brew-usb-interrupt-") as tmp:
            asset = Path(tmp) / "algorithm.so"
            payload = bytearray(64)
            payload[:7] = b"\x7fELF\x01\x01\x01"
            payload[16:18] = (3).to_bytes(2, "little")
            payload[18:20] = (94).to_bytes(2, "little")
            asset.write_bytes(payload)

            class InterruptedSession:
                def __init__(self, _port):
                    self.events = [("READY", {"token": 29,
                        "size": asset.stat().st_size})]
                    self.scripts = []
                    self.enter_count = 0
                    self.restarts = 0

                def enter(self):
                    self.enter_count += 1

                def start_script(self, source):
                    self.scripts.append(source)

                def read_event(self, timeout, prefix):
                    return self.events.pop(0)

                def write_binary(self, _chunk):
                    raise OSError("simulated USB interruption")

                def read_script_result(self, timeout):
                    return (b'COFFEE_BREW_EVENT:CLEANUP:{"writer_idle":true,'
                            b'"management_idle":true,"reservation_released":true,'
                            b'"receiver_settled":true}')

                def restart_application(self):
                    self.restarts += 1

                def close(self):
                    pass

            holder = {}
            def create_session(port):
                holder["session"] = InterruptedSession(port)
                return holder["session"]

            with self.assertRaises(OSError):
                update_brew_algorithm.update(
                    "/dev/test", asset, session_factory=create_session)
            session = holder["session"]
            self.assertEqual(session.enter_count, 2)
            self.assertIn("native.brew_asset_abort(token)", session.scripts[1])
            self.assertIn("native.brew_update_end(token)", session.scripts[1])
            self.assertEqual(session.restarts, 1)

    def test_usb_interruption_with_ambiguous_cleanup_does_not_restart(self):
        with tempfile.TemporaryDirectory(prefix="coffee-brew-usb-ambiguous-") as tmp:
            asset = Path(tmp) / "algorithm.so"
            payload = bytearray(64)
            payload[:7] = b"\x7fELF\x01\x01\x01"
            payload[16:18] = (3).to_bytes(2, "little")
            payload[18:20] = (94).to_bytes(2, "little")
            asset.write_bytes(payload)

            class AmbiguousSession:
                def __init__(self, _port):
                    self.events = [("READY", {"token": 31,
                        "size": asset.stat().st_size})]
                    self.restarts = 0
                    self.enter_count = 0

                def enter(self):
                    self.enter_count += 1

                def start_script(self, _source): pass
                def read_event(self, timeout, prefix): return self.events.pop(0)
                def write_binary(self, _chunk):
                    raise OSError("primary USB interruption")
                def read_script_result(self, timeout):
                    return (b'COFFEE_BREW_EVENT:CLEANUP:{"writer_idle":true,'
                            b'"management_idle":false,"reservation_released":true,'
                            b'"receiver_settled":false}')
                def restart_application(self): self.restarts += 1
                def close(self): pass

            holder = {}
            def create_session(port):
                holder["session"] = AmbiguousSession(port)
                return holder["session"]

            with self.assertRaises(update_brew_algorithm.OtaUsbError) as caught:
                update_brew_algorithm.update(
                    "/dev/test", asset, session_factory=create_session)
            self.assertIn("primary USB interruption", str(caught.exception))
            self.assertIn("cleanup ambiguous", str(caught.exception))
            self.assertEqual(holder["session"].restarts, 0)


if __name__ == "__main__":
    unittest.main()
