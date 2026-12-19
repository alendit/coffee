"""Host checks for Xtensa stack frames and owner-path selectors."""
import unittest
from unittest import mock

from tools.check_storage_startup_stack import (
    CALL_EDGES,
    COMPILED_FRAME_BUDGETS,
    FUNCTION_MATCHERS,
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
    _select_symbols,
    _compiled_call_edges,
)
from tools.data_plane_source import read_data_plane_source


class StorageStartupStackSymbolTests(unittest.TestCase):
    def test_production_source_passes_the_elf_source_preflight(self):
        source = read_data_plane_source("storage", "ota")

        self.assertEqual(_check_source_invariants(source),
                         (8192, 2048))


class StorageStartupStackSwitchEdgeTests(unittest.TestCase):
    def test_resource_history_charges_retained_frames_before_each_driver(self):
        # The catalog runs after append returns. A large stat frame in
        # rotation can take over as the peak without growing the catalog.
        frames = dict.fromkeys(COMPILED_FRAME_BUDGETS, 32)
        frames.update(resource_drain=96, resource_append=128, refresh_catalog=512)
        self.assertEqual(_resource_history_guarded_depth(frames, 160), 3904)
        frames["resource_rotate"] = 400
        self.assertEqual(_resource_history_guarded_depth(frames, 160), 3920)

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
        depths = _update_storage_depths(144, frames)
        self.assertEqual(depths, {"update worker": 3760})
        self.assertLessEqual(max(depths.values()), 8192 - 2048)

        for key in ("coffee_receive_execute", "coffee_queue_take", "coffee_slot_write", "coffee_slot_read", "coffee_stage_read",
                    *rust_stack.JOURNAL_READ, *rust_stack.JOURNAL_WRITE):
            large = dict(frames)
            large[key] += 3000
            oversized = _update_storage_depths(144, large)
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
