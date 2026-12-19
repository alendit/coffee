"""Host checks for Xtensa stack frames and owner-path selectors."""
import unittest
from tools.native_source import read_native_source
from unittest import mock

from tools.check_storage_startup_stack import (
    CALL_EDGES,
    COMPILED_FRAME_BUDGETS,
    FUNCTION_MATCHERS,
    RESOURCE_HISTORY_APPEND_PATHS,
    RESOURCE_HISTORY_CATALOG_PATH,
    SHOT_STORE,
    STARTUP_PATH,
    RETRY_MOUNT_PATH,
    SHOT_EVENT_SQL_PATHS,
    SHOT_LOSS_PATHS,
    STAGING_PREPARE_PATH,
    SHOT_STORE_SQL_PREPARE_PATH,
    SHOT_THERMAL_FIT_PATHS,
    _check_source_invariants,
    _frame_budget_failures,
    _usb_ota_poc_nvs_initialization_depths,
    _update_storage_depths, rust_stack,
    _journal_decode_depth,
    _journal_guarded_depth,
    _resource_history_guarded_depth,
    _shot_event_owner_depth,
    _shot_loss_owner_depth,
    _shot_query_owner_depth,
    _parse_indirect_call_targets,
    _compiled_frame,
    _extract_compiled_frame,
    _parse_symbols,
    _select_symbol,
    _select_symbols,
    _source_callers,
    _source_call_locations_for_edge,
    _source_function_call_locations,
    _debug_line_addresses,
    _source_line_direct_edges,
    _require_direct_call_edge,
    _compiled_call_edges,
)
from tools.data_plane_source import read_data_plane_source, read_data_plane_units
from tools.native_source import read_native_source, read_native_units


class StorageStartupStackSymbolTests(unittest.TestCase):
    def test_production_source_passes_the_elf_source_preflight(self):
        source = read_data_plane_source("storage", "ota")
        shot_store_source = read_native_source(SHOT_STORE)

        self.assertEqual(_check_source_invariants(source, shot_store_source),
                         (8192, 2048))


