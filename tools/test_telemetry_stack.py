"""Focused host checks for the telemetry compiled-stack witness."""
import unittest
from tools.native_source import read_native_source, read_native_units
from unittest import mock
from pathlib import Path

from tools.check_telemetry_stack import (
    PUMP_STRENGTH_STATE,
    SHOT_RECORDER,
    _adjacent_literal_call_count,
    _has_emitter_field_call,
    _has_make_start_callback_call,
    _is_recorder_emit_event_symbol,
    _main_phase_depths,
    _main_phase_frame_failures,
    _require_thermal_emitter_call,
    _mapped_source_line,
    MAIN_PHASE_PATHS,
    MAIN_PHASE_FRAME_BUDGETS,
    _path_depths,
    _require_direct_call,
    _require_direct_or_adjacent_literal_call,
    _select_symbol,
    _source_failures,
    _source_marker_location,
    _start_factory_callback_depth,
)
from tools.data_plane_source import read_data_plane_source


class TelemetryStackPathTests(unittest.TestCase):
    def test_main_phase_rejects_crashed_image_bulk_stack_frames(self):
        # Frames measured from the retained crash's exact release ELF. These
        # are constrained only when they still live in the telemetry task.
        frames = dict.fromkeys(MAIN_PHASE_FRAME_BUDGETS, 0)
        frames.update(live_status=2096)
        self.assertEqual(len(_main_phase_frame_failures(frames)), 1)
        frames.update(live_status=1536)
        self.assertEqual(_main_phase_frame_failures(frames), [])

    def test_thermal_recording_and_snapshot_frames_are_sequential(self):
        frames = {key: 0 for path in MAIN_PHASE_PATHS.values() for key in path}
        frames.update(telemetry_task=720, telemetry_publish=32,
                      telemetry_snapshot=128, machine_snapshot=1024,
                      thermal_observation=208, thermal_emit=48,
                      thermal_closes=64, recorder_emit_event=32, queue_send=64,
                      critical_entry=48, critical_compare=32)
        depths = _main_phase_depths(frames)
        self.assertEqual(depths["thermal_sample"], 1312)
        self.assertEqual(depths["thermal_close"], 1328)
        self.assertEqual(depths["machine_snapshot"], 1984)

    def test_thermal_callback_gate_rejects_an_indirect_copy_on_another_line(self):
        source = """bool CoffeeShotRecorder::emit_thermal() {
    if (emit_ == nullptr) return false;
    memset(&event, 0, sizeof(event));
    return emit_(emit_context_, &event, &ignored_generation);
}
"""
        disassembly = "1000: 0008e0 callx8 a8\n"
        symbol = (0x1000, 4, "CoffeeShotRecorder::emit_thermal()")
        unit = "shot_recorder_thermal_trace.inc.hpp"
        with mock.patch("tools.check_telemetry_stack.read_native_units",
                        return_value=((unit, source),)), \
                mock.patch("tools.check_telemetry_stack._disassemble", return_value=disassembly), \
                mock.patch("tools.check_telemetry_stack._run") as run:
            run.return_value = "0x1000\nemit_thermal\n/src/%s:4\n" % unit
            _require_thermal_emitter_call(Path("/tools/objdump"), Path("firmware.elf"), symbol)
            run.return_value = "0x1000\nemit_thermal\n/src/%s:3\n" % unit
            with self.assertRaisesRegex(RuntimeError, "compiled thermal emitter call is missing"):
                _require_thermal_emitter_call(Path("/tools/objdump"), Path("firmware.elf"), symbol)
            run.return_value = "0x1000\nemit_thermal\n/src/shot_recorder.cpp:4\n"
            with self.assertRaisesRegex(RuntimeError, "compiled thermal emitter call is missing"):
                _require_thermal_emitter_call(Path("/tools/objdump"), Path("firmware.elf"), symbol)

    def test_recorder_start_call_uses_fragment_filename_and_local_line(self):
        units = dict(read_native_units(SHOT_RECORDER))
        source_name, line = _source_marker_location(
            units, "bool CoffeeShotRecorder::start_shot(",
            "make_start_(start_context_, at_us, &start)")
        self.assertEqual(source_name, "shot_recorder_pressure_shot_state.inc.hpp")
        self.assertEqual(_mapped_source_line("/src/%s:%d" % (source_name, line),
                                             source_name), line)
        self.assertIsNone(_mapped_source_line("/src/shot_recorder.cpp:%d" % line,
                                              source_name))

    def test_main_phase_paths_include_task_and_nested_callees(self):
        frames = {key: 0 for path in MAIN_PHASE_PATHS.values() for key in path}
        frames.update(telemetry_task=720, live_status=512,
                      telemetry_publish=32, telemetry_snapshot=128,
                      thermal_observation=208, thermal_emit=48,
                      thermal_closes=64, recorder_emit_event=32, queue_send=64,
                      critical_entry=48, critical_compare=32,
                      machine_snapshot=1024)
        depths = _main_phase_depths(frames)
        self.assertEqual(depths["thermal_sample"], 1312)
        self.assertEqual(depths["thermal_close"], 1328)
        self.assertEqual(depths["machine_snapshot"], 1984)

    def test_main_phase_math_literal_accepts_template_pool_label(self):
        # The crashing release's hypotf call loads from a pool labelled with a
        # C++ template name. The target must still be consumed by the same reg.
        assembly = """
4203b8c2: f49481 l32r a8, 42038b14 <probe<DimmerIo>(DimmerIo&)+0x17c> (422d547c <hypotf>)
4203b8c5: 0008e0 callx8 a8
"""
        callee = (0x422d547c, 32, "hypotf")
        self.assertEqual(_adjacent_literal_call_count(assembly, callee), 1)
        self.assertEqual(_adjacent_literal_call_count(
            assembly.replace("callx8 a8", "callx8 a9"), callee), 0)

    def test_bulk_storage_yields_to_live_workers(self):
        source = read_data_plane_source("core")

        def task_call(task, task_name):
            task_at = source.index(task + ", \"" + task_name + "\"")
            start = source.rfind("xTaskCreate(", 0, task_at)
            return source[start:source.index(");", task_at)]

        self.assertIn("tskIDLE_PRIORITY + 1, &s_storage_task",
                      task_call("storage_task", "coffee_storage"))
        self.assertIn("tskIDLE_PRIORITY + 5, &s_telemetry_task",
                      task_call("coffee_telemetry_task", "coffee_telemetry"))
        self.assertIn("tskIDLE_PRIORITY + 2, &s_touch_task",
                      task_call("touch_task", "coffee_touch"))
        self.assertIn("tskIDLE_PRIORITY + 2, &s_display_task",
                      task_call("display_task", "coffee_display"))
        self.assertIn("tskIDLE_PRIORITY + 2,\n            &pump_task",
                      task_call("coffee_pump_task", "coffee_pump_strength"))

    def test_sequential_scale_snapshot_does_not_stack_with_delivery(self):
        frames = {
            "telemetry_task": 10,
            "gicar_egress": 13,
            "qualified_cycle": 2,
            "start_shot": 7,
            "scale_wrapper": 3,
            "scale_part": 5,
            "scale_snapshot": 4,
            "deliver": 11,
            "recorder_emit_event": 2,
            "queue_send": 2,
            "critical_entry": 2,
            "critical_compare": 2,
            "start_factory_callback": 7,
        }
        depths = _path_depths(frames)
        self.assertEqual(depths["no_scale"], 51)
        self.assertEqual(depths["connected_scale"], 59)
        self.assertEqual(depths["make_start_callback"], 39)
        # A single 8-byte function has the same peak as 3 + 5 nested bytes.
        frames["scale_wrapper"] += frames.pop("scale_part")
        self.assertEqual(_path_depths(frames), depths)

    def test_make_start_callback_is_included_in_peak_path(self):
        frames = {
            "telemetry_task": 10, "gicar_egress": 13,
            "qualified_cycle": 2, "start_shot": 7,
            "scale_wrapper": 3, "scale_part": 5, "scale_snapshot": 4,
            "deliver": 11, "recorder_emit_event": 2, "queue_send": 2,
            "critical_entry": 2, "critical_compare": 2,
            "start_factory_callback": 40,
        }
        depths = _path_depths(frames)
        self.assertEqual(depths["make_start_callback"], 72)
        self.assertEqual(depths["no_scale"], 51)
        self.assertEqual(depths["connected_scale"], 59)

    def test_start_factory_depth_contains_only_recorder_dependencies(self):
        frames = dict.fromkeys((
            "recorder_make_start", "esp_fill_random", "esp_clk_cpu_freq",
            "esp_clk_apb_freq", "esp_timer_get_time",
            "systimer_hal_get_counter_value", "gettimeofday", "_gettimeofday_r",
            "adjust_boot_time", "esp_time_impl_get_time_since_boot",
            "lock_acquire", "retarget_lock_acquire", "lock_release",
            "retarget_lock_release",
            "coffee_shot_start_utc_for_capture"), 0)
        frames.update({"recorder_make_start": 160,
                       "esp_fill_random": 32, "esp_clk_cpu_freq": 16,
                       "esp_clk_apb_freq": 20,
                       "esp_timer_get_time": 24,
                       "systimer_hal_get_counter_value": 20,
                       "gettimeofday": 30, "_gettimeofday_r": 18,
                       "adjust_boot_time": 12,
                       "esp_time_impl_get_time_since_boot": 8,
                       "lock_acquire": 6, "retarget_lock_acquire": 5,
                       "lock_release": 7, "retarget_lock_release": 4,
                       "coffee_shot_start_utc_for_capture": 12})
        expected = 160 + max(32 + 20, 24 + 20,
            30 + 18 + max(12 + 8 + 20, 8 + 20, 6 + 5, 7 + 4), 12)
        self.assertEqual(_start_factory_callback_depth(frames, []), expected)
        with self.assertRaisesRegex(RuntimeError, "unexpectedly reaches snprintf"):
            _start_factory_callback_depth(frames, ["snprintf"])

    def test_source_keeps_snapshot_boundary_callback_and_event_order(self):
        failures = _source_failures(
            read_data_plane_source("storage", "telemetry", "brew"),
            read_native_source(SHOT_RECORDER),
            PUMP_STRENGTH_STATE.read_text(encoding="utf-8"))
        self.assertEqual(failures, [])

    def test_start_shot_factory_target_is_the_null_checked_make_start_call(self):
        _source_name, make_start_line = _source_marker_location(
            dict(read_native_units(SHOT_RECORDER)),
            "bool CoffeeShotRecorder::start_shot(",
            "make_start_(start_context_, at_us, &start)")
        disassembly = """
00001000 <start_shot>:
    1000: 000136 entry a1, 16
    1003: 039c beqz a3, 1002 <start_shot+0x2>
    1005: 028d mov.n a8, a2
    1007: 0008e0 callx8 a9
    1009: 0003e0 callx8 a3
"""
        self.assertTrue(_has_make_start_callback_call(
            disassembly, {0x1009: make_start_line}, make_start_line))
        self.assertFalse(_has_make_start_callback_call(
            disassembly, {0x1009: make_start_line + 1}, make_start_line))
        clobbered = disassembly.replace(
            "1005: 028d mov.n a8, a2",
            "1005: 0a3d mov.n a3, a10")
        self.assertFalse(_has_make_start_callback_call(
            clobbered, {0x1009: make_start_line}, make_start_line))

    def test_start_shot_factory_survives_compiled_spill_over_memset(self):
        actual = (Path(__file__).parent / "fixtures" /
                  "telemetry-start-shot-20261107185901.asm").read_text()
        _source_name, line = _source_marker_location(
            dict(read_native_units(SHOT_RECORDER)),
            "bool CoffeeShotRecorder::start_shot(",
            "make_start_(start_context_, at_us, &start)")
        call = {0x42044795: line}
        self.assertTrue(_has_make_start_callback_call(actual, call, line))
        for old, new in (
            ("beqz\ta8, 4204475c", "beqz\ta9, 4204475c"),
            ("l32i.n\ta8, a2, 8", "l32i.n\ta8, a2, 12"),
            ("s32i.n\ta8, a9, 0", "s32i.n\ta2, a9, 0"),
            ("l32i.n\ta8, a8, 0", "l32i.n\ta8, a8, 4"),
            ("movi\ta12, 0x168", "movi\ta12, 0x170"),
        ):
            with self.subTest(change=new):
                self.assertIn(old, actual)
                self.assertFalse(_has_make_start_callback_call(
                    actual.replace(old, new), call, line))
        self.assertFalse(_has_make_start_callback_call(actual, call, line + 1))

    def test_source_witness_rejects_removed_noinline_boundary(self):
        source = read_data_plane_source("storage", "telemetry", "brew")
        broken = source.replace(
            "__attribute__((noinline))\nvoid publish_telemetry(",
            "void publish_telemetry(", 1)
        self.assertNotEqual(source, broken)
        failures = _source_failures(
            broken, read_native_source(SHOT_RECORDER),
            PUMP_STRENGTH_STATE.read_text(encoding="utf-8"))
        self.assertIn(
            "publish_telemetry must retain its noinline frame boundary", failures)

        broken = source.replace(
            "__attribute__((noinline))\nvoid publish_shot_live_status(",
            "void publish_shot_live_status(", 1)
        self.assertNotEqual(source, broken)
        failures = _source_failures(
            broken, read_native_source(SHOT_RECORDER),
            PUMP_STRENGTH_STATE.read_text(encoding="utf-8"))
        self.assertIn(
            "publish_shot_live_status must retain its noinline frame boundary",
            failures)

    def test_source_guard_rejects_printf_in_callback_and_error_copy(self):
        def inject_printf(source, signature):
            body = source.index("{", source.index(signature)) + 1
            return source[:body] + '\n    printf("unexpected");' + source[body:]

        data = read_data_plane_source("storage", "telemetry", "brew")
        state = PUMP_STRENGTH_STATE.read_text(encoding="utf-8")
        broken_callback = inject_printf(data, "bool recorder_make_start(")
        failures = _source_failures(
            broken_callback, read_native_source(SHOT_RECORDER), state)
        self.assertIn(
            "recorder_make_start must not call printf-family functions", failures)

        broken_error = inject_printf(state, "void coffee_pump_strength_set_error(")
        failures = _source_failures(
            data, read_native_source(SHOT_RECORDER), broken_error)
        self.assertIn(
            "pump strength error copy must not call printf-family functions",
            failures)

    def test_compiled_edge_selector_rejects_missing_and_ambiguous_inputs(self):
        caller = (0x1000, 8, "telemetry_task")
        callee = (0x2000, 8, "qualified_cycle")
        with self.assertRaisesRegex(RuntimeError, "direct call edge missing"):
            _require_direct_call([], caller, callee)
        with self.assertRaisesRegex(RuntimeError, "expected one callee symbol"):
            _select_symbol([callee, (0x3000, 8, "qualified_cycle")],
                           "callee", lambda name: name == "qualified_cycle")
        copies = [callee, (0x3000, 16, "qualified_cycle")]
        calls = "1000:  ff0665  call8  3000 <qualified_cycle>"
        self.assertEqual(_select_symbol(copies, "callee",
            lambda name: name == "qualified_cycle", calls), copies[1])
        with self.assertRaisesRegex(RuntimeError, "found 0"):
            _select_symbol(copies, "callee", lambda name: name == "qualified_cycle",
                           "1000:  ff0665  call8  4000 <another_function>")

    def test_recorder_emitter_selector_requires_mutable_sample_event(self):
        mutable = (0x1000, 0x40,
                   "(anonymous namespace)::recorder_emit_event(void*, "
                   "coffee_shot_event_t*, unsigned long*)")
        legacy_const = (0x2000, 0x40,
                        "(anonymous namespace)::recorder_emit_event(void*, "
                        "coffee_shot_event_t const*, unsigned long*)")
        selected = _select_symbol([mutable], "recorder_emit_event",
                                  _is_recorder_emit_event_symbol)
        self.assertEqual(selected, mutable)
        with self.assertRaisesRegex(RuntimeError, "expected one recorder_emit_event symbol"):
            _select_symbol([legacy_const], "recorder_emit_event",
                           _is_recorder_emit_event_symbol)

    def test_start_shot_deliver_accepts_direct_or_verified_adjacent_literal_call(self):
        caller = (0x1000, 0x40, "CoffeeShotRecorder::start_shot(unsigned long long)")
        callee = (0x2000, 0x30,
                  "CoffeeShotRecorder::deliver(coffee_shot_event_t*, unsigned long*)")
        self.assertEqual(_require_direct_or_adjacent_literal_call(
            [("call8", callee[2])], "", caller, callee), 1)

        literal_call = """
00001000 <start_shot>:
    1000: fc3b81 l32r a8, 3010 <literal_pool> (2000 <CoffeeShotRecorder::deliver(coffee_shot_event_t*, unsigned long*)>)
    1003: 0008e0 callx8 a8
"""
        self.assertEqual(_adjacent_literal_call_count(literal_call, callee), 1)
        self.assertEqual(_adjacent_literal_call_count(
            literal_call.replace("1003:", "1005:"), callee), 0)
        self.assertEqual(_require_direct_or_adjacent_literal_call(
            [], literal_call, caller, callee), 1)

    def test_start_shot_literal_call_rejects_unrelated_and_clobbered_targets(self):
        caller = (0x1000, 0x40, "CoffeeShotRecorder::start_shot(unsigned long long)")
        callee = (0x2000, 0x30,
                  "CoffeeShotRecorder::deliver(coffee_shot_event_t*, unsigned long*)")
        unrelated = """
00001000 <start_shot>:
    1000: fc3b81 l32r a8, 3010 <literal_pool> (3000 <Other::deliver()>)
    1003: 0008e0 callx8 a8
"""
        clobbered = """
00001000 <start_shot>:
    1000: fc3b81 l32r a8, 3010 <literal_pool> (2000 <CoffeeShotRecorder::deliver(coffee_shot_event_t*, unsigned long*)>)
    1003: 0a9d mov.n a8, a9
    1005: 0008e0 callx8 a8
"""
        wrong_register = """
00001000 <start_shot>:
    1000: fc3b81 l32r a8, 3010 <literal_pool> (2000 <CoffeeShotRecorder::deliver(coffee_shot_event_t*, unsigned long*)>)
    1003: 0008e0 callx8 a9
"""
        self.assertEqual(_adjacent_literal_call_count(unrelated, callee), 0)
        self.assertEqual(_adjacent_literal_call_count(clobbered, callee), 0)
        self.assertEqual(_adjacent_literal_call_count(wrong_register, callee), 0)
        with self.assertRaisesRegex(RuntimeError, "verified literal call edge missing"):
            _require_direct_or_adjacent_literal_call(
                [], unrelated, caller, callee)
        with self.assertRaisesRegex(RuntimeError, "verified literal call edge missing"):
            _require_direct_or_adjacent_literal_call(
                [], clobbered, caller, callee)

    def test_deliver_emitter_call_requires_this_alias_exact_field_and_unclobbered_register(self):
        owner = (0x5000, 0x50,
                 "CoffeeShotRecorder::deliver(coffee_shot_event_t*, unsigned long long*)")
        actual_shape = """
00005000 <deliver>:
    5000: 006136 entry a1, 48
    5003: 090c movi.n a9, 0
    5005: 0199 s32i.n a9, a1, 0
    5007: 028d mov.n a8, a2
    5009: 020c movi.n a2, 0
    500b: d39c beqz.n a3, 5040 <deliver+0x40>
    500d: 0898 l32i.n a9, a8, 0
    500f: 798c beqz.n a9, 5020 <deliver+0x20>
    5011: 18a8 l32i.n a10, a8, 4
    5013: 01cd mov.n a12, a1
    5015: 03bd mov.n a11, a3
    5017: 0009e0 callx8 a9
"""
        self.assertTrue(_has_emitter_field_call(actual_shape, owner))

        unrelated_object = actual_shape.replace(
            "mov.n a8, a2", "mov.n a8, a4")
        overwritten_alias = actual_shape.replace(
            "mov.n a8, a2", "mov.n a8, a2\n    5008: 090c movi.n a8, 0")
        overwritten_callback = actual_shape.replace(
            "l32i.n a10, a8, 4",
            "movi.n a9, 0\n    5011: 18a8 l32i.n a10, a8, 4")
        ambiguous_branch = actual_shape.replace(
            "beqz.n a9, 5020 <deliver+0x20>",
            "bnez.n a3, 5017 <deliver+0x17>")
        self.assertFalse(_has_emitter_field_call(unrelated_object, owner))
        self.assertFalse(_has_emitter_field_call(overwritten_alias, owner))
        self.assertFalse(_has_emitter_field_call(overwritten_callback, owner))
        self.assertFalse(_has_emitter_field_call(ambiguous_branch, owner))

    def test_deliver_accepts_saved_this_across_compiled_sequence_bookkeeping(self):
        # Exact disassembly from build 20261107185901. Delivery checks a shot
        # identity before invoking emit_; a7 retains `this` across strcmp.
        actual = (Path(__file__).parent / "fixtures" /
                  "telemetry-deliver-20261107185901.asm").read_text()
        owner = (0x420435e4, 0x7b, "CoffeeShotRecorder::deliver")
        self.assertTrue(_has_emitter_field_call(actual, owner))
        for old, new in (
            ("mov.n\ta7, a2", "mov.n\ta7, a4"),
            ("l32i.n\ta8, a7, 0", "l32i.n\ta8, a7, 4"),
            ("l32i.n\ta10, a7, 4", "movi.n\ta8, 0"),
            ("42043630 <CoffeeShotRecorder::deliver", "4204363b <CoffeeShotRecorder::deliver"),
        ):
            with self.subTest(change=new):
                self.assertIn(old, actual)
                self.assertFalse(_has_emitter_field_call(actual.replace(old, new), owner))


if __name__ == "__main__":
    unittest.main()
