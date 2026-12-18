"""Host checks for Xtensa stack frames and owner-path selectors."""
import unittest
from tools.native_source import read_native_source
from unittest import mock

from tools.check_storage_startup_stack import (
    CALL_EDGES,
    COMPILED_FRAME_BUDGETS,
    FUNCTION_MATCHERS,
    OPTIONAL_COMPILED_FRAME_BUDGETS,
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
    _is_process_ota_dispatcher_symbol,
    _journal_decode_depth,
    _journal_guarded_depth,
    _resource_history_guarded_depth,
    _shot_event_owner_depth,
    _shot_loss_owner_depth,
    _shot_owner_depth,
    _parse_indirect_call_targets,
    _initializer_call_edges,
    _initializer_path,
    _initializer_part_frame_failure,
    _is_initialize_storage_part_symbol,
    _compiled_frame,
    _extract_compiled_frame,
    _parse_symbols,
    _select_symbol,
    _select_optional_symbol,
    _select_symbols,
    _source_call_lines,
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
    def test_debug_line_fallback_finds_storage_query_call(self):
        units = read_data_plane_units("storage", "ota")
        locations = _source_function_call_locations(
            units, "void process_shot_request(",
            "coffee_db_query")
        self.assertEqual(len(locations), 1)
        source_name, source_line = locations[0]
        self.assertNotEqual(source_name, "data_plane.cpp")
        debug_lines = "%s %d 0x1000 0 stmt\n" % (source_name, source_line)
        symbol = (0x1000, 0x100, "process_shot_request")
        edge = ("call8", "coffee_db_query")
        with mock.patch("tools.check_storage_startup_stack._direct_edges",
                        return_value=(edge,)):
            edges = _source_line_direct_edges(None, None, symbol,
                debug_lines, source_name, (source_line,))
        _require_direct_call_edge("process_shot_request",
                                  "coffee_db_query", edges)
        wrong_file = "data_plane.cpp %d 0x1000 0 stmt\n" % source_line
        with mock.patch("tools.check_storage_startup_stack._direct_edges",
                        return_value=(edge,)):
            wrong_mapping = _source_line_direct_edges(
                None, None, symbol, wrong_file, source_name, (source_line,))
        self.assertEqual(wrong_mapping, ())

    def test_stack_fallback_uses_actual_shot_store_unit_mapping(self):
        source_units = dict(read_data_plane_units("storage", "ota"))
        source_units.update(read_native_units(SHOT_STORE))
        for entries in _source_callers().values():
            for source_name, _signature in entries:
                self.assertIn(source_name, source_units)
        locations = _source_call_locations_for_edge(
            source_units, "coffee_shot_store_open", "coffee_db_open")
        self.assertTrue(locations)
        self.assertTrue(all(name == "shot_store_lifecycle.inc.hpp"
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

    def test_missing_storage_query_call_still_fails(self):
        units = read_data_plane_units("storage", "ota")
        locations = _source_function_call_locations(
            units, "void process_shot_request(",
            "coffee_db_query")
        source_name, source_line = locations[0]
        debug_lines = "%s %d 0x1000 0 stmt\n" % (source_name, source_line)
        symbol = (0x1000, 0x100, "process_shot_request")
        with mock.patch("tools.check_storage_startup_stack._direct_edges",
                        return_value=()):
            edges = _source_line_direct_edges(None, None, symbol,
                debug_lines, source_name, (source_line,))
        with self.assertRaisesRegex(RuntimeError,
                "compiled direct call edge missing: process_shot_request -> "):
            _require_direct_call_edge("process_shot_request",
                                      "coffee_db_query", edges)

    def test_poc_nvs_temporaries_are_isolated_from_sql_startup(self):
        source = read_native_source("data_plane.cpp")
        helper_signature = (
            "coffee_usb_ota_poc_lookup_t load_usb_ota_poc_state_and_diagnostics(")
        helper_start = source.index(helper_signature)
        initialize_start = source.index("bool initialize_storage(")
        helper = source[helper_start:initialize_start]
        initialize_end = source.index("void shot_store_failed(", initialize_start)
        initialize = source[initialize_start:initialize_end]
        self.assertIn("__attribute__((noinline))", source[helper_start - 80:helper_start])
        self.assertIn("coffee_usb_ota_poc_nvs_load(&poc_record)", helper)
        self.assertIn("coffee_usb_ota_poc_nvs_diagnostics_read(&poc_diagnostics)",
                      helper)
        self.assertIn("load_usb_ota_poc_state_and_diagnostics()", initialize)
        self.assertNotIn("coffee_usb_ota_poc_record_t poc_record", initialize)
        self.assertNotIn("coffee_usb_ota_poc_diagnostics_t poc_diagnostics", initialize)
        self.assertLess(initialize.index("load_usb_ota_poc_state_and_diagnostics()"),
                        initialize.index("initialize_shot_store("))

        broken_source = source.replace(
            "__attribute__((noinline))\ncoffee_usb_ota_poc_lookup_t "
            "load_usb_ota_poc_state_and_diagnostics(",
            "coffee_usb_ota_poc_lookup_t load_usb_ota_poc_state_and_diagnostics(",
            1)
        self.assertNotEqual(source, broken_source)
        with self.assertRaisesRegex(
                RuntimeError, "POC NVS record temporaries must return before SQL"):
            _check_source_invariants(
                broken_source, read_native_source(SHOT_STORE))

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
                ("storage_service", "storage_task_resource_history_batch"),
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

    def test_source_preflight_rejects_scratch_added_to_storage_service(self):
        source = read_native_source("data_plane.cpp")
        loop = source.index("void storage_service(")
        start = source.index("switch (turn.op) {", loop)
        broken_source = source[:start] + "coffee_capture_record_t record = {};\n" + source[start:]
        self.assertNotEqual(source, broken_source)

        with self.assertRaisesRegex(
                RuntimeError, "large storage scratch remains in storage_service"):
            _check_source_invariants(
                broken_source, read_native_source(SHOT_STORE))

    def test_temp_and_cached_sql_paths_use_current_owner_frames(self):
        paths = (SHOT_EVENT_SQL_PATHS + SHOT_THERMAL_FIT_PATHS +
                 SHOT_LOSS_PATHS + (STAGING_PREPARE_PATH,))
        frames = {name: 1 for path in paths for name in path}
        frames.update({
            "storage_shot_service": 1,
            "storage_shot_event": 2,
            "process_shot_store_event": 3,
            "storage_shot_loss": 2,
            "process_shot_loss_latch": 3,
            "process_shot_loss_snapshot": 4,
            "coffee_shot_store_apply_event": 5,
            "coffee_shot_store_apply_loss": 6,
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
        owner = _shot_owner_depth(frames, steady_outer_depth, 17, 18)
        self.assertEqual(owner, max(event_sql, loss_discard, 17, 18))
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
        self.assertLessEqual(set(OPTIONAL_COMPILED_FRAME_BUDGETS), matcher_names)
        edge_names = {name for edge in CALL_EDGES for name in edge}
        self.assertLessEqual(edge_names, matcher_names)

    def test_close_fit_charges_worker_and_sql_vm_after_event_returns(self):
        frames = {name: 0 for path in SHOT_EVENT_SQL_PATHS +
                  SHOT_THERMAL_FIT_PATHS for name in path}
        frames.update({
            "storage_shot_service": 32,
            "storage_shot_event": 32,
            "process_shot_store_event": 64,
            "temperature_fit_after_close": 100,
            "coffee_db_fit_next": 50,
            "sqlite3_step": 112,
        })
        self.assertEqual(_shot_event_owner_depth(frames, 112), 406)

    def test_initializer_partial_inline_and_isra_symbols_are_selected(self):
        symbols = _parse_symbols(
            "42025474 000001fd t (anonymous namespace)::initialize_storage(bool)\n"
            "42025318 00000121 t _ZN12_GLOBAL__N_118initialize_storageEb$part$0\n"
            "42025200 00000140 t (anonymous namespace)::load_usb_ota_poc_state_and_diagnostics()\n"
            "4202513c 000001c2 t _ZN12_GLOBAL__N_121initialize_shot_storeER11ShotStorageb$isra$0\n"
            "42024f30 00000040 t (anonymous namespace)::initialize_shot_store(ShotStorage&, bool)"
            "::{lambda(char const*)#1}::operator()(char const*) const\n")
        self.assertEqual(_select_symbol(symbols, "initialize_storage")[0],
                         0x42025474)
        part = _select_optional_symbol(symbols,
                                       _is_initialize_storage_part_symbol)
        self.assertEqual(part[0], 0x42025318)
        self.assertEqual(_select_symbol(
            symbols, "load_usb_ota_poc_state_and_diagnostics")[0], 0x42025200)
        self.assertEqual(_select_symbol(symbols, "initialize_shot_store")[0],
                         0x4202513c)
        self.assertEqual(_initializer_call_edges(True), (
            ("initialize_storage", "initialize_storage_part"),
            ("initialize_storage_part", "load_usb_ota_poc_state_and_diagnostics"),
            ("initialize_storage_part", "load_ota_record"),
            ("initialize_storage_part", "refresh_catalog"),
            ("initialize_storage_part", "initialize_shot_store"),
        ))
        self.assertEqual(_initializer_call_edges(False), (
            ("initialize_storage", "load_usb_ota_poc_state_and_diagnostics"),
            ("initialize_storage", "load_ota_record"),
            ("initialize_storage", "refresh_catalog"),
            ("initialize_storage", "initialize_shot_store"),
        ))
        self.assertNotIn("initialize_storage_part", _initializer_path(
            STARTUP_PATH, False))
        self.assertIn("initialize_storage_part", _initializer_path(
            STARTUP_PATH, True))
        self.assertIsNone(_initializer_part_frame_failure(512))
        self.assertEqual(_initializer_part_frame_failure(513),
                         ("initialize_storage_part", 513, 512))

    def test_initializer_direct_topology_needs_no_outlined_part(self):
        symbols = _parse_symbols(
            "420253bc 000002bc t (anonymous namespace)::initialize_storage(bool)\n"
            "42022894 00000068 t "
            "(anonymous namespace)::load_usb_ota_poc_state_and_diagnostics()\n")
        self.assertEqual(_select_symbol(symbols, "initialize_storage")[0],
                         0x420253bc)
        self.assertIsNone(_select_optional_symbol(
            symbols, _is_initialize_storage_part_symbol))
        self.assertEqual(_initializer_call_edges(False), (
            ("initialize_storage", "load_usb_ota_poc_state_and_diagnostics"),
            ("initialize_storage", "load_ota_record"),
            ("initialize_storage", "refresh_catalog"),
            ("initialize_storage", "initialize_shot_store"),
        ))
        self.assertNotIn("initialize_storage_part", _initializer_path(
            STARTUP_PATH, False))

    def test_update_storage_paths_include_candidate_reuse_and_keep_stack_reserve(self):
        frames = dict.fromkeys(rust_stack.SLOT_DRIVERS, 32)
        frames.update(coffee_receive_execute=464, coffee_slot_read=64,
                      coffee_slot_hash_update=48, coffee_stage_read=80)
        depths = _update_storage_depths((96, 48), frames)
        self.assertEqual(depths, {"update worker": 3760})
        self.assertLessEqual(max(depths.values()), 8192 - 2048)

        for key in ("coffee_receive_execute", "coffee_slot_write", "coffee_slot_read", "coffee_stage_read"):
            large = dict(frames)
            large[key] += 3000
            oversized = _update_storage_depths((96, 48), large)
            self.assertGreater(oversized["update worker"], 8192 - 2048)

    def test_poc_nvs_path_is_separate_from_initializer_sql_path(self):
        frames = {
            "initialize_storage": 256,
            "load_usb_ota_poc_state_and_diagnostics": 384,
        }
        depths = _usb_ota_poc_nvs_initialization_depths(32, 96, frames)
        self.assertEqual(depths, {
            "POC NVS cold startup": 3744,
            "POC NVS mount retry": 3808,
        })
        self.assertNotIn("load_usb_ota_poc_state_and_diagnostics", STARTUP_PATH)
        self.assertNotIn("load_usb_ota_poc_state_and_diagnostics", RETRY_MOUNT_PATH)
        self.assertLessEqual(max(depths.values()), 8192 - 2048)
        outlined = _usb_ota_poc_nvs_initialization_depths(
            32, 96, frames, initializer_part_frame=64)
        self.assertEqual(outlined["POC NVS mount retry"], 3872)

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

    def test_loss_latch_budget_accepts_exact_elf_and_rejects_growth(self):
        frames = dict(COMPILED_FRAME_BUDGETS)
        frames["process_shot_loss_latch"] = 1584
        self.assertEqual(_frame_budget_failures(frames), ())

        frames["process_shot_loss_latch"] = 1665
        self.assertEqual(
            _frame_budget_failures(frames),
            (("process_shot_loss_latch", 1665, 1664),))

    def test_raw_constprop_dispatcher_clone_is_selected(self):
        nm_output = (
            "4201f9b2 000000ac t "
            "_ZN12_GLOBAL__N_119process_ota_commandERKNS_10OtaCommandEb$constprop$0\n"
        )
        symbols = _parse_symbols(nm_output)
        selected = _select_optional_symbol(
            symbols, _is_process_ota_dispatcher_symbol)
        self.assertIsNotNone(selected)
        self.assertEqual(selected[0], 0x4201f9b2)
        self.assertIn("process_ota_command", selected[2])

    def test_raw_isra_shot_event_clone_is_selected(self):
        # Exact symbol shape from the stamped runtime-disabled ELF. GCC's
        # clone suffix prevents Xtensa nm from demangling this source owner.
        nm_output = (
            "4201f3bc 000000d2 t "
            "_ZN12_GLOBAL__N_124process_shot_store_eventER19coffee_shot_event_t$isra$0\n"
        )
        selected = _select_symbol(
            _parse_symbols(nm_output), "process_shot_store_event")
        self.assertEqual(selected[:2], (0x4201f3bc, 0xd2))
        self.assertIn("process_shot_store_event", selected[2])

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
        selected_symbol = (0x4201ed64, 0x1da,
                           "(anonymous namespace)::storage_capture(StorageFiles&, bool)")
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