class StorageStartupStackSwitchEdgeTests(unittest.TestCase):
    def test_debug_line_fallback_finds_ota_worker_call(self):
        units = read_data_plane_units("storage", "ota")
        locations = _source_function_call_locations(
            units, "bool process_ota_command(",
            "coffee_receive_execute")
        self.assertEqual(len(locations), 1)
        source_name, source_line = locations[0]
        self.assertNotEqual(source_name, "data_plane.cpp")
        debug_lines = "%s %d 0x1000 0 stmt\n" % (source_name, source_line)
        symbol = (0x1000, 0x100, "process_ota_command")
        edge = ("call8", "coffee_receive_execute")
        with mock.patch("tools.check_storage_startup_stack._direct_edges",
                        return_value=(edge,)):
            edges = _source_line_direct_edges(None, None, symbol,
                debug_lines, source_name, (source_line,))
        _require_direct_call_edge("process_ota_command",
                                  "coffee_receive_execute", edges)
        wrong_file = "data_plane.cpp %d 0x1000 0 stmt\n" % source_line
        with mock.patch("tools.check_storage_startup_stack._direct_edges",
                        return_value=(edge,)):
            wrong_mapping = _source_line_direct_edges(
                None, None, symbol, wrong_file, source_name, (source_line,))
        self.assertEqual(wrong_mapping, ())

    def test_stack_fallback_uses_actual_update_unit_mapping(self):
        source_units = dict(read_data_plane_units("storage", "ota"))
        source_units.update(read_native_units(SHOT_STORE))
        for entries in _source_callers().values():
            for source_name, _signature in entries:
                self.assertIn(source_name, source_units)
        locations = _source_call_locations_for_edge(
            source_units, "process_ota_command", "coffee_receive_execute")
        self.assertTrue(locations)
        self.assertTrue(all(name == "data_plane_ota_processing.inc.hpp"
                            for name, _line in locations))
        source_name, source_line = locations[0]
        debug_lines = "%s %d 0x1000 0 stmt\n" % (source_name, source_line)
        mapped = _debug_line_addresses(debug_lines, source_name,
                                       (source_line,), 0x1000, 0x1100)
        wrong_file = _debug_line_addresses(
            "data_plane.cpp %d 0x1000 0 stmt\n" % source_line,
            source_name, (source_line,), 0x1000, 0x1100)
        self.assertEqual(mapped, (0x1000,))
        self.assertEqual(wrong_file, ())

    def test_missing_ota_worker_call_still_fails(self):
        units = read_data_plane_units("storage", "ota")
        locations = _source_function_call_locations(
            units, "bool process_ota_command(",
            "coffee_receive_execute")
        source_name, source_line = locations[0]
        debug_lines = "%s %d 0x1000 0 stmt\n" % (source_name, source_line)
        symbol = (0x1000, 0x100, "process_ota_command")
        with mock.patch("tools.check_storage_startup_stack._direct_edges",
                        return_value=()):
            edges = _source_line_direct_edges(None, None, symbol,
                debug_lines, source_name, (source_line,))
        with self.assertRaisesRegex(RuntimeError,
                "compiled direct call edge missing: process_ota_command -> "):
            _require_direct_call_edge("process_ota_command",
                                      "coffee_receive_execute", edges)

    def test_source_preflight_rejects_an_unprotected_storage_helper(self):
        source = read_native_source("data_plane.cpp")
        broken_source = source.replace(
            "__attribute__((noinline))\nbool storage_capture(",
            "bool storage_capture(", 1)
        self.assertNotEqual(source, broken_source)

        with self.assertRaisesRegex(
                RuntimeError, "storage queue scratch must remain in noinline helpers"):
            _check_source_invariants(
                broken_source, read_native_source(SHOT_STORE))

    def test_resource_writer_uses_checked_frames_and_existing_storage_owner(self):
        source = read_native_source("data_plane.cpp")
        _check_source_invariants(source, read_native_source(SHOT_STORE))
        for edge in (
                ("storage_cycle", "storage_task_resource_history_batch"),
                ("storage_task_resource_history_batch",
                 "coffee_resource_history_append"),
                ("coffee_resource_history_append", "resource_recover_partial_tail"),
                ("resource_recover_partial_tail", "resource_sync_and_close"),
                ("storage_task_resource_history_batch", "refresh_catalog")):
            self.assertIn(edge, CALL_EDGES)

        frames = dict(COMPILED_FRAME_BUDGETS)
        frames.update({
            "storage_task_resource_history_batch": 128,
            "coffee_resource_history_append": 320,
            "resource_recover_partial_tail": 128,
            "resource_file_size": 64,
            "resource_rotate_current": 64,
            "resource_sync_and_close": 64,
            "refresh_catalog": 1024,
        })
        depth = _resource_history_guarded_depth(frames, 128)
        self.assertEqual(depth, 4352)
        self.assertLessEqual(depth, 8192 - 2048)
        self.assertEqual(RESOURCE_HISTORY_APPEND_PATHS[1], (
            "storage_task_resource_history_batch", "coffee_resource_history_append",
            "resource_recover_partial_tail", "resource_sync_and_close"))
        self.assertEqual(RESOURCE_HISTORY_CATALOG_PATH,
                         ("storage_task_resource_history_batch", "refresh_catalog"))

        broken = source.replace(
            'coffee_resource_history_append(kLogDirectory, buffer->line,',
            'coffee_resource_history_append(kLogDirectory, nullptr,', 1)
        with self.assertRaisesRegex(RuntimeError,
                                    "resource-history storage batch"):
            _check_source_invariants(broken, read_native_source(SHOT_STORE))

    def test_temp_and_cached_sql_paths_use_current_owner_frames(self):
        paths = (SHOT_EVENT_SQL_PATHS + SHOT_THERMAL_FIT_PATHS +
                 SHOT_LOSS_PATHS + (STAGING_PREPARE_PATH,))
        frames = {name: 1 for path in paths for name in path}
        frames.update({
            "storage_shot_service": 1,
            "storage_shot_event": 2,
            "coffee_storage_take": 2,
            "coffee_storage_deliver": 3,
            "storage_shot_loss": 2,
            "recover_delivery": 4,
            "report_delivery": 5,
            "coffee_storage_health": 6,
            "coffee_db_apply": 192,
            "sqlite3_step": 21,
            "sqlite3_prepare_v2": 23,
            "sqlite3LockAndPrepare": 24,
            "sqlite3Prepare": 25,
            "sqlite3RunParser": 26,
            "sqlite3Parser": 27,
            "sqlite3Pragma": 28,
            "set_shot_store_health": 29,
        })
        steady_outer_depth = 23
        event_sql = _shot_event_owner_depth(frames, steady_outer_depth)
        loss_discard = _shot_loss_owner_depth(frames, steady_outer_depth)
        staging_prepare = sum(frames[name] for name in STAGING_PREPARE_PATH)
        frames.update(storage_shot_query=32, coffee_db_query=832, coffee_debug_store=272)
        query = _shot_query_owner_depth(frames, steady_outer_depth)
        self.assertEqual(query, 23 + 1 + 32 + 832 + 23 + 24 + 25 + 26 + 27 + 28)
        owner = max(event_sql, loss_discard, query)
        self.assertGreater(staging_prepare, frames["sqlite3Parser"])
        self.assertLess(owner, 8192 - 2048)

    def test_adjacent_indirect_edges_reject_intervening_register_clobbers(self):
        literal = "    1000: fc3b81 l32r a8, 3010 <pool> (2000 <read>)\n"
        call = "    1003: 0008e0 callx8 a8\n"
        self.assertEqual(_parse_indirect_call_targets(
            literal + call, adjacent_only=True), ["read"])
        self.assertEqual(_parse_indirect_call_targets(
            literal + "    1002: 0a8d mov.n a8, a10\n" + call,
            adjacent_only=True), [])
        self.assertEqual(_parse_indirect_call_targets(
            literal +
            "    1002: fc3981 l32r a9, 3020 <pool> (3000 <other>)\n" +
            call, adjacent_only=True), [])
        self.assertEqual(_parse_indirect_call_targets(
            literal + call.replace("callx8 a8", "callx8 a9"),
            adjacent_only=True), [])

    def test_actual_ota_receiver_call_is_recognized_without_a_direct_call(self):
        # Candidate 20261105122901: the old direct-only gate rejected this call.
        disassembly = """
42032662: fc2581 l32r a8, 420316f8 <_ZL29coffee_pump_strength_end_shotP28coffee_pump_strength_state_tPKcm$constprop$0+0x1b4> (420a69b8 <coffee_network_stream_start>)
42032665: 0008e0 callx8 a8
"""
        with mock.patch("tools.check_storage_startup_stack._run",
                        return_value=disassembly):
            edges = _compiled_call_edges(None, None, (0x42032662, 6, "router"))
        self.assertIn(("callx8", "coffee_network_stream_start"), edges)

    def test_frame_budgets_and_call_edges_have_compiled_symbol_matchers(self):
        matcher_names = set(FUNCTION_MATCHERS)
        self.assertLessEqual(set(COMPILED_FRAME_BUDGETS), matcher_names)
        edge_names = {name for edge in CALL_EDGES for name in edge}
        self.assertLessEqual(edge_names, matcher_names)

    def test_close_fit_charges_worker_and_sql_vm_after_event_returns(self):
        frames = {name: 0 for path in SHOT_EVENT_SQL_PATHS +
                  SHOT_THERMAL_FIT_PATHS for name in path}
        frames.update({
            "storage_shot_service": 32,
            "storage_shot_event": 32,
            "coffee_storage_take": 2,
            "coffee_storage_deliver": 64,
            "coffee_db_fit_next": 150,
            "sqlite3_step": 112,
        })
        self.assertEqual(_shot_event_owner_depth(frames, 112), 406)

    def test_update_storage_paths_include_candidate_reuse_and_keep_stack_reserve(self):
        frames = dict.fromkeys(rust_stack.SLOT_DRIVERS, 32)
        frames.update(coffee_receive_execute=464, coffee_slot_read=64,
                      coffee_slot_hash_update=48, coffee_stage_read=80)
        depths = _update_storage_depths((96, 48), frames)
        self.assertEqual(depths, {"update worker": 3760})
        self.assertLessEqual(max(depths.values()), 8192 - 2048)

        for key in ("coffee_receive_execute", "coffee_slot_write", "coffee_slot_read", "coffee_stage_read",
                    *rust_stack.JOURNAL_READ, *rust_stack.JOURNAL_WRITE):
            large = dict(frames)
            large[key] += 3000
            oversized = _update_storage_depths((96, 48), large)
            self.assertGreater(oversized["update worker"], 8192 - 2048)

    def test_poc_nvs_path_is_separate_from_initializer_sql_path(self):
        frames = {
            "initialize_storage": 256,
            "coffee_update_mount": 384,
        }
        depths = _usb_ota_poc_nvs_initialization_depths(32, 96, frames)
        self.assertEqual(depths, {
            "POC NVS cold startup": 3744,
            "POC NVS mount retry": 3808,
        })
        self.assertNotIn("coffee_update_mount", STARTUP_PATH)
        self.assertNotIn("coffee_update_mount", RETRY_MOUNT_PATH)
        self.assertLessEqual(max(depths.values()), 8192 - 2048)

    def test_indirect_call_parser_keeps_inlined_poc_writer_dependencies(self):
        disassembly = """
42026ee4: ef5e81 l32r a8, 42022c5c <fwrite>
42026ee7: 0008e0 callx8 a8
42026ef7: b8c681 l32r a8, 42015210 <mbedtls_sha256_update>
42026efa: 0008e0 callx8 a8
"""
        self.assertEqual(_parse_indirect_call_targets(disassembly),
                         ["fwrite", "mbedtls_sha256_update"])

    def test_selected_frame_guard_rejects_baseline_five_kib_binding_frames(self):
        frames = dict(COMPILED_FRAME_BUDGETS)
        frames.update({
            "coffee_uart_log_files": 928,
            "coffee_uart_recipe_selected": 1088,
            "coffee_uart_control_poll": 1648,
        })
        self.assertEqual(
            _frame_budget_failures(frames),
            (("coffee_uart_log_files", 928, 512),
             ("coffee_uart_recipe_selected", 1088, 512),
             ("coffee_uart_control_poll", 1648, 512)))

    def test_selected_frame_guard_accepts_reduced_binding_and_query_frames(self):
        frames = dict(COMPILED_FRAME_BUDGETS)
        frames.update({
            "coffee_uart_log_files": 128,
            "coffee_uart_recipe_selected": 160,
            "coffee_uart_control_poll": 192,
        })
        self.assertEqual(_frame_budget_failures(frames), ())

    def test_loss_delivery_charges_both_routes_and_error_reporting(self):
        frames = {name: 0 for path in SHOT_LOSS_PATHS for name in path}
        frames.update(storage_shot_service=32, storage_shot_event=64,
                      storage_shot_loss=32, coffee_storage_deliver=80,
                      recover_delivery=32, report_delivery=48,
                      coffee_storage_health=32, set_shot_store_health=112)
        self.assertEqual(_shot_loss_owner_depth(frames, 16), 416)
        frames["storage_shot_loss"] = 96
        frames["coffee_db_apply"] = 256
        self.assertEqual(_shot_loss_owner_depth(frames, 16), 512)

    def test_resource_file_size_constprop_and_demangled_symbols_are_selected(self):
        emitted = (
            "42038328 0000005c t "
            "_ZN12_GLOBAL__N_126resource_history_file_sizeEPKcPy$constprop$0\n")
        ordinary = (
            "42038328 0000005c t "
            "(anonymous namespace)::resource_history_file_size(char const*, unsigned long long*)\n")
        for nm_output in (emitted, ordinary):
            selected = _select_symbol(_parse_symbols(nm_output),
                                      "resource_file_size")
            self.assertEqual(selected[:2], (0x42038328, 0x5c))
            self.assertIn("resource_history_file_size", selected[2])

    def test_primary_frame_extraction_preserves_helper_path_frame(self):
        frames = {0x4201ed64: {352}}
        selected_symbol = (0x4201ed64, 0x1da, "storage_capture")
        self.assertEqual(
            _extract_compiled_frame(frames, selected_symbol[0], "selected"),
            352)
        self.assertEqual(_compiled_frame(
            frames, selected_symbol, "storage_capture"), 352)
        self.assertEqual(frames[0x4201ed64], {352})

    def test_record_validation_is_nested_beneath_journal_selection(self):
        self.assertEqual(_journal_decode_depth(32, 32, 32, 32), 96)
        # A larger selector still keeps the validator and CRC live beneath it.
        self.assertEqual(_journal_decode_depth(32, 128, 32, 32), 192)


if __name__ == "__main__":
    unittest.main()
