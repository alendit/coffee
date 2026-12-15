"""Focused host checks for the telemetry compiled-stack witness."""
import unittest
from tools.check_platform_stack import Frame
from tools.check_rust_stack import calls
from tools.check_telemetry_stack import (
    _adjacent_literal_call_count,
    _require_direct_call,
    _require_direct_or_adjacent_literal_call,
    _select_symbol,
)
from tools.data_plane_source import read_data_plane_source


class TelemetryStackPathTests(unittest.TestCase):
    def test_att_length_spill_needs_a_real_seventh_argument(self):
        # The linked ATT routine saves the seventh argument in its own
        # incoming slot. A write one word higher escapes that contract.
        find = "ble_att_clt_tx_find_type_value"
        def verify(body, name, size, stack, address):
            context = Frame(name, set(), {}, {0x420e5028: {"stack_arg0": True}})
            return calls(body, address, size, stack, name, platform=context)

        caller = """420e2763: 008136 entry a1, 64
420e2766: 01a9 s32i.n a10, a1, 0
420e2768: 028b65 call8 420e5028 <ble_att_clt_tx_find_type_value>
420e276b: f01d retw.n"""
        self.assertEqual(verify(caller, "caller", 10, 64, 0x420e2763), {0x420e5028})
        with self.assertRaises(ValueError):
            verify(caller.replace("a1, 0", "a1, 4"), "caller", 10, 64, 0x420e2763)
        callee = """420e5028: 006136 entry a1, 48
420e502b: c199 s32i.n a9, a1, 48
420e502d: f01d retw.n"""
        self.assertFalse(verify(callee, find, 7, 48, 0x420e5028))
        with self.assertRaises(ValueError):
            verify(callee.replace("a9, a1, 48", "a9, a1, 52"), find, 7, 48, 0x420e5028)
        with self.assertRaises(ValueError):
            verify(callee, "ordinary", 7, 48, 0x420e5028)

    def test_trace_packet_length_requires_its_own_caller_slot(self):
        context = Frame("caller", set(), {}, {0x420af5b4: {"stack_arg8": True}})
        caller = """420af0c6: 00c136 entry a1, 96
420af0c9: 2139 s32i.n a3, a1, 8
420af0cb: 004ea5 call8 420af5b4 <coffee_scale_att_trace_reserve_packet>
420af0ce: f01d retw.n"""
        def verify(body):
            return calls(body, 0x420af0c6, 10, 96, "caller", platform=context)

        self.assertEqual(verify(caller), {0x420af5b4})
        with self.assertRaises(ValueError):
            verify(caller.replace("a1, 8", "a1, 0"))
        with self.assertRaises(ValueError):
            verify(caller.replace("s32i.n", "s16i"))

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
                      task_call("coffee_storage_task", "coffee_storage"))
        self.assertIn("tskIDLE_PRIORITY + 5, &s_telemetry_task",
                      task_call("coffee_telemetry_task", "coffee_telemetry"))
        self.assertIn("tskIDLE_PRIORITY + 2, &s_touch_task",
                      task_call("coffee_touch_task", "coffee_touch"))
        self.assertIn("tskIDLE_PRIORITY + 2, &s_display_task",
                      task_call("coffee_display_task", "coffee_display"))
        self.assertIn("tskIDLE_PRIORITY + 2,\n            &pump_task",
                      task_call("coffee_pump_task", "coffee_pump_strength"))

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
