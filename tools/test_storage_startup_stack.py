"""Host checks for Xtensa stack frames and owner-path selectors."""
import unittest
from tools.native_source import read_native_source
from unittest import mock

from tools.check_storage_startup_stack import (
    CALL_EDGES,
    COMPILED_FRAME_BUDGETS,
    FUNCTION_MATCHERS,
    OPTIONAL_COMPILED_FRAME_BUDGETS,
    OTA_TRANSACTION,
    RESOURCE_HISTORY_APPEND_PATHS,
    RESOURCE_HISTORY_CATALOG_PATH,
    SHOT_STORE,
    STARTUP_PATH,
    RETRY_MOUNT_PATH,
    SHOT_EVENT_SQL_PATHS,
    SHOT_LOSS_PATHS,
    STAGING_PREPARE_PATH,
    OTA_JOURNAL_LOAD_INDIRECT_TARGETS,
    SHOT_STORE_SQL_PREPARE_PATH,
    SHOT_THERMAL_FIT_PATHS,
    _check_source_invariants,
    _frame_budget_failures,
    _confirmation_guarded_depth,
    _file_hash_guarded_depth,
    _usb_ota_poc_nvs_initialization_depths,
    _usb_ota_poc_storage_depths,
    _is_process_ota_dispatcher_symbol,
    _journal_decode_depth,
    _journal_guarded_depth,
    _release_scan_guarded_depth,
    _resource_history_guarded_depth,
    _shot_event_owner_depth,
    _shot_loss_owner_depth,
    _shot_owner_depth,
    _shot_query_store_frame,
    _missing_indirect_targets,
    _require_indirect_targets,
    _local_branch_targets,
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
    _source_function_call_lines,
    _source_function_call_locations,
    _debug_line_addresses,
    _source_line_direct_edges,
    _require_direct_call_edge,
    _compiled_call_edges,
)
from tools.data_plane_test_source import data_plane_source_for_test
from tools.data_plane_source import read_data_plane_source, read_data_plane_units
from tools.native_source import read_native_source, read_native_units
from tools.check_telemetry_stack import (
    PUMP_STRENGTH_STATE,
    SHOT_RECORDER,
    _source_failures as _telemetry_source_failures,
)


class StorageStartupStackSymbolTests(unittest.TestCase):
    def test_production_source_passes_the_elf_source_preflight(self):
        source = read_data_plane_source("storage", "ota")
        shot_store_source = read_native_source(SHOT_STORE)

        self.assertEqual(_check_source_invariants(source, shot_store_source),
                         (8192, 2048))

    def test_telemetry_preflight_reads_moved_owner_units(self):
        source = read_data_plane_source("storage", "telemetry", "brew")
        failures = _telemetry_source_failures(
            source, read_native_source(SHOT_RECORDER),
            PUMP_STRENGTH_STATE.read_text(encoding="utf-8"))
        self.assertEqual(failures, [])


class StorageStartupStackSwitchEdgeTests(unittest.TestCase):
    def test_switch_case_debug_line_fallback_finds_recipe_archive_call(self):
        units = read_data_plane_units("storage", "ota")
        locations = _source_function_call_locations(
            units, "void process_shot_request(",
            "coffee_shot_store_recipe_archive")
        self.assertEqual(len(locations), 1)
        source_name, source_line = locations[0]
        self.assertNotEqual(source_name, "data_plane.cpp")
        debug_lines = "%s %d 0x1000 0 stmt\n" % (source_name, source_line)
        symbol = (0x1000, 0x100, "process_shot_request")
        edge = ("call8", "coffee_shot_store_recipe_archive")
        with mock.patch("tools.check_storage_startup_stack._direct_edges",
                        return_value=(edge,)):
            edges = _source_line_direct_edges(None, None, symbol,
                debug_lines, source_name, (source_line,))
        _require_direct_call_edge("process_shot_request",
                                  "coffee_shot_store_recipe_archive", edges)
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
            source_units, "coffee_shot_store_open", "exec_sql")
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

        apply_event = _source_call_locations_for_edge(
            source_units, "coffee_shot_store_apply_event", "admission_finalize")
        self.assertTrue(apply_event)
        self.assertTrue(all(name == "shot_store_event_api.inc.hpp"
                            for name, _line in apply_event))
        commit_calls = _source_call_locations_for_edge(
            source_units, "coffee_shot_store_apply_event", "commit_transaction")
        self.assertTrue(commit_calls)
        self.assertTrue(all(name == "shot_store_admission_events.inc.hpp"
                            for name, _line in commit_calls))

    def test_apply_event_commit_edge_uses_source_debug_lines(self):
        admission_unit = "shot_store_admission_events.inc.hpp"
        source_units = dict(read_native_units(SHOT_STORE))
        source = source_units[admission_unit]
        lines = _source_function_call_lines(source,
            "int admission_finalize(",
            "commit_transaction")
        self.assertTrue(lines)
        debug_lines = "\n".join(
            "%s %d 0x%x 0 stmt" %
            (admission_unit, line, 0x2000 + index * 4)
            for index, line in enumerate(lines))
        symbol = (0x2000, 0x100, "coffee_shot_store_apply_event")
        edge = ("call8", "(anonymous namespace)::commit_transaction(coffee_shot_store_t*)")
        with mock.patch("tools.check_storage_startup_stack._direct_edges",
                        return_value=(edge,)):
            edges = _source_line_direct_edges(None, None, symbol,
                debug_lines, admission_unit, lines)
        _require_direct_call_edge("coffee_shot_store_apply_event",
                                  "commit_transaction", edges)
        with mock.patch("tools.check_storage_startup_stack._direct_edges",
                        return_value=()):
            missing = _source_line_direct_edges(None, None, symbol,
                debug_lines, admission_unit, lines)
        with self.assertRaisesRegex(RuntimeError,
                "compiled direct call edge missing: coffee_shot_store_apply_event -> "):
            _require_direct_call_edge("coffee_shot_store_apply_event",
                                      "commit_transaction", missing)
        wrong_file = "\n".join(
            "shot_store.cpp %d 0x%x 0 stmt" % (line, 0x2000 + index * 4)
            for index, line in enumerate(lines))
        with mock.patch("tools.check_storage_startup_stack._direct_edges",
                        return_value=(edge,)):
            wrong_mapping = _source_line_direct_edges(None, None, symbol,
                wrong_file, admission_unit, lines)
        self.assertEqual(wrong_mapping, ())
        with self.assertRaisesRegex(RuntimeError,
                "compiled direct call edge missing: coffee_shot_store_apply_event -> "):
            _require_direct_call_edge("coffee_shot_store_apply_event",
                                      "commit_transaction", wrong_mapping)

    def test_true_missing_switch_call_still_fails(self):
        units = read_data_plane_units("storage", "ota")
        locations = _source_function_call_locations(
            units, "void process_shot_request(",
            "coffee_shot_store_recipe_archive")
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
                                      "coffee_shot_store_recipe_archive", edges)

    def test_source_preflight_rejects_missing_poc_writer_dispatch(self):
        source = data_plane_source_for_test(__file__, 'test_source_preflight_rejects_missing_poc_writer_dispatch')
        broken_source = source.replace(
            "process_usb_ota_poc_receive_write(command);",
            "process_poc_write_removed(command);", 1)
        self.assertNotEqual(source, broken_source)
        with self.assertRaisesRegex(
                RuntimeError,
                "storage OTA router no longer dispatches "
                "process_usb_ota_poc_receive_write"):
            _check_source_invariants(
                broken_source, read_native_source(SHOT_STORE))

    def test_source_preflight_rejects_missing_poc_http_stream_dispatch(self):
        source = data_plane_source_for_test(__file__, 'test_source_preflight_rejects_missing_poc_http_stream_dispatch')
        broken_source = source.replace(
            "process_usb_ota_poc_http_stream(command, mounted);",
            "process_poc_http_stream_removed(command, mounted);", 1)
        self.assertNotEqual(source, broken_source)
        with self.assertRaisesRegex(
                RuntimeError,
                "storage OTA router no longer dispatches "
                "process_usb_ota_poc_http_stream"):
            _check_source_invariants(
                broken_source, read_native_source(SHOT_STORE))

    def test_poc_nvs_temporaries_are_isolated_from_sql_startup(self):
        source = data_plane_source_for_test(__file__, 'test_poc_nvs_temporaries_are_isolated_from_sql_startup')
        helper_signature = (
            "coffee_usb_ota_poc_lookup_t load_usb_ota_poc_state_and_diagnostics(")
        helper_start = source.index(helper_signature)
        initialize_start = source.index("bool initialize_storage(bool startup_attempt)")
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
        source = data_plane_source_for_test(__file__, 'test_source_preflight_rejects_an_unprotected_storage_helper')
        broken_source = source.replace(
            "__attribute__((noinline))\nuint8_t storage_task_capture_batch(",
            "uint8_t storage_task_capture_batch(", 1)
        self.assertNotEqual(source, broken_source)

        with self.assertRaisesRegex(
                RuntimeError, "storage queue scratch must remain in noinline helpers"):
            _check_source_invariants(
                broken_source, read_native_source(SHOT_STORE))

    def test_resource_writer_uses_checked_frames_and_existing_storage_owner(self):
        source = data_plane_source_for_test(__file__, 'test_resource_writer_uses_checked_frames_and_existing_storage_owner')
        _check_source_invariants(source, read_native_source(SHOT_STORE))
        for edge in (
                ("storage_task_loop", "storage_task_resource_history_batch"),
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

    def test_source_preflight_rejects_scratch_added_to_storage_task_loop(self):
        source = data_plane_source_for_test(__file__, 'test_source_preflight_rejects_scratch_added_to_storage_task_loop')
        loop_signature = (
            "void storage_task_loop(bool mounted, uint64_t retry_at,\n"
            "                       uint64_t flush_deadline) {\n"
            "    for (;;) {")
        loop_with_scratch = loop_signature.replace(
            "    for (;;) {", "    coffee_capture_record_t record = {};\n    for (;;) {")
        broken_source = source.replace(loop_signature, loop_with_scratch, 1)
        self.assertNotEqual(source, broken_source)

        with self.assertRaisesRegex(
                RuntimeError, "large storage scratch remains in storage_task_loop"):
            _check_source_invariants(
                broken_source, read_native_source(SHOT_STORE))

    def test_source_preflight_rejects_missing_candidate_restore_hash_or_release_scan(self):
        source = data_plane_source_for_test(__file__, 'test_source_preflight_rejects_missing_candidate_restore_hash_or_release_scan')
        cases = (
            ("hash_file(candidate_path, command.size_bytes, actual_sha256)",
             "candidate restore no longer hashes the staged candidate"),
            ("ota_file_release_id(candidate_path, command.size_bytes,",
             "candidate restore no longer validates the release marker"),
            ("coffee_ota_find_release_id(read_ota_image_file, &reader",
             "candidate release scan no longer uses the bounded SD reader"),
        )
        for fragment, expected in cases:
            with self.subTest(fragment=fragment):
                broken_source = source.replace(fragment, "removed_candidate_read", 1)
                self.assertNotEqual(source, broken_source)
                with self.assertRaisesRegex(RuntimeError, expected):
                    _check_source_invariants(
                        broken_source, read_native_source(SHOT_STORE))

    def test_source_preflight_rejects_missing_activation_hash_or_backup_verifier(self):
        source = data_plane_source_for_test(__file__, 'test_source_preflight_rejects_missing_activation_hash_or_backup_verifier')
        cases = (
            ("hash_file(candidate_path, candidate_bytes, candidate_digest)",
             "activation no longer revalidates the staged candidate"),
            (".verify_file = verify_ota_file",
             "activation backup verification no longer uses verify_ota_file"),
        )
        for fragment, expected in cases:
            with self.subTest(fragment=fragment):
                broken_source = source.replace(fragment, "removed_activation_read", 1)
                self.assertNotEqual(source, broken_source)
                with self.assertRaisesRegex(RuntimeError, expected):
                    _check_source_invariants(
                        broken_source, read_native_source(SHOT_STORE))

    def test_source_preflight_requires_backup_verification_before_journal_persist(self):
        source = data_plane_source_for_test(__file__, 'test_source_preflight_requires_backup_verification_before_journal_persist')
        transaction_source = OTA_TRANSACTION.read_text(encoding="utf-8")
        broken_transaction = transaction_source.replace(
            "ops->verify_file(context, COFFEE_OTA_IMAGE_BACKUP, &next)",
            "verify_skipped", 1)
        self.assertNotEqual(transaction_source, broken_transaction)
        with self.assertRaisesRegex(
                RuntimeError,
                "backup transaction no longer verifies the image before persistence"):
            _check_source_invariants(
                source, read_native_source(SHOT_STORE),
                broken_transaction)

    def test_source_preflight_keeps_healthy_confirmation_off_backup_hash_path(self):
        source = data_plane_source_for_test(__file__, 'test_source_preflight_keeps_healthy_confirmation_off_backup_hash_path')
        transaction_source = OTA_TRANSACTION.read_text(encoding="utf-8")
        broken_transaction = transaction_source.replace(
            "bool confirming_main =",
            "if (ops->verify_file == NULL) return COFFEE_OTA_RESULT_ERROR;\n"
            "    bool confirming_main =", 1)
        self.assertNotEqual(transaction_source, broken_transaction)
        with self.assertRaisesRegex(
                RuntimeError, "healthy confirmation must not revalidate the SD backup"):
            _check_source_invariants(
                source, read_native_source(SHOT_STORE),
                broken_transaction)

        broken_ops = source.replace(
            "const coffee_ota_ops_t kConfirmOtaOps = {\n"
            "    .persist = persist_ota_record,",
            "const coffee_ota_ops_t kConfirmOtaOps = {\n"
            "    .persist = persist_ota_record,\n"
            "    .verify_file = verify_ota_file,", 1)
        self.assertNotEqual(source, broken_ops)
        with self.assertRaisesRegex(
                RuntimeError, "healthy confirmation must not read the SD backup"):
            _check_source_invariants(
                broken_ops, read_native_source(SHOT_STORE))

    def test_source_preflight_requires_bounded_active_image_copy_frame(self):
        source = data_plane_source_for_test(__file__, 'test_source_preflight_requires_bounded_active_image_copy_frame')
        broken_source = source.replace(
            "__attribute__((noinline))\nbool copy_active_main_to_backup(",
            "bool copy_active_main_to_backup(", 1)
        self.assertNotEqual(source, broken_source)
        with self.assertRaisesRegex(
                RuntimeError, "active-image backup copy must retain its checked stack frame"):
            _check_source_invariants(
                broken_source, read_native_source(SHOT_STORE))

    def test_backup_copy_symbol_selector_ignores_scoped_local_hex_array(self):
        function_name = (
            "(anonymous namespace)::copy_active_main_to_backup("
            "esp_partition_t const*, unsigned long, unsigned long long, "
            "__sFILE*, char*, char*)")
        local_name = function_name + "::hex"
        symbols = _parse_symbols(
            "4201f9b2 00000234 t " + function_name + "\n"
            "42020200 00000011 r " + local_name + "\n")

        self.assertTrue(FUNCTION_MATCHERS["copy_active_main_to_backup"](
            function_name))
        self.assertIn("copy_active_main_to_backup(", local_name)
        self.assertFalse(FUNCTION_MATCHERS["copy_active_main_to_backup"](
            local_name))
        self.assertEqual(_select_symbol(
            symbols, "copy_active_main_to_backup")[2], function_name)

    def test_exact_ota_file_path_budgets_include_nonconfirm_and_reader_frames(self):
        # Exact 20261018133726 ELF frames: storage task+loop=96 B, router=32 B,
        # non-confirm owner=1680 B, hash=208 B, release scanner/callback=64/32 B,
        # set-backup/verify=400/272 B. The observed SD read allowance is 3072 B.
        owner_frames = (96, 32, 1680)
        restore_hash = _file_hash_guarded_depth(owner_frames, 208)
        release_scan = _release_scan_guarded_depth(owner_frames, 64, 32)
        activation_candidate_hash = _file_hash_guarded_depth(owner_frames, 208)
        activation_backup_verify = _file_hash_guarded_depth(
            owner_frames + (400, 272), 208)
        self.assertEqual(restore_hash, 5088)
        self.assertEqual(release_scan, 4976)
        self.assertEqual(activation_candidate_hash, 5088)
        self.assertEqual(activation_backup_verify, 5760)
        self.assertLessEqual(activation_backup_verify, 8192 - 2048)

        # One byte over the derived non-confirm frame ceiling must fail the same
        # exact reserve budget; this guards against accidentally omitting 1680 B.
        over_budget = _file_hash_guarded_depth((96, 32, 2065, 400, 272), 208)
        self.assertEqual(over_budget, 6145)
        self.assertGreater(over_budget, 8192 - 2048)

    def test_inlined_staging_helper_does_not_match_its_local_sql_data(self):
        matcher = FUNCTION_MATCHERS["prepare_staging_statements"]
        actual_function = (
            "(anonymous namespace)::prepare_staging_statements(coffee_shot_store_t*, "
            "(anonymous namespace)::ShotAdmissionState*)")
        local_sql_symbols = (
            "(anonymous namespace)::prepare_staging_statements(coffee_shot_store_t*, "
            "(anonymous namespace)::ShotAdmissionState*)::pressure_sql",
            "(anonymous namespace)::prepare_staging_statements(coffee_shot_store_t*, "
            "(anonymous namespace)::ShotAdmissionState*)::scale_sql",
            "(anonymous namespace)::prepare_staging_statements(coffee_shot_store_t*, "
            "(anonymous namespace)::ShotAdmissionState*)::scale_diagnostics_sql",
        )
        self.assertTrue(matcher(actual_function))
        self.assertTrue(matcher(actual_function + "$constprop$0"))
        self.assertTrue(all(not matcher(name) for name in local_sql_symbols))
        clear_matcher = FUNCTION_MATCHERS["clear_pending_rows"]
        self.assertTrue(clear_matcher(
            "(anonymous namespace)::clear_pending_rows(coffee_shot_store_t*, "
            "char const*)"))
        self.assertFalse(clear_matcher(
            "(anonymous namespace)::clear_pending_rows(coffee_shot_store_t*, "
            "char const*)::operations"))
        nm_output = "\n".join(
            "42010000 %08x r %s" % (index * 0x100, name)
            for index, name in enumerate(local_sql_symbols))
        self.assertIsNone(_select_optional_symbol(
            _parse_symbols(nm_output), matcher))

    def test_temp_and_cached_sql_paths_use_current_owner_frames(self):
        paths = (SHOT_EVENT_SQL_PATHS + SHOT_THERMAL_FIT_PATHS +
                 SHOT_LOSS_PATHS + (STAGING_PREPARE_PATH,))
        frames = {name: 1 for path in paths for name in path}
        frames.update({
            "storage_task_shot_batch": 1,
            "storage_task_shot_event_batch": 2,
            "process_shot_store_event": 3,
            "storage_task_shot_loss_batch": 2,
            "process_shot_loss_latch": 3,
            "process_shot_loss_snapshot": 4,
            "coffee_shot_store_apply_event": 5,
            "coffee_shot_store_apply_loss": 6,
            "admission_finalize": 10,
            "admission_validate_start": 11,
            "apply_pending_event": 12,
            "insert_sample": 13,
            "insert_scale_event": 14,
            "insert_pressure_event": 15,
            "execute_cached_for_shot": 16,
            "execute_cached_for_shot_cadence": 17,
            "read_recipe_by_revision": 19,
            "read_shot_sequence": 20,
            "sqlite3_step": 21,
            "shot_store_prepare": 22,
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
42032662: fc2581 l32r a8, 420316f8 <_ZL29coffee_pump_strength_end_shotP28coffee_pump_strength_state_tPKcm$constprop$0+0x1b4> (420a69b8 <coffee_network_stream_start(int, unsigned char const*, unsigned int, unsigned long)>)
42032665: 0008e0 callx8 a8
"""
        with mock.patch("tools.check_storage_startup_stack._run",
                        return_value=disassembly):
            edges = _compiled_call_edges(None, None, (0x42032662, 6, "router"))
        _require_direct_call_edge("process_ota_command",
                                  "coffee_network_stream_start", edges)
        with self.assertRaises(RuntimeError):
            _require_direct_call_edge("process_ota_command",
                                      "coffee_network_stream_finish", edges)

    def test_frame_budgets_and_call_edges_have_compiled_symbol_matchers(self):
        matcher_names = set(FUNCTION_MATCHERS)
        self.assertLessEqual(set(COMPILED_FRAME_BUDGETS), matcher_names)
        self.assertLessEqual(set(OPTIONAL_COMPILED_FRAME_BUDGETS), matcher_names)
        edge_names = {name for edge in CALL_EDGES for name in edge}
        self.assertLessEqual(edge_names, matcher_names)

    def test_sample_readback_requires_shared_helper_and_counts_its_frame(self):
        required_edges = (
            ("coffee_shot_store_sample_page", "shot_sample_page"),
            ("coffee_shot_store_recording_sample_page", "shot_sample_page"),
            ("shot_sample_page", "sqlite3_step"),
        )
        for edge in required_edges:
            self.assertIn(edge, CALL_EDGES)
        self.assertTrue(FUNCTION_MATCHERS["shot_sample_page"](
            "shot_sample_page(coffee_shot_store_t*, char const*, unsigned long, "
            "unsigned short, bool, coffee_shot_sample_page_t*)"))
        self.assertGreaterEqual(COMPILED_FRAME_BUDGETS["shot_sample_page"], 80)

        frames = dict(COMPILED_FRAME_BUDGETS)
        frames.update({
            "coffee_shot_store_recipe_library": 48,
            "coffee_shot_store_shot_page": 64,
            "coffee_shot_store_sample_page": 32,
            "coffee_shot_store_recording_sample_page": 32,
            "shot_sample_page": 80,
        })
        self.assertEqual(_shot_query_store_frame(frames), 112,
                         "wrapper plus shared helper frames stay in the query bound")

    def test_close_fit_isolated_frame_and_readback_chain_are_guarded(self):
        source = data_plane_source_for_test(__file__, 'test_close_fit_isolated_frame_and_readback_chain_are_guarded')
        self.assertIn(
            "static void __attribute__((noinline)) temperature_fit_after_close(",
            source)
        required_edges = (
            ("process_shot_store_event", "temperature_fit_after_close"),
            ("temperature_fit_after_close",
             "temperature_fit_candidate_from_pages"),
            ("temperature_fit_candidate_from_pages",
             "coffee_shot_store_recording_sample_page"),
            ("coffee_shot_store_recording_sample_page", "shot_sample_page"),
            ("shot_sample_page", "sqlite3_step"),
        )
        for edge in required_edges:
            self.assertIn(edge, CALL_EDGES)
        self.assertTrue(FUNCTION_MATCHERS["select_shot_row"](
            "_ZN12_GLOBAL__N_115select_shot_rowEP19coffee_shot_store_tPKcS3_"
            "P20coffee_shot_record_t$constprop$0"))
        self.assertIn(("coffee_shot_store_shot_detail", "select_shot_row"),
                      CALL_EDGES)
        self.assertIn(("select_shot_row", "sqlite3_step"), CALL_EDGES)
        self.assertIn(("temperature_fit_after_close",
                       "temperature_fit_candidate_from_pages",
                       "coffee_shot_store_recording_sample_page",
                       "shot_sample_page", "sqlite3_step"),
                      SHOT_THERMAL_FIT_PATHS)

        frames = {name: 0 for path in SHOT_EVENT_SQL_PATHS +
                  SHOT_THERMAL_FIT_PATHS for name in path}
        frames.update({
            "storage_task_shot_batch": 32,
            "storage_task_shot_event_batch": 32,
            "process_shot_store_event": 64,
            "temperature_fit_after_close": 100,
            "temperature_fit_candidate_from_pages": 30,
            "coffee_shot_store_recording_sample_page": 20,
            "shot_sample_page": 80,
            "sqlite3_step": 112,
        })
        self.assertEqual(_shot_event_owner_depth(frames, 112), 582)

    def test_initializer_partial_inline_and_isra_symbols_are_selected(self):
        symbols = _parse_symbols(
            "42025474 000001fd t (anonymous namespace)::initialize_storage(bool)\n"
            "42025318 00000121 t _ZN12_GLOBAL__N_118initialize_storageEb$part$0\n"
            "42025200 00000140 t (anonymous namespace)::load_usb_ota_poc_state_and_diagnostics()\n"
            "4202513c 000001c2 t _ZN12_GLOBAL__N_121initialize_shot_storeEb$isra$0\n")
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
            ("initialize_storage_part", "load_ota_record_wrapper"),
            ("initialize_storage_part", "refresh_catalog"),
            ("initialize_storage_part", "initialize_shot_store"),
        ))
        self.assertEqual(_initializer_call_edges(False), (
            ("initialize_storage", "load_usb_ota_poc_state_and_diagnostics"),
            ("initialize_storage", "load_ota_record_wrapper"),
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
            ("initialize_storage", "load_ota_record_wrapper"),
            ("initialize_storage", "refresh_catalog"),
            ("initialize_storage", "initialize_shot_store"),
        ))
        self.assertNotIn("initialize_storage_part", _initializer_path(
            STARTUP_PATH, False))

    def test_usb_poc_storage_paths_include_handlers_and_keep_stack_reserve(self):
        frames = {
            "process_usb_ota_poc_provision": 544,
            "write_usb_ota_poc_block": 16,
            "coffee_network_stream_start": 32,
            "coffee_network_stream_next": 48,
            "coffee_network_stream_release": 16,
            "coffee_network_stream_finish": 32,
            "fail_usb_ota_poc_receive_begin": 32,
            "usb_ota_poc_receive_cleanup": 32,
            "usb_ota_poc_reserve_storage": 32,
            "usb_ota_poc_release_storage": 32,
            "complete_usb_ota_poc_command": 32,
            "sync_file": 32,
            "coffee_usb_ota_poc_finish_upload": 48,
            "coffee_usb_ota_poc_nvs_persist": 48,
            "mbedtls_sha256_update": 48,
            "mbedtls_sha256_finish": 48,
            "stdio_fwrite": 64,
            "stdio_fclose": 32,
        }
        depths = _usb_ota_poc_storage_depths((96, 48), frames)
        self.assertEqual(depths, {
            "POC receive begin": 3392,
            "POC receive block write": 3296,
            "POC HTTP receive stream": 3296,
            "POC receive finalizer": 3488,
            "POC initial provision": 4048,
        })
        self.assertLessEqual(max(depths.values()), 8192 - 2048)

        frames["coffee_network_stream_next"] += 3000
        oversized_stream = _usb_ota_poc_storage_depths((96, 48), frames)
        self.assertGreater(oversized_stream["POC HTTP receive stream"],
                           8192 - 2048)

        frames["process_usb_ota_poc_provision"] += 2200
        oversized = _usb_ota_poc_storage_depths((96, 48), frames)
        self.assertGreater(oversized["POC initial provision"], 8192 - 2048)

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
                           "(anonymous namespace)::storage_task_capture_batch(bool)")
        self.assertEqual(
            _extract_compiled_frame(frames, selected_symbol[0], "selected"),
            352)
        self.assertEqual(_compiled_frame(
            frames, selected_symbol, "storage_task_capture_batch"), 352)
        self.assertEqual(frames[0x4201ed64], {352})

    def test_pre_split_confirmation_frames_fail_read_path_reserve(self):
        # Exact pre-split ELF: loop+wrapper 2464, dispatcher 1680, confirm 48,
        # verifier 272, and hash 208. The measured read-path allowance is 3072.
        legacy_depth = _confirmation_guarded_depth((2464, 1680, 48, 272, 208))
        self.assertEqual(legacy_depth, 7744)
        self.assertGreater(legacy_depth, 8192 - 2048)

        legacy_journal_depth = _journal_guarded_depth(
            (2464, 1680, 400, 752, 96))
        self.assertEqual(legacy_journal_depth, 8464)
        self.assertGreater(legacy_journal_depth, 8192 - 2048)

    def test_split_confirmation_frames_preserve_two_kib_reserve(self):
        # A thin confirmation route no longer keeps the backup hash frames on
        # stack; journal writes retain the conservative SD I/O allowance.
        split_depth = _confirmation_guarded_depth((2464, 32, 48, 48))
        self.assertEqual(split_depth, 5664)
        self.assertLessEqual(split_depth, 8192 - 2048)

    def test_journal_path_requires_scratch_isolation_after_router_split(self):
        safe_depth = 8192 - 2048
        # Router and handler are small, but the old 2464 B outer stack still
        # leaves the journal/CRC path 720 B over the reserve budget.
        before_loop_isolation = _journal_guarded_depth(
            (2464, 32, 48, 400, 752, 96))
        self.assertEqual(before_loop_isolation, 6864)
        self.assertGreater(before_loop_isolation, safe_depth)

        # After helper extraction, the outer task+loop frame must be <=1744 B
        # (so the loop itself is <=1712 B after the 32 B task wrapper).
        fixed_frames = (32, 48, 400, 752, 96, 3072)
        max_outer = safe_depth - sum(fixed_frames)
        self.assertEqual(max_outer, 1744)
        self.assertEqual(max_outer - 32, 1712)
        after_loop_isolation = _journal_guarded_depth((400,) + fixed_frames[:-1])
        self.assertEqual(after_loop_isolation, 4800)
        self.assertLessEqual(after_loop_isolation, safe_depth)

    def test_record_validation_is_nested_beneath_journal_selection(self):
        self.assertEqual(_journal_decode_depth(32, 32, 32, 32), 96)
        # A larger selector still keeps the validator and CRC live beneath it.
        self.assertEqual(_journal_decode_depth(32, 128, 32, 32), 192)

    def test_xtensa_router_conditional_branch_entry_is_followed(self):
        disassembly = """
42020694 <router>:
4202069f: 095866 bnei a8, 5, 420206ac <router+0x18>
420206a8: 000186 j 420206b2 <router+0x1e>
"""
        self.assertEqual(_local_branch_targets(
            disassembly, 0x42020694, 0x420206b4),
            {0x420206ac, 0x420206b2})


if __name__ == "__main__":
    unittest.main()
