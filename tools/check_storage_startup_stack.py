#!/usr/bin/env python3
"""Check selected compiled Xtensa storage, query, binding, and OTA paths.

Run after a clean stamped firmware build, for example:

    python tools/check_storage_startup_stack.py build/micropython.elf \
        --toolchain-dir /path/to/xtensa-esp-elf/bin

This follows known startup/retry-to-PRAGMA, candidate restore, activation, and
OTA backup/journal paths, checks selected query/catalog owner edges and binding
frames and charges a cap on file, SHA and NVS operations. The combined
firmware gate independently walks those SDK operations. The selected SQL
chains do not establish a bound on arbitrary recursive SQLite evaluation.
"""

import argparse
import re
import subprocess
import sys
from pathlib import Path

if __package__:
    from . import check_rust_stack as rust_stack
    from .data_plane_source import read_data_plane_source, read_data_plane_units
    from .native_source import read_native_source, read_native_units
else:
    import check_rust_stack as rust_stack
    from data_plane_source import read_data_plane_source, read_data_plane_units
    from native_source import read_native_source, read_native_units


ROOT = Path(__file__).resolve().parents[1]
SHOT_STORE = ROOT / "firmware/native_transport/shot_store.cpp"
OTA_TRANSACTION = ROOT / "firmware/native_transport/ota_transaction.c"
# The combined verifier requires a separate linked graph for each
# operation below this cap. It rejects a larger peak even if its owner
# has additional space.
if __package__:
    from .check_storage_drivers import FILE_CAP, ROOTS as STORAGE_OPERATIONS
else:
    from check_storage_drivers import FILE_CAP, ROOTS as STORAGE_OPERATIONS

# Observed while the production close-fit witness prepares the learning-state
# SELECT. The old check stopped at sqlite3_step and missed query compilation.
THERMAL_FIT_SELECT_PATH = (
    "sqlite3Select", "selectInnerLoop", "sqlite3ExprCodeExprList",
    "sqlite3ExprCodeTarget", "sqlite3ExprCodeGetColumnOfTable",
    "sqlite3ColumnDefault", "columnDefaultUncommonCase", "sqlite3ValueFromExpr",
    "valueFromExpr", "sqlite3MPrintf", "sqlite3VMPrintf",
    "sqlite3_str_vappendf", "sqlite3StrAppend64",
)

FUNCTION_MATCHERS = {
    "storage_dispatch": lambda name: name.endswith("storage_dispatch(void*, StorageTurn*)"),
    "storage_service": lambda name: "storage_service" in name,
    "initialize_storage": lambda name: "initialize_storage(" in name,
    "initialize_storage_part": lambda name: _is_initialize_storage_part_symbol(name),
    "load_usb_ota_poc_state_and_diagnostics": lambda name:
        name.endswith("load_usb_ota_poc_state_and_diagnostics()"),
    "initialize_shot_store": lambda name:
        "initialize_shot_store" in name and "::{lambda" not in name,
    "process_ota_command": lambda name: "process_ota_command" in name,
    "process_usb_ota_poc_receive_begin": lambda name:
        "process_usb_ota_poc_receive_begin" in name,
    "process_usb_ota_poc_receive_finish": lambda name:
        "process_usb_ota_poc_receive_finish" in name and "::hex" not in name,
    "write_usb_ota_poc_block": lambda name:
        "write_usb_ota_poc_block(" in name,
    "coffee_network_stream_start": lambda name:
        "coffee_network_stream_start(" in name,
    "coffee_network_stream_next": lambda name:
        "coffee_network_stream_next(" in name,
    "coffee_network_stream_release": lambda name:
        "coffee_network_stream_release(" in name,
    "coffee_network_stream_finish": lambda name:
        "coffee_network_stream_finish(" in name,
    "process_usb_ota_poc_provision": lambda name:
        "process_usb_ota_poc_provision" in name and "::hex" not in name,
    "fail_usb_ota_poc_receive_begin": lambda name:
        "fail_usb_ota_poc_receive_begin" in name,
    "usb_ota_poc_receive_cleanup": lambda name:
        "usb_ota_poc_receive_cleanup(" in name,
    "usb_ota_poc_reserve_storage": lambda name:
        name.endswith("usb_ota_poc_reserve_storage()"),
    "usb_ota_poc_release_storage": lambda name:
        name.endswith("usb_ota_poc_release_storage()"),
    "complete_usb_ota_poc_command": lambda name:
        "complete_usb_ota_poc_command(" in name,
    "sync_file": lambda name: "sync_file(__sFILE*)" in name,
    "coffee_usb_ota_poc_finish_upload": lambda name:
        name == "coffee_usb_ota_poc_finish_upload",
    "coffee_usb_ota_poc_nvs_persist": lambda name:
        name == "coffee_usb_ota_poc_nvs_persist",
    "mbedtls_sha256_update": lambda name: name == "mbedtls_sha256_update",
    "mbedtls_sha256_finish": lambda name: name == "mbedtls_sha256_finish",
    "stdio_fwrite": lambda name: name == "_fwrite_r",
    "stdio_fclose": lambda name: name == "fclose",
    # Xtensa nm may leave an IPA `.isra` clone mangled, without the source
    # signature's opening parenthesis. Keep selecting the compiled owner body
    # instead of silently losing its frame and its required call edges.
    "process_shot_store_event": lambda name: "process_shot_store_event" in name,
    "temperature_fit_after_close": lambda name:
        "temperature_fit_after_close(" in name,
    "temperature_fit_page": lambda name:
        "temperature_fit_page(" in name,
    "process_shot_loss_latch": lambda name: "process_shot_loss_latch(" in name,
    "process_shot_loss_snapshot": lambda name:
        "process_shot_loss_snapshot(" in name,
    "process_shot_request": lambda name: "process_shot_request(" in name,
    "read_selection": lambda name: name == "ShotStorage::read_selection()",
    "coffee_shot_store_selected_recipe": lambda name: name == "coffee_shot_store_selected_recipe",
    "storage_capture": lambda name: "storage_capture(" in name,
    "storage_shot_service": lambda name: "storage_shot_service(" in name,
    # Xtensa nm leaves those $constprop clones mangled.
    "storage_shot_event": lambda name: "storage_shot_event" in name,
    "storage_shot_loss": lambda name: "storage_shot_loss" in name,
    "storage_shot_query": lambda name: "storage_shot_query" in name,
    "storage_task_log_batch": lambda name: name.endswith(
        "storage_task_log_batch(bool)"),
    "storage_task_resource_history_batch": lambda name:
        "storage_task_resource_history_batch" in name,
    "coffee_resource_history_append": lambda name:
        name == "coffee_resource_history_append",
    "resource_recover_partial_tail": lambda name:
        "resource_history_recover_partial_tail(" in name,
    "resource_file_size": lambda name:
        "resource_history_file_size(" in name or
        ("_ZN12_GLOBAL__N_126resource_history_file_size" in name and
         "$constprop$" in name),
    "resource_rotate_current": lambda name:
        "resource_history_rotate_current(" in name,
    "resource_sync_and_close": lambda name:
        "resource_history_sync_and_close(" in name,
    "refresh_catalog": lambda name: name.endswith("refresh_catalog()"),
    "status_error": lambda name: name.endswith("status_error(char const*)"),
    "set_job": lambda name: name.endswith(
        "set_job(unsigned long, unsigned char, char const*)"),
    "set_shot_store_health": lambda name: name.endswith(
        "set_shot_store_health(unsigned char, char const*)"),
    "coffee_shot_store_open": lambda name: name == "coffee_shot_store_open",
    "prepare_staging_statements": lambda name:
        name.startswith("(anonymous namespace)::prepare_staging_statements(") and
        "ShotAdmissionState*)" in name and
        not any(data_name in name for data_name in (
            "::pressure_sql", "::scale_sql", "::scale_diagnostics_sql")),
    "run_admission": lambda name: "run_admission(" in name,
    "coffee_admission_step": lambda name: name == "coffee_admission_step",
    "apply_thermal_event": lambda name: "apply_thermal_event(" in name,
    "read_late_pressure_owner": lambda name: "read_late_pressure_owner(" in name,
    "stage_heat_correction": lambda name: "stage_heat_correction(" in name,
    "insert_completed_shot": lambda name:
        "insert_completed_shot(" in name and "::{lambda" not in name,
    "apply_heat_corrections": lambda name: "apply_heat_corrections(" in name,
    "admission_finalize": lambda name: "admission_finalize(" in name,
    "apply_late_pressure_event": lambda name:
        "apply_late_pressure_event(" in name,
    "insert_sample": lambda name: "insert_sample(" in name,
    "insert_scale_event": lambda name: "insert_scale_event(" in name,
    "insert_pressure_event": lambda name: "insert_pressure_event(" in name,
    "execute_cached_for_shot": lambda name:
        "execute_cached_for_shot(" in name,
    "execute_cached_for_shot_cadence": lambda name:
        "execute_cached_for_shot_cadence(" in name,
    "read_tail_cadence": lambda name: "read_tail_cadence(" in name,
    "clear_pending_rows": lambda name:
        name.startswith("(anonymous namespace)::clear_pending_rows(") and
        name.endswith("char const*)") and "::operations" not in name,
    "exec_sql": lambda name: "exec_sql(coffee_shot_store_t*" in name,
    "sqlite3_exec": lambda name: name == "sqlite3_exec",
    "sqlite3_prepare_v2": lambda name: name == "sqlite3_prepare_v2",
    "sqlite3LockAndPrepare": lambda name: name == "sqlite3LockAndPrepare",
    "sqlite3Prepare": lambda name: name == "sqlite3Prepare",
    "sqlite3RunParser": lambda name: name == "sqlite3RunParser",
    "sqlite3Parser": lambda name: name == "sqlite3Parser",
    "sqlite3Pragma": lambda name: name == "sqlite3Pragma",
    "shot_store_prepare": lambda name:
        "prepare(coffee_shot_store_t*" in name,
    "load_ota_record": lambda name: name.endswith(
        "load_ota_record(StorageJournal&)"),
    "journal_load": lambda name: name == "coffee_ota_journal_load_detailed",
    "journal_read": lambda name: name == "coffee_ota_journal_read_detailed",
    "journal_select": lambda name: name == "coffee_ota_record_select",
    "ota_record_valid": lambda name: name == "coffee_ota_record_valid",
    "ota_record_crc32": lambda name: name == "coffee_ota_record_crc32",
    "coffee_shot_store_apply_event": lambda name: name == "coffee_shot_store_apply_event",
    "admission_validate_start": lambda name: "admission_validate_start" in name,
    "run_transaction": lambda name: "run_transaction(" in name or
        "_ZN12_GLOBAL__N_115run_transaction" in name,
    "coffee_db_transaction": lambda name: name == "coffee_db_transaction",
    "admission_clear_current": lambda name:
        "admission_clear_current(" in name,
    "coffee_shot_store_apply_loss": lambda name: name == "coffee_shot_store_apply_loss",
    "read_recipe_by_revision": lambda name: "read_recipe_by_revision" in name,
    "read_shot_sequence": lambda name: "read_shot_sequence" in name,
    "update_durable_pressure_event_sequence": lambda name:
        "update_durable_pressure_event_sequence(" in name,
    "coffee_shot_store_recipe_create": lambda name: name == "coffee_shot_store_recipe_create",
    "coffee_shot_store_recipe_revise": lambda name: name == "coffee_shot_store_recipe_revise",
    "coffee_shot_store_recipe_archive": lambda name: name == "coffee_shot_store_recipe_archive",
    "coffee_shot_store_recipe_select_program": lambda name: name == "coffee_shot_store_recipe_select_program",
    "recipe_select_program_body": lambda name: name.startswith("coffee_shot_store_recipe_select_program$part$"),
    "coffee_shot_store_recipe_detail": lambda name: name == "coffee_shot_store_recipe_detail",
    "coffee_shot_store_recipe_library": lambda name: name == "coffee_shot_store_recipe_library",
    "coffee_shot_store_recipe_program": lambda name: name == "coffee_shot_store_recipe_program",
    "coffee_shot_store_recipe_profile_text": lambda name: name == "coffee_shot_store_recipe_profile_text",
    "insert_recipe_revision": lambda name: name.startswith("(anonymous namespace)::insert_revision("),
    "coffee_shot_store_shot_page": lambda name: name == "coffee_shot_store_shot_page",
    "coffee_shot_store_shot_detail": lambda name: name == "coffee_shot_store_shot_detail",
    "coffee_shot_store_sample_page": lambda name: name == "coffee_shot_store_sample_page",
    "coffee_shot_store_thermal_page": lambda name: name == "coffee_shot_store_thermal_page",
    "shot_sample_page_owner": lambda name: name.startswith("shot_sample_page_owner("),
    "coffee_shot_store_temperature_learning_load": lambda name: name == "coffee_shot_store_temperature_learning_load",
    "load_temperature_learning_row": lambda name:
        "load_temperature_learning_row(" in name,
    "coffee_shot_store_temperature_model_fit_apply": lambda name:
        name == "coffee_shot_store_temperature_model_fit_apply",
    "write_temperature_learning_row": lambda name:
        "write_temperature_learning_row(" in name,
    "select_shot_row": lambda name: "select_shot_row" in name,
    "coffee_stmt_prepare": lambda name: name == "coffee_stmt_prepare",
    "coffee_stmt_step": lambda name: name == "coffee_stmt_step",
    "sqlite3_step": lambda name: name == "sqlite3_step",
    "coffee_uart_log_files": lambda name: name == "coffee_uart_log_files",
    "coffee_uart_recipe_selected": lambda name: name == "coffee_uart_recipe_selected",
    "coffee_uart_recipe_profile_save": lambda name: name == "coffee_uart_recipe_profile_save",
    "coffee_uart_control_poll": lambda name: name == "coffee_uart_control_poll",
    "confirm_running_main": lambda name: name == "coffee_ota_confirm_running_main",
    "coffee_ota_record_set_backup": lambda name: name == "coffee_ota_record_set_backup",
    "coffee_ota_find_release_id": lambda name: name == "coffee_ota_find_release_id",
    "read_ota_image_file": lambda name: "read_ota_image_file(" in name,
    "verify_ota_file": lambda name: "verify_ota_file(" in name,
    "copy_active_main_to_backup": lambda name:
        "copy_active_main_to_backup(" in name and name.endswith(")"),
    "hash_file": lambda name: name.endswith(
        "hash_file(char const*, unsigned long, char*)"),
    "coffee_uart_brew_status": lambda name: name == "coffee_uart_brew_status",
    "brew_issue_command": lambda name: name == "brew_issue_command",
    "brew_status_object": lambda name: name == "brew_status_object",
    **{name: (lambda symbol, name=name:
              symbol == name or symbol.startswith(name + "$"))
       for name in THERMAL_FIT_SELECT_PATH},
}

# Local frame caps complement the explicit owner paths below; they do not
# replace a live minimum-free measurement of nested interpreter/IDF calls.
COMPILED_FRAME_BUDGETS = {
    "storage_dispatch": 128,
    "storage_service": 256,
    "initialize_storage": 384,
    "load_usb_ota_poc_state_and_diagnostics": 512,
    "initialize_shot_store": 512,
    "process_ota_command": 512,
    "process_usb_ota_poc_receive_begin": 640,
    "process_usb_ota_poc_receive_finish": 640,
    "write_usb_ota_poc_block": 512,
    "coffee_network_stream_start": 512,
    "coffee_network_stream_next": 256,
    "coffee_network_stream_release": 128,
    "coffee_network_stream_finish": 512,
    "process_usb_ota_poc_provision": 768,
    "fail_usb_ota_poc_receive_begin": 256,
    "usb_ota_poc_receive_cleanup": 256,
    "usb_ota_poc_reserve_storage": 256,
    "usb_ota_poc_release_storage": 256,
    "complete_usb_ota_poc_command": 256,
    "sync_file": 256,
    "coffee_usb_ota_poc_finish_upload": 256,
    "coffee_usb_ota_poc_nvs_persist": 256,
    "mbedtls_sha256_update": 256,
    "mbedtls_sha256_finish": 256,
    "stdio_fwrite": 256,
    "stdio_fclose": 256,
    "storage_capture": 512,
    "storage_shot_service": 256,
    "storage_shot_event": 1536,
    "storage_shot_loss": 1536,
    "storage_shot_query": 1536,
    "storage_task_log_batch": 512,
    "storage_task_resource_history_batch": 256,
    "coffee_resource_history_append": 512,
    "resource_recover_partial_tail": 256,
    "resource_file_size": 128,
    "resource_rotate_current": 128,
    "resource_sync_and_close": 128,
    "refresh_catalog": 1280,
    "load_ota_record": 512,
    "process_shot_store_event": 1024,
    # The thermal close fitter is worker-only and must not inflate the always-on
    # event handler frame. Its target frame is checked with the recovery path.
    "temperature_fit_after_close": 256,
    "temperature_fit_page": 256,
    # The exact 20261018133726 ELF uses 1584 B here; keep 80 B of bounded
    # headroom while the complete guarded owner chain remains far below reserve.
    "process_shot_loss_latch": 1664,
    "process_shot_loss_snapshot": 896,
    "process_shot_request": 512,
    "read_selection": 64,
    "coffee_shot_store_selected_recipe": 128,
    "coffee_shot_store_apply_event": 1024,
    "admission_finalize": 512,
    "apply_late_pressure_event": 512,
    "run_transaction": 128,
    "admission_clear_current": 128,
    "run_admission": 512,
    "read_late_pressure_owner": 192,
    "apply_thermal_event": 256,
    "shot_store_prepare": 128,
    "clear_pending_rows": 128,
    "coffee_shot_store_apply_loss": 1024,
    "read_recipe_by_revision": 256,
    "read_shot_sequence": 256,
    "coffee_shot_store_recipe_create": 512,
    "coffee_shot_store_recipe_revise": 512,
    "coffee_shot_store_recipe_archive": 512,
    "coffee_shot_store_recipe_select_program": 512,
    "recipe_select_program_body": 512,
    "coffee_shot_store_recipe_detail": 512,
    "coffee_shot_store_recipe_library": 512,
    "coffee_shot_store_recipe_program": 512,
    "coffee_shot_store_recipe_profile_text": 512,
    "insert_recipe_revision": 512,
    "coffee_shot_store_shot_page": 512,
    "coffee_shot_store_shot_detail": 512,
    "coffee_shot_store_sample_page": 512,
    "coffee_shot_store_thermal_page": 512,
    "shot_sample_page_owner": 512,
    "coffee_shot_store_temperature_learning_load": 128,
    "load_temperature_learning_row": 512,
    "coffee_shot_store_temperature_model_fit_apply": 1024,
    "write_temperature_learning_row": 256,
    "select_shot_row": 1024,
    "sqlite3_step": 256,
    "status_error": 256,
    "set_job": 256,
    "set_shot_store_health": 256,
    "coffee_uart_log_files": 512,
    "coffee_uart_recipe_selected": 512,
    "coffee_uart_recipe_profile_save": 512,
    "coffee_uart_control_poll": 512,
    "copy_active_main_to_backup": 512,
    # Candidate 20261106135445 aborted in mp_thread during startup. Adding a
    # 192 B revocation record to coffee_brew_status_t grew both binding frames
    # from 1008 to 1200 B. Keep diagnostics out of these worker-stack copies.
    "coffee_uart_brew_status": 1024,
    "brew_issue_command": 1024,
    "brew_status_object": 64,
}

OPTIONAL_COMPILED_FRAME_BUDGETS = {
    "initialize_storage_part": 512,
    "prepare_staging_statements": 512,
    "stage_heat_correction": 256,
    "insert_completed_shot": 256,
    "apply_heat_corrections": 256,
    "insert_sample": 256,
    "insert_scale_event": 512,
    "insert_pressure_event": 384,
    "read_tail_cadence": 192,
    "execute_cached_for_shot": 128,
    "execute_cached_for_shot_cadence": 128,
    "admission_validate_start": 512,
    "update_durable_pressure_event_sequence": 256,
}
OPTIONAL_FUNCTION_SYMBOLS = {
    "initialize_storage_part", "prepare_staging_statements",
    "stage_heat_correction",
    "insert_completed_shot", "apply_heat_corrections",
    "insert_sample", "insert_scale_event",
    "insert_pressure_event", "read_tail_cadence",
    "execute_cached_for_shot", "execute_cached_for_shot_cadence",
    "admission_validate_start",
    "update_durable_pressure_event_sequence",
}

CALL_EDGES = (
    ("storage_dispatch", "initialize_storage"),
    ("storage_dispatch", "storage_service"),
    ("storage_service", "initialize_storage"),
    ("storage_service", "initialize_shot_store"),
    ("storage_service", "storage_capture"),
    ("storage_service", "storage_shot_service"),
    ("storage_service", "storage_task_log_batch"),
    ("storage_service", "storage_task_resource_history_batch"),
    ("initialize_storage", "status_error"),
    ("storage_capture", "refresh_catalog"),
    ("storage_task_log_batch", "refresh_catalog"),
    ("storage_task_resource_history_batch", "coffee_resource_history_append"),
    ("storage_task_resource_history_batch", "refresh_catalog"),
    ("coffee_resource_history_append", "resource_recover_partial_tail"),
    ("coffee_resource_history_append", "resource_file_size"),
    ("coffee_resource_history_append", "resource_rotate_current"),
    ("coffee_resource_history_append", "resource_sync_and_close"),
    ("resource_recover_partial_tail", "resource_sync_and_close"),
    ("resource_rotate_current", "resource_file_size"),
    ("storage_shot_service", "storage_shot_event"),
    ("storage_shot_service", "storage_shot_loss"),
    ("storage_shot_service", "storage_shot_query"),
    ("storage_shot_event", "process_shot_store_event"),
    ("process_shot_store_event", "coffee_shot_store_apply_event"),
    ("process_shot_store_event", "process_shot_loss_snapshot"),
    ("storage_shot_service", "temperature_fit_after_close"),
    ("temperature_fit_after_close", "temperature_fit_page"),
    ("temperature_fit_after_close", "coffee_shot_store_temperature_learning_load"),
    ("temperature_fit_after_close", "coffee_shot_store_shot_detail"),
    ("temperature_fit_after_close", "coffee_shot_store_temperature_model_fit_apply"),
    ("temperature_fit_page", "coffee_shot_store_thermal_page"),
    ("coffee_shot_store_temperature_learning_load", "load_temperature_learning_row"),
    ("coffee_shot_store_shot_detail", "select_shot_row"),
    ("coffee_shot_store_temperature_model_fit_apply", "load_temperature_learning_row"),
    ("coffee_shot_store_temperature_model_fit_apply", "write_temperature_learning_row"),
    ("load_temperature_learning_row", "sqlite3_step"),
    ("select_shot_row", "sqlite3_step"),
    ("write_temperature_learning_row", "sqlite3_step"),
    ("process_shot_loss_latch", "process_shot_loss_snapshot"),
    ("process_shot_loss_snapshot", "coffee_shot_store_apply_loss"),
    ("process_shot_loss_snapshot", "set_shot_store_health"),
    ("coffee_shot_store_apply_event", "run_admission"),
    ("coffee_shot_store_apply_loss", "run_admission"),
    ("run_admission", "coffee_admission_step"),
    ("run_admission", "admission_finalize"),
    ("run_admission", "read_late_pressure_owner"),
    ("run_admission", "apply_late_pressure_event"),
    ("run_admission", "apply_thermal_event"),
    ("run_admission", "admission_clear_current"),
    ("run_admission", "run_transaction"),
    ("admission_finalize", "run_transaction"),
    ("admission_finalize", "clear_pending_rows"),
    ("read_late_pressure_owner", "run_transaction"),
    ("read_late_pressure_owner", "read_shot_sequence"),
    ("apply_late_pressure_event", "insert_pressure_event"),
    ("apply_late_pressure_event", "run_transaction"),
    ("read_recipe_by_revision", "shot_store_prepare"),
    ("shot_store_prepare", "sqlite3_prepare_v2"),
    ("read_recipe_by_revision", "sqlite3_step"),
    ("read_shot_sequence", "sqlite3_step"),
    ("run_transaction", "coffee_db_transaction"),
    ("admission_clear_current", "run_transaction"),
    ("admission_clear_current", "clear_pending_rows"),
    ("apply_thermal_event", "run_transaction"),
    ("process_shot_store_event", "set_shot_store_health"),
    ("storage_shot_loss", "process_shot_loss_latch"),
    ("storage_shot_query", "process_shot_request"),
    ("process_shot_request", "coffee_shot_store_recipe_create"),
    ("process_shot_request", "coffee_shot_store_recipe_revise"),
    ("process_shot_request", "coffee_shot_store_recipe_archive"),
    ("process_shot_request", "coffee_shot_store_recipe_select_program"),
    ("process_shot_request", "coffee_shot_store_recipe_detail"),
    ("process_shot_request", "coffee_shot_store_recipe_library"),
    ("process_shot_request", "coffee_shot_store_recipe_profile_text"),
    ("process_shot_request", "read_selection"),
    ("initialize_shot_store", "read_selection"),
    ("read_selection", "coffee_shot_store_selected_recipe"),
    ("read_selection", "coffee_shot_store_recipe_program"),
    ("coffee_shot_store_selected_recipe", "sqlite3_step"),
    ("coffee_shot_store_recipe_select_program", "recipe_select_program_body"),
    ("recipe_select_program_body", "coffee_shot_store_recipe_program"),
    ("coffee_shot_store_recipe_create", "insert_recipe_revision"),
    ("coffee_shot_store_recipe_revise", "insert_recipe_revision"),
    ("process_shot_request", "coffee_shot_store_shot_page"),
    ("process_shot_request", "coffee_shot_store_shot_detail"),
    ("process_shot_request", "coffee_shot_store_sample_page"),
    ("process_shot_request", "coffee_shot_store_thermal_page"),
    ("process_shot_request", "set_job"),
    ("coffee_shot_store_recipe_library", "sqlite3_step"),
    ("coffee_shot_store_recipe_program", "sqlite3_step"),
    ("coffee_shot_store_recipe_profile_text", "sqlite3_step"),
    ("coffee_shot_store_shot_page", "sqlite3_step"),
    ("coffee_shot_store_sample_page", "shot_sample_page_owner"),
    ("coffee_shot_store_thermal_page", "shot_sample_page_owner"),
    ("coffee_shot_store_sample_page", "sqlite3_step"),
    ("coffee_shot_store_thermal_page", "sqlite3_step"),
    ("shot_sample_page_owner", "sqlite3_step"),
    ("initialize_shot_store", "coffee_shot_store_open"),
    ("coffee_shot_store_open", "exec_sql"),
    ("exec_sql", "sqlite3_exec"),
    ("sqlite3_exec", "sqlite3_prepare_v2"),
    ("sqlite3_prepare_v2", "sqlite3LockAndPrepare"),
    ("sqlite3LockAndPrepare", "sqlite3Prepare"),
    ("sqlite3Prepare", "sqlite3RunParser"),
    ("sqlite3RunParser", "sqlite3Parser"),
    ("sqlite3Parser", "sqlite3Pragma"),
    ("journal_load", "journal_read"),
    ("journal_load", "journal_select"),
    ("journal_read", "ota_record_valid"),
    ("journal_select", "ota_record_valid"),
    ("ota_record_valid", "ota_record_crc32"),
    ("process_ota_command", "process_usb_ota_poc_provision"),
    ("process_ota_command", "usb_ota_poc_receive_cleanup"),
    ("process_ota_command", "complete_usb_ota_poc_command"),
    ("process_ota_command", "write_usb_ota_poc_block"),
    ("process_ota_command", "coffee_network_stream_start"),
    ("process_ota_command", "coffee_network_stream_next"),
    ("process_ota_command", "coffee_network_stream_release"),
    ("process_ota_command", "coffee_network_stream_finish"),
    ("process_ota_command", "sync_file"),
) + tuple(zip(THERMAL_FIT_SELECT_PATH, THERMAL_FIT_SELECT_PATH[1:]))

SHOT_STORE_SQL_PREPARE_PATH = (
    "shot_store_prepare", "sqlite3_prepare_v2", "sqlite3LockAndPrepare",
    "sqlite3Prepare", "sqlite3RunParser", "sqlite3Parser", "sqlite3Pragma",
)

# COMMIT/ROLLBACK and a failed staged write can reach the statement
# compiler too. Count them separately from admission, which has returned.
SQL_EXECUTE = ("sqlite3_exec",) + SHOT_STORE_SQL_PREPARE_PATH[1:]
CLEAR_ADMISSION = (
    ("admission_clear_current", "run_transaction") + SQL_EXECUTE,
    ("admission_clear_current", "clear_pending_rows", "execute_cached_for_shot", "sqlite3_step"),
)
SHOT_EVENT_SQL_PATHS = tuple(
    ("coffee_shot_store_apply_event", "run_admission") + path for path in (
        ("coffee_admission_step",),
        ("run_transaction",) + SQL_EXECUTE,
        ("insert_sample", "sqlite3_step"),
        ("stage_heat_correction", "sqlite3_step"),
        ("insert_scale_event", "sqlite3_step"),
        ("insert_pressure_event", "sqlite3_step"),
        ("admission_finalize", "insert_completed_shot", "sqlite3_step"),
        ("admission_finalize", "apply_heat_corrections", "sqlite3_step"),
        ("admission_finalize", "admission_validate_start", "read_recipe_by_revision", "sqlite3_step"),
        ("admission_finalize", "admission_validate_start", "read_shot_sequence", "sqlite3_step"),
        ("admission_finalize", "admission_validate_start", "read_recipe_by_revision") +
            SHOT_STORE_SQL_PREPARE_PATH,
        ("admission_finalize", "execute_cached_for_shot", "sqlite3_step"),
        ("admission_finalize", "execute_cached_for_shot_cadence", "sqlite3_step"),
        ("admission_finalize", "run_transaction") + SQL_EXECUTE,
        *(("admission_finalize",) + path for path in CLEAR_ADMISSION),
        ("read_late_pressure_owner", "read_shot_sequence", "sqlite3_step"),
        ("read_late_pressure_owner", "run_transaction") + SQL_EXECUTE,
        ("apply_late_pressure_event", "insert_pressure_event", "sqlite3_step"),
        ("apply_late_pressure_event", "update_durable_pressure_event_sequence", "sqlite3_step"),
        ("apply_late_pressure_event", "run_transaction") + SQL_EXECUTE,
        ("apply_thermal_event", "run_transaction") + SQL_EXECUTE,
    )
)

SHOT_THERMAL_FIT_PATHS = (
    ("temperature_fit_after_close",
     "coffee_shot_store_temperature_model_fit_apply",
     "load_temperature_learning_row") + SHOT_STORE_SQL_PREPARE_PATH[:-1] +
        THERMAL_FIT_SELECT_PATH,
    ("temperature_fit_after_close", "coffee_shot_store_temperature_learning_load",
     "load_temperature_learning_row", "sqlite3_step"),
    ("temperature_fit_after_close", "coffee_shot_store_shot_detail",
     "select_shot_row", "sqlite3_step"),
    ("temperature_fit_after_close", "temperature_fit_page",
     "coffee_shot_store_thermal_page", "shot_sample_page_owner",
     "sqlite3_step"),
    ("temperature_fit_after_close",
     "coffee_shot_store_temperature_model_fit_apply",
     "load_temperature_learning_row", "sqlite3_step"),
    ("temperature_fit_after_close",
     "coffee_shot_store_temperature_model_fit_apply",
     "write_temperature_learning_row", "sqlite3_step"),
)

SHOT_LOSS_PATHS = (
    *(("process_shot_loss_snapshot", "coffee_shot_store_apply_loss", "run_admission") + path
      for path in (("coffee_admission_step",), *CLEAR_ADMISSION)),
    ("process_shot_loss_snapshot", "set_shot_store_health"),
)

OTA_JOURNAL_LOAD_INDIRECT_TARGETS = ("coffee_ota_journal_load_detailed",)

STARTUP_PATH = (
    "storage_dispatch", "initialize_storage", "initialize_shot_store",
    "coffee_shot_store_open", "exec_sql", "sqlite3_exec",
    "sqlite3_prepare_v2", "sqlite3LockAndPrepare", "sqlite3Prepare",
    "sqlite3RunParser", "sqlite3Parser", "sqlite3Pragma",
)

STAGING_PREPARE_PATH = (
    "storage_dispatch", "initialize_storage", "initialize_shot_store",
    "coffee_shot_store_open", "prepare_staging_statements",
    "shot_store_prepare", "sqlite3_prepare_v2", "sqlite3LockAndPrepare",
    "sqlite3Prepare", "sqlite3RunParser", "sqlite3Parser",
)
STAGING_PREPARE_INLINE_PATH = (
    "storage_dispatch", "initialize_storage", "initialize_shot_store",
    "coffee_shot_store_open", "shot_store_prepare", "sqlite3_prepare_v2",
    "sqlite3LockAndPrepare", "sqlite3Prepare", "sqlite3RunParser",
    "sqlite3Parser",
)

RETRY_MOUNT_PATH = (
    "storage_dispatch", "storage_service", "initialize_storage",
    "initialize_shot_store", "coffee_shot_store_open", "exec_sql",
    "sqlite3_exec", "sqlite3_prepare_v2", "sqlite3LockAndPrepare",
    "sqlite3Prepare", "sqlite3RunParser", "sqlite3Parser", "sqlite3Pragma",
)

RETRY_STORE_PATH = (
    "storage_dispatch", "storage_service", "initialize_shot_store",
    "coffee_shot_store_open", "exec_sql", "sqlite3_exec",
    "sqlite3_prepare_v2", "sqlite3LockAndPrepare", "sqlite3Prepare",
    "sqlite3RunParser", "sqlite3Parser", "sqlite3Pragma",
)

RESOURCE_HISTORY_APPEND_PATHS = (
    ("storage_task_resource_history_batch", "coffee_resource_history_append",
     "resource_sync_and_close"),
    ("storage_task_resource_history_batch", "coffee_resource_history_append",
     "resource_recover_partial_tail", "resource_sync_and_close"),
    ("storage_task_resource_history_batch", "coffee_resource_history_append",
     "resource_rotate_current", "resource_file_size"),
)
RESOURCE_HISTORY_CATALOG_PATH = (
    "storage_task_resource_history_batch", "refresh_catalog")


def _run(command):
    try:
        result = subprocess.run(command, check=True, text=True,
                                stdout=subprocess.PIPE,
                                stderr=subprocess.PIPE)
    except (OSError, subprocess.CalledProcessError) as exc:
        detail = getattr(exc, "stderr", "") or str(exc)
        raise RuntimeError(detail.strip()) from exc
    return result.stdout


def _read_constant(source, name):
    match = re.search(
        r"constexpr\s+uint32_t\s+" + re.escape(name) + r"\s*=\s*(\d+)\s*;",
        source)
    if not match:
        raise RuntimeError("could not read %s from data-plane sources" % name)
    return int(match.group(1))


def _parse_symbols(output):
    symbols = []
    for line in output.splitlines():
        match = re.match(
            r"^\s*([0-9a-fA-F]+)\s+([0-9a-fA-F]+)\s+\w\s+(.+?)\s*$",
            line)
        if match:
            symbols.append((int(match.group(1), 16),
                            int(match.group(2), 16), match.group(3)))
    return symbols


def _select_symbol(symbols, key):
    matches = FUNCTION_MATCHERS[key]
    found = [symbol for symbol in symbols if matches(symbol[2])]
    if len(found) != 1:
        names = ", ".join(symbol[2] for symbol in found) or "none"
        raise RuntimeError("expected one %s symbol, found %d (%s)" %
                           (key, len(found), names))
    return found[0]


def _select_symbols(symbols):
    return {key: _select_symbol(symbols, key) for key in FUNCTION_MATCHERS
            if key not in OPTIONAL_FUNCTION_SYMBOLS}


def _select_optional_symbol(symbols, predicate):
    found = [symbol for symbol in symbols if predicate(symbol[2])]
    if len(found) > 1:
        raise RuntimeError("ambiguous process_ota_command symbols: %s" %
                           ", ".join(symbol[2] for symbol in found))
    return found[0] if found else None


def _is_initialize_storage_part_symbol(name):
    return "initialize_storage" in name and name.endswith("$part$0")


def _initializer_call_edges(part_present):
    if part_present:
        return (
            ("initialize_storage", "initialize_storage_part"),
            ("initialize_storage_part", "load_usb_ota_poc_state_and_diagnostics"),
            ("initialize_storage_part", "load_ota_record"),
            ("initialize_storage_part", "refresh_catalog"),
            ("initialize_storage_part", "initialize_shot_store"),
        )
    return (
        ("initialize_storage", "load_usb_ota_poc_state_and_diagnostics"),
        ("initialize_storage", "load_ota_record"),
        ("initialize_storage", "refresh_catalog"),
        ("initialize_storage", "initialize_shot_store"),
    )


def _initializer_path(path, part_present):
    if not part_present:
        return path
    index = path.index("initialize_storage") + 1
    return path[:index] + ("initialize_storage_part",) + path[index:]


def _initializer_part_frame_failure(frame):
    budget = OPTIONAL_COMPILED_FRAME_BUDGETS["initialize_storage_part"]
    if frame > budget:
        return ("initialize_storage_part", frame, budget)
    return None


def _is_process_ota_dispatcher_symbol(name):
    # Xtensa nm may leave GCC's `$constprop$0` clone mangled, without `(`.
    return "process_ota_command" in name


def _is_process_ota_confirm_symbol(name):
    return "process_ota_confirm_command" in name


def _is_process_ota_nonconfirm_symbol(name):
    return "process_ota_nonconfirm_command" in name


def _confirmation_guarded_depth(frame_sizes,
                                io_allowance=FILE_CAP):
    return sum(frame_sizes) + io_allowance


def _journal_guarded_depth(frame_sizes,
                          io_allowance=FILE_CAP):
    return sum(frame_sizes) + io_allowance


def _file_hash_guarded_depth(owner_frames, hash_frame,
                             io_allowance=FILE_CAP):
    return sum(owner_frames) + hash_frame + io_allowance


def _release_scan_guarded_depth(owner_frames, scanner_frame, reader_frame,
                                io_allowance=FILE_CAP):
    return sum(owner_frames) + scanner_frame + reader_frame + io_allowance


def _resource_history_guarded_depth(frame_sizes, steady_outer_depth,
                                    io_allowance=FILE_CAP):
    write_depth = max(sum(frame_sizes[name] for name in path)
                      for path in RESOURCE_HISTORY_APPEND_PATHS)
    catalog_depth = sum(frame_sizes[name]
                        for name in RESOURCE_HISTORY_CATALOG_PATH)
    return steady_outer_depth + max(write_depth, catalog_depth) + io_allowance


def _usb_ota_poc_storage_depths(owner_frames, frames,
                                io_allowance=FILE_CAP):
    """Conservatively bound the native dual-slot receive/provision owner paths."""
    owner = sum(owner_frames)
    return {
        "POC receive begin": owner + sum(frames[name] for name in (
            "fail_usb_ota_poc_receive_begin",
            "usb_ota_poc_receive_cleanup",
            "usb_ota_poc_reserve_storage",
            "usb_ota_poc_release_storage",
            "coffee_usb_ota_poc_nvs_persist")) + io_allowance,
        "POC receive block write": owner + max(
            frames["write_usb_ota_poc_block"] + max(
                frames["stdio_fwrite"], frames["mbedtls_sha256_update"]),
            frames["complete_usb_ota_poc_command"]) + io_allowance,
        "POC HTTP receive stream": owner + max(
                frames["coffee_network_stream_start"],
                frames["coffee_network_stream_next"],
                frames["coffee_network_stream_release"],
                frames["coffee_network_stream_finish"],
                frames["write_usb_ota_poc_block"] + max(
                    frames["stdio_fwrite"],
                    frames["mbedtls_sha256_update"]),
                frames["sync_file"]) + io_allowance,
        "POC receive finalizer": owner + sum(frames[name] for name in (
            "sync_file", "stdio_fclose",
            "mbedtls_sha256_finish", "coffee_usb_ota_poc_finish_upload",
            "coffee_usb_ota_poc_nvs_persist", "usb_ota_poc_receive_cleanup",
            "complete_usb_ota_poc_command")) + io_allowance,
        "POC initial provision": owner + sum(frames[name] for name in (
            "process_usb_ota_poc_provision", "usb_ota_poc_reserve_storage",
            "usb_ota_poc_release_storage", "sync_file", "stdio_fwrite",
            "mbedtls_sha256_update", "coffee_usb_ota_poc_nvs_persist",
            "complete_usb_ota_poc_command")) + io_allowance,
    }


def _usb_ota_poc_nvs_initialization_depths(task_frame, retry_outer_depth,
                                          frames, initializer_part_frame=0,
                                          nvs_allowance=FILE_CAP):
    """Bound the short NVS cache load separately from later SQLite startup."""
    initializer = sum(frames[name] for name in (
        "initialize_storage", "load_usb_ota_poc_state_and_diagnostics")) + \
        initializer_part_frame
    return {
        "POC NVS cold startup": task_frame + initializer + nvs_allowance,
        "POC NVS mount retry": retry_outer_depth + initializer + nvs_allowance,
    }


def _journal_decode_depth(reader_frame, selector_frame, validator_frame,
                          crc_frame):
    return max(reader_frame, selector_frame) + validator_frame + crc_frame


def _parse_frames(output):
    fde_re = re.compile(r"\bFDE\b.*\bpc=([0-9a-fA-F]+)\.\.")
    # IDF's unoptimized flash acquisition saves SP in a7 immediately
    # after ENTRY. The linked graph checks that alias before using it.
    frame_re = re.compile(r"DW_CFA_def_cfa(?:_offset:\s*|: r7 ofs )(\d+)")
    frames = {}
    current = None
    for line in output.splitlines():
        fde = fde_re.search(line)
        if fde:
            current = int(fde.group(1), 16)
            continue
        if current is not None:
            frame = frame_re.search(line)
            if frame:
                frames.setdefault(current, set()).add(int(frame.group(1)))
                current = None
    return frames


def _direct_edges(objdump, elf, symbol):
    address, size, _name = symbol
    output = _run([str(objdump), "-dC",
                   "--start-address=0x%x" % address,
                   "--stop-address=0x%x" % (address + size), str(elf)])
    return _parse_direct_edges(output)


def _parse_direct_edges(output):
    return re.findall(
        r"\b(call8|j(?:\.l)?)\s+[0-9a-fA-F]+\s+<([^>]+)>", output)


def _source_call_lines(source, function_start, function_end, callee):
    start = source.index(function_start)
    end = source.index(function_end, start)
    first_line = source.count("\n", 0, start) + 1
    return tuple(first_line + index for index, line in enumerate(
        source[start:end].splitlines()) if callee + "(" in line)


def _source_function_body_lines(source, signature):
    start = source.index(signature)
    function = _source_function_body(source, signature)
    body_start = function.index("{") + 1
    first_line = source.count("\n", 0, start + body_start) + 1
    return first_line, function[body_start:].splitlines()


def _source_function_call_lines(source, signature, callee):
    first_line, body_lines = _source_function_body_lines(source, signature)
    return tuple(first_line + index for index, line in enumerate(body_lines)
                 if callee + "(" in line)


def _source_function_call_locations(source_units, signature, callee):
    """Return actual included source filename and local line for each call."""
    locations = []
    for source_name, source in source_units:
        if signature not in source:
            continue
        first_line, body_lines = _source_function_body_lines(source, signature)
        locations.extend((source_name, first_line + index)
                         for index, line in enumerate(body_lines)
                         if callee + "(" in line)
    return tuple(locations)


def _source_callers():
    """Map compiled callers to the actual source units that own their calls."""
    return {
        "storage_service": (
            ("data_plane_storage_worker.inc.hpp", "void storage_service("),),
        "process_ota_command": (
            ("data_plane_ota_processing.inc.hpp",
             "void process_usb_ota_poc_http_stream("),),
        "coffee_shot_store_open": (
            ("shot_store_lifecycle.inc.hpp",
             'extern "C" int coffee_shot_store_open('),),
        "process_shot_request": (
            ("data_plane_shot_request.inc.hpp", "void process_shot_request("),),
        "run_admission": (
            ("shot_store_event_api.inc.hpp", "static int run_admission("),
            ("shot_store_admission_events.inc.hpp", "int admission_finalize("),
        ),
    }


def _source_call_locations_for_edge(source_units, caller, callee):
    locations = []
    for source_name, signature in _source_callers().get(caller, ()):
        if source_name not in source_units:
            raise RuntimeError("source unit missing for stack fallback: %s" % source_name)
        locations.extend(_source_function_call_locations(
            ((source_name, source_units[source_name]),), signature, callee))
    return tuple(locations)


def _debug_line_addresses(output, source_name, line_numbers,
                          function_start, function_end):
    wanted = set(line_numbers)
    basename = source_name.replace("\\", "/").rsplit("/", 1)[-1]
    row = re.compile(r"^\s*(\S+)\s+(\d+)\s+(0x[0-9a-fA-F]+)\b")
    addresses = set()
    for line in output.splitlines():
        match = row.match(line)
        if match is None:
            continue
        row_name = match.group(1).replace("\\", "/").rsplit("/", 1)[-1]
        address = int(match.group(3), 16)
        if row_name == basename and int(match.group(2)) in wanted and \
                function_start <= address < function_end:
            addresses.add(address)
    return tuple(sorted(addresses))


def _source_line_direct_edges(objdump, elf, symbol, decoded_lines,
                              source_name, line_numbers):
    address, size, name = symbol
    function_end = address + size
    edges = []
    for callsite in _debug_line_addresses(decoded_lines, source_name,
                                           line_numbers, address, function_end):
        edges.extend(_direct_edges(objdump, elf,
            (callsite, min(64, function_end - callsite), name)))
    return tuple(edges)


def _has_function_edge(edges, callee):
    return any(FUNCTION_MATCHERS[callee](target) for _kind, target in edges)


def _require_direct_call_edge(caller, callee, edges):
    if not _has_function_edge(edges, callee):
        raise RuntimeError("compiled direct call edge missing: %s -> %s" %
                           (caller, callee))


def _local_branch_targets(output, function_start, function_end):
    instruction_re = re.compile(
        r"^\s*([0-9a-fA-F]+):\s+(?:[0-9a-fA-F]{2,8}\s+)+"
        r"([a-zA-Z][a-zA-Z0-9.]*)\s+(.*)$")
    target_re = re.compile(r"\b([0-9a-fA-F]{8})\s+<[^>]+>")
    targets = set()
    for line in output.splitlines():
        instruction = instruction_re.match(line)
        if instruction is None:
            continue
        mnemonic, operands = instruction.group(2), instruction.group(3)
        if not (mnemonic.startswith("b") or mnemonic in ("j", "j.l")):
            continue
        target = target_re.search(operands)
        if target is None:
            continue
        address = int(target.group(1), 16)
        if function_start <= address < function_end:
            targets.add(address)
    return targets


def _reachable_direct_edges(objdump, elf, symbol, max_blocks=64):
    """Follow in-function branch entries before checking a small router."""
    function_start, size, _name = symbol
    function_end = function_start + size
    pending = [function_start]
    visited = set()
    edges = []
    while pending:
        block_start = pending.pop()
        if block_start in visited:
            continue
        if len(visited) >= max_blocks:
            raise RuntimeError("OTA router has too many compiled branch blocks")
        visited.add(block_start)
        output = _run([str(objdump), "-dC",
                       "--start-address=0x%x" % block_start,
                       "--stop-address=0x%x" % function_end, str(elf)])
        edges.extend(_parse_direct_edges(output))
        pending.extend(_local_branch_targets(
            output, function_start, function_end) - visited)
    return edges


def _indirect_call_targets(objdump, elf, symbol, adjacent_only=False):
    address, size, _name = symbol
    output = _run([str(objdump), "-dC",
                   "--start-address=0x%x" % address,
                   "--stop-address=0x%x" % (address + size), str(elf)])
    return _parse_indirect_call_targets(output, adjacent_only=adjacent_only)


def _compiled_call_edges(objdump, elf, symbol):
    # Xtensa also emits fixed-target calls as adjacent l32r/callx8 pairs.
    # Resolve only those pairs, not arbitrary function-pointer loads.
    direct = _direct_edges(objdump, elf, symbol)
    resolved = _indirect_call_targets(objdump, elf, symbol, adjacent_only=True)
    return tuple(direct) + tuple(("callx8", target) for target in resolved)


def _missing_indirect_targets(found, required):
    return tuple(sorted(set(required) - set(found)))


def _require_indirect_targets(found, required, label):
    missing = _missing_indirect_targets(found, required)
    if missing:
        raise RuntimeError("compiled indirect %s edge missing: %s" %
                           (label, ", ".join(missing)))


def _has_direct_symbol_edge(edges, key):
    return any(FUNCTION_MATCHERS[key](target) for _kind, target in edges)


def _has_indirect_symbol_edge(targets, key):
    return any(FUNCTION_MATCHERS[key](target) for target in targets)


def _parse_indirect_call_targets(output, adjacent_only=False):
    if adjacent_only:
        instruction_re = re.compile(
            r"^\s*([0-9a-fA-F]+):\s+(?:[0-9a-fA-F]{2,8}\s+)+"
            r"([a-zA-Z][a-zA-Z0-9.]*)\s*(.*)$")
        literal_re = re.compile(r"\bl32r\s+(a\d+),.*<([^>]+)>")
        call_re = re.compile(r"^\s*(a\d+)\b")
        instructions = [match.groups()[1:] for line in output.splitlines()
                        if (match := instruction_re.match(line)) is not None]
        targets = []
        for current, following in zip(instructions, instructions[1:]):
            mnemonic, operands = current
            next_mnemonic, next_operands = following
            if mnemonic != "l32r" or next_mnemonic != "callx8":
                continue
            literal = literal_re.search("l32r " + operands)
            call = call_re.match(next_operands)
            if literal is not None and call is not None and \
                    literal.group(1) == call.group(1):
                targets.append(literal.group(2))
        return targets

    loaded = {}
    targets = []
    for line in output.splitlines():
        literal = re.search(r"\bl32r\s+(a\d+),.*<([^>]+)>", line)
        if literal:
            loaded[literal.group(1)] = literal.group(2)
        call = re.search(r"\bcallx8\s+(a\d+)\b", line)
        if call:
            target = loaded.pop(call.group(1), None)
            if target is not None:
                targets.append(target)
        if adjacent_only and literal is None:
            loaded.clear()
    return targets


def _compiled_frame(frame_sets, symbol, label):
    return _extract_compiled_frame(frame_sets, symbol[0], label)


def _extract_compiled_frame(frame_sets, address, label):
    values = frame_sets.get(address, set())
    if len(values) != 1:
        raise RuntimeError("expected one compiled frame for %s at 0x%x, got %s" %
                           (label, address, sorted(values)))
    return next(iter(values))


def _frame_budget_failures(frame_sizes, budgets=COMPILED_FRAME_BUDGETS):
    return tuple((name, frame_sizes[name], budget)
                 for name, budget in budgets.items()
                 if frame_sizes[name] > budget)


def _max_compiled_path_depth(frame_sizes, paths):
    return max(sum(frame_sizes[name] for name in path) for path in paths)


def _shot_query_store_frame(frame_sizes):
    """Bound the largest public query-page frame chain."""
    sample_page = frame_sizes["coffee_shot_store_sample_page"] + \
        frame_sizes["shot_sample_page_owner"]
    thermal_page = frame_sizes["coffee_shot_store_thermal_page"] + \
        frame_sizes["shot_sample_page_owner"]
    return max(frame_sizes["coffee_shot_store_recipe_library"],
               frame_sizes["coffee_shot_store_shot_page"],
               sample_page, thermal_page)


def _recipe_revision_store_frame(frames):
    return _max_compiled_path_depth(frames, (
        ("read_selection", "coffee_shot_store_selected_recipe"),
        ("read_selection", "coffee_shot_store_recipe_program"),
        ("coffee_shot_store_recipe_create", "insert_recipe_revision"),
        ("coffee_shot_store_recipe_revise", "insert_recipe_revision"),
        ("coffee_shot_store_recipe_select_program", "recipe_select_program_body",
         "coffee_shot_store_recipe_program"),
        ("coffee_shot_store_recipe_select_program", "recipe_select_program_body",
         "read_recipe_by_revision"),
        ("coffee_shot_store_recipe_detail", "read_recipe_by_revision"),
        ("coffee_shot_store_recipe_library",),
        ("coffee_shot_store_recipe_profile_text",),
    ))


def _shot_event_owner_depth(frame_sizes, steady_outer_depth):
    common = sum(frame_sizes[name] for name in (
        "storage_shot_service", "storage_shot_event",
        "process_shot_store_event"))
    event_path = _max_compiled_path_depth(frame_sizes, SHOT_EVENT_SQL_PATHS)
    close_fit_path = _max_compiled_path_depth(
        frame_sizes, SHOT_THERMAL_FIT_PATHS)
    return steady_outer_depth + max(common + event_path,
        frame_sizes["storage_shot_service"] + close_fit_path)


def _shot_loss_owner_depth(frame_sizes, steady_outer_depth):
    event_common = sum(frame_sizes[name] for name in (
        "storage_shot_service", "storage_shot_event",
        "process_shot_store_event"))
    latch_common = sum(frame_sizes[name] for name in (
        "storage_shot_service", "storage_shot_loss",
        "process_shot_loss_latch"))
    return max(event_common, latch_common) + \
        _max_compiled_path_depth(frame_sizes, SHOT_LOSS_PATHS) + steady_outer_depth


def _shot_owner_depth(frame_sizes, steady_outer_depth, query_owner_depth,
                      query_error_depth):
    return max(
        _shot_event_owner_depth(frame_sizes, steady_outer_depth),
        _shot_loss_owner_depth(frame_sizes, steady_outer_depth),
        query_owner_depth, query_error_depth)


def _source_function_body(source, signature):
    start = source.index(signature)
    end = source.index("\n}", start)
    return source[start:end]


def _check_source_invariants(source, shot_store_source,
                             ota_transaction_source=None):
    """Check the source-side constraints paired with the compiled ELF guard."""
    if ota_transaction_source is None:
        ota_transaction_source = OTA_TRANSACTION.read_text(encoding="utf-8")
    task_bytes = _read_constant(source, "kStorageTaskStackBytes")
    reserve_bytes = _read_constant(source, "kStorageTaskStackReserveBytes")
    if "PRAGMA locking_mode=EXCLUSIVE;" not in shot_store_source:
        raise RuntimeError("the checked SQLite startup PRAGMA was not found")
    open_source = _source_function_body(
        shot_store_source, 'extern "C" int coffee_shot_store_open(')
    if not (open_source.index("create_pending_tables(store)") <
            open_source.index("prepare_staging_statements(store,") <
            open_source.rindex("store->ready = 1;")):
        raise RuntimeError(
            "cached TEMP statements must be prepared after their schema and before readiness")
    helper_patterns = (
        r"__attribute__\s*\(\(\s*noinline\s*\)\)\s*"
        r"bool\s+storage_capture\s*\(",
        r"__attribute__\s*\(\(\s*noinline\s*\)\)\s*"
        r"void\s+storage_shot_service\s*\(",
        r"__attribute__\s*\(\(\s*noinline\s*\)\)\s*"
        r"bool\s+storage_shot_event\s*\(",
        r"__attribute__\s*\(\(\s*noinline\s*\)\)\s*"
        r"bool\s+storage_shot_loss\s*\(",
        r"__attribute__\s*\(\(\s*noinline\s*\)\)\s*"
        r"bool\s+storage_shot_query\s*\(",
        r"__attribute__\s*\(\(\s*noinline\s*\)\)\s*"
        r"bool\s+process_shot_store_event\s*\(",
        r"__attribute__\s*\(\(\s*noinline\s*\)\)\s*"
        r"bool\s+process_shot_loss_latch\s*\(",
        r"__attribute__\s*\(\(\s*noinline\s*\)\)\s*"
        r"void\s+process_shot_request\s*\(",
        r"__attribute__\s*\(\(\s*noinline\s*\)\)\s*"
        r"bool\s+storage_task_log_batch\s*\(",
        r"__attribute__\s*\(\(\s*noinline\s*\)\)\s*"
        r"bool\s+storage_task_resource_history_batch\s*\(",
    )
    if not all(re.search(pattern, source) for pattern in helper_patterns):
        raise RuntimeError("storage queue scratch must remain in noinline helpers")
    resource_source = (ROOT / "firmware/native_transport/resource_history.cpp").read_text(
        encoding="utf-8")
    resource_noinline_patterns = (
        r"extern\s+\"C\"\s+__attribute__\s*\(\(\s*noinline\s*\)\)\s*"
        r"coffee_resource_history_result_t\s+coffee_resource_history_append\s*\(",
        r"__attribute__\s*\(\(\s*noinline\s*\)\)\s*"
        r"bool\s+resource_history_recover_partial_tail\s*\(",
        r"__attribute__\s*\(\(\s*noinline\s*\)\)\s*"
        r"bool\s+resource_history_sync_and_close\s*\(",
        r"__attribute__\s*\(\(\s*noinline\s*\)\)\s*"
        r"bool\s+resource_history_rotate_current\s*\(",
        r"__attribute__\s*\(\(\s*noinline\s*\)\)\s*"
        r"bool\s+resource_history_file_size\s*\(",
    )
    if not all(re.search(pattern, resource_source)
               for pattern in resource_noinline_patterns):
        raise RuntimeError("resource file I/O helpers must retain checked stack frames")
    shot_batch_start = source.index("void storage_shot_service(")
    shot_batch_end = source.index("\nbool storage_task_log_batch(", shot_batch_start)
    shot_batch_source = source[shot_batch_start:shot_batch_end]
    if "coffee_shot_event_t" in shot_batch_source or \
            "coffee_shot_request_t" in shot_batch_source:
        raise RuntimeError("shot event and query scratch must stay in separate helpers")
    # The compiled query frame budget guards stack use. The worker startup
    # witness checks the PSRAM allocation shared by queries and close fitting.
    loop_start = source.index("void storage_service(")
    loop_end = source.index("\nbool storage_dispatch(", loop_start)
    loop_source = source[loop_start:loop_end]
    # The task schedule is exercised against the production Rust entry.
    # This gate verifies the compiled service edges and their separate frames.
    resource_batch_source = _source_function_body(
        source, "bool storage_task_resource_history_batch(bool mounted)")
    if "coffee_resource_history_append(kLogDirectory, buffer->line" \
            not in resource_batch_source or "buffer->length" not in resource_batch_source or \
            "resource_history_release(buffer)" not in resource_batch_source:
        raise RuntimeError("resource-history storage batch must return bounded PSRAM buffers")
    for scratch_type in ("coffee_capture_record_t record", "coffee_shot_event_t event",
                         "coffee_shot_request_t shot_request", "LogRequest request"):
        if scratch_type in loop_source:
            raise RuntimeError("large storage scratch remains in storage_service: %s" %
                               scratch_type)

    poc_router_source = _source_function_body(source, "void process_ota_command(")
    for call in (
            "process_usb_ota_poc_receive_begin(command, mounted)",
            "process_usb_ota_poc_receive_write(command)",
            "process_usb_ota_poc_http_stream(command, mounted)",
            "process_usb_ota_poc_receive_finish(command)",
            "process_usb_ota_poc_receive_abort(command)",
            "process_usb_ota_poc_provision(command, mounted)"):
        if call not in poc_router_source:
            raise RuntimeError("storage OTA router no longer dispatches %s" % call)
    poc_writer_source = _source_function_body(
        source, "const char *write_usb_ota_poc_block(")
    if "fwrite(buffer, 1, length" not in poc_writer_source or \
            "mbedtls_sha256_update(" not in poc_writer_source or \
            "&s_usb_ota_poc_receive_hash" not in poc_writer_source:
        raise RuntimeError("POC shared block writer must write and hash each block")

    helper_signature = (
        "coffee_usb_ota_poc_lookup_t load_usb_ota_poc_state_and_diagnostics(")
    helper_source = _source_function_body(source, helper_signature)
    helper_start = source.index(helper_signature)
    if "__attribute__((noinline))" not in source[max(0, helper_start - 80):helper_start]:
        raise RuntimeError("POC NVS record temporaries must return before SQL initialization")
    if "coffee_usb_ota_poc_nvs_load(&poc_record)" not in helper_source or \
            "coffee_usb_ota_poc_nvs_diagnostics_read(&poc_diagnostics)" not in helper_source:
        raise RuntimeError("POC NVS snapshot helper must load authority and diagnostics")
    initialize_source = _source_function_body(
        source, "bool initialize_storage(")
    helper_call = "load_usb_ota_poc_state_and_diagnostics()"
    if helper_call not in initialize_source or \
            "coffee_usb_ota_poc_record_t poc_record" in initialize_source or \
            "coffee_usb_ota_poc_diagnostics_t poc_diagnostics" in initialize_source or \
            initialize_source.index(helper_call) > initialize_source.index("refresh_catalog()") or \
            initialize_source.index(helper_call) > initialize_source.index("initialize_shot_store("):
        raise RuntimeError("POC NVS record temporaries must return before SQL initialization")

    restore_source = _source_function_body(
        source, "void process_ota_candidate_restore(")
    if "hash_file(candidate_path, command.size_bytes, actual_sha256)" not in restore_source:
        raise RuntimeError("candidate restore no longer hashes the staged candidate")
    if "ota_file_release_id(candidate_path, command.size_bytes," not in restore_source:
        raise RuntimeError("candidate restore no longer validates the release marker")
    release_source = _source_function_body(source, "bool ota_file_release_id(")
    if "coffee_ota_find_release_id(read_ota_image_file, &reader" not in release_source:
        raise RuntimeError("candidate release scan no longer uses the bounded SD reader")
    reader_source = _source_function_body(source, "size_t read_ota_image_file(")
    if "fread(destination, 1, requested_bytes, reader->file)" not in reader_source:
        raise RuntimeError("candidate release reader no longer reaches stdio fread")

    activation_source = _source_function_body(source, "bool backup_running_main(")
    if "hash_file(candidate_path, candidate_bytes, candidate_digest)" not in activation_source:
        raise RuntimeError("activation no longer revalidates the staged candidate")
    if "copy_active_main_to_backup(" not in activation_source:
        raise RuntimeError("activation no longer hashes the active image while copying it")
    copy_start = source.index("bool copy_active_main_to_backup(")
    if "__attribute__((noinline))" not in source[max(0, copy_start - 80):copy_start]:
        raise RuntimeError("active-image backup copy must retain its checked stack frame")
    if "coffee_ota_record_set_backup(" not in activation_source:
        raise RuntimeError("activation no longer persists the verified backup")
    main_ops_start = source.index("const coffee_ota_ops_t kMainOtaOps")
    main_ops_end = source.index("};", main_ops_start)
    if ".verify_file = verify_ota_file" not in source[main_ops_start:main_ops_end]:
        raise RuntimeError("activation backup verification no longer uses verify_ota_file")
    confirm_ops_start = source.index("const coffee_ota_ops_t kConfirmOtaOps")
    confirm_ops_end = source.index("};", confirm_ops_start)
    if ".verify_file" in source[confirm_ops_start:confirm_ops_end]:
        raise RuntimeError("healthy confirmation must not read the SD backup")
    confirm_transaction_source = _source_function_body(
        ota_transaction_source, "coffee_ota_confirm_running_main(")
    if "ops->verify_file" in confirm_transaction_source:
        raise RuntimeError("healthy confirmation must not revalidate the SD backup")
    backup_transaction_source = _source_function_body(
        ota_transaction_source, "bool coffee_ota_record_set_backup(")
    verify_call = "ops->verify_file(context, COFFEE_OTA_IMAGE_BACKUP, &next)"
    if verify_call not in backup_transaction_source:
        raise RuntimeError("backup transaction no longer verifies the image before persistence")
    if backup_transaction_source.index(verify_call) > \
            backup_transaction_source.index("ops->persist(context, &next)"):
        raise RuntimeError("backup transaction persists before image verification")

    nonconfirm_source = _source_function_body(
        source, "void process_ota_nonconfirm_command(")
    if "process_ota_candidate_restore(command, mounted, files)" not in nonconfirm_source or \
            "backup_running_main(command, scratch, files.journal)" not in nonconfirm_source:
        raise RuntimeError("OTA router no longer dispatches restore and activation owners")
    return task_bytes, reserve_bytes


def _statement_prefixes(rust):
    """Require the second leg of each selected statement operation in the ELF."""
    graph = rust["functions"]
    result = {}
    for bridge, target in (("coffee_stmt_prepare", "sqlite3_prepare_v2"),
                           ("coffee_stmt_step", "sqlite3_step"),
                           ("coffee_db_transaction", "sqlite3_exec")):
        todo = [pc for pc, node in graph.items() if node["name"] == bridge]
        seen = set()
        while todo:
            pc = todo.pop()
            if pc in seen or pc not in graph:
                continue
            seen.add(pc)
            node = graph[pc]
            if target in node["platform_callees"].values():
                break
            todo.extend(node["callees"])
        else:
            raise ValueError(f"unverified SQLite loan {bridge} -> {target}")
        result[bridge] = rust["retained_at_callback_bytes"][bridge]
    return result


def verify_storage(rust):
    data = rust["storage"]
    reserve = data["reserve_bytes"]
    if data.get("statement_prefix_bytes") != _statement_prefixes(rust):
        raise ValueError("unverified SQLite statement call prefixes")
    owner = rust["retained_at_callback_bytes"]["coffee_storage_task"]
    allocation = rust["platform"]["task_creations"]["coffee_storage_task"]["bytes"]
    safe = allocation - reserve - rust["port_reserve_bytes"] - rust["irq_reserve_bytes"]
    if (owner != data["owner_bytes"] or reserve != 2048
            or data["io_cap_bytes"] != FILE_CAP):
        raise ValueError("unexpected storage reserves or callback prefix")
    for op in STORAGE_OPERATIONS:
        root = rust["platform"]["roots"].get(op, {})
        node = rust["platform"]["functions"].get(root.get("address"), {})
        if node.get("name") != op or not 0 < node.get("peak_bytes", 0) <= FILE_CAP:
            raise ValueError(f"unverified storage operation {op}")
    depths = data["native_depths"]
    if set(depths) != {
        "initial mount", "staging", "mount retry", "database retry", "catalog",
        "resource history", "shot event", "shot loss", "shot query",
        "confirmation", "journal", "mount journal", "activation journal",
        "OTA files", "USB operations", "NVS setup",
    }:
        raise ValueError("missing selected storage paths")
    for name, native in depths.items():
        depth = owner + native
        if (type(native) is not int or native < 16 or native % 16 or depth > safe
                or rust["selected_task_paths"].get("Storage " + name) != {
                    "depth_bytes": depth, "available_bytes": safe}):
            raise ValueError(f"inconsistent storage budget for {name}")


def _check_elf(elf, toolchain_dir, rust=None):
    if __package__:
        from . import check_telemetry_stack as tasks
    else:
        import check_telemetry_stack as tasks
    nm = toolchain_dir / "xtensa-esp32s3-elf-nm"
    objdump = toolchain_dir / "xtensa-esp32s3-elf-objdump"
    readelf = toolchain_dir / "xtensa-esp32s3-elf-readelf"
    for tool in (nm, objdump, readelf):
        if not tool.is_file():
            raise RuntimeError("Xtensa tool not found: %s" % tool)

    source = read_data_plane_source("storage", "ota")
    source_units = dict(read_data_plane_units("storage", "ota"))
    source_units.update(read_native_units(SHOT_STORE))
    shot_store_source = read_native_source(SHOT_STORE)
    ota_transaction_source = OTA_TRANSACTION.read_text(encoding="utf-8")
    task_bytes, reserve_bytes = _check_source_invariants(
        source, shot_store_source, ota_transaction_source)

    all_symbols = _parse_symbols(_run([str(nm), "-C", "-S", str(elf)]))
    symbols = _select_symbols(all_symbols)
    staging_prepare_symbol = _select_optional_symbol(
        all_symbols, FUNCTION_MATCHERS["prepare_staging_statements"])
    initializer_part_symbol = _select_optional_symbol(
        all_symbols, _is_initialize_storage_part_symbol)
    frame_sets = _parse_frames(
        _run([str(readelf), "--debug-dump=frames", str(elf)]))
    frame_sizes = {
        key: _extract_compiled_frame(frame_sets, symbol[0], key)
        for key, symbol in symbols.items()
    }
    optional_sql_symbols = {
        "prepare_staging_statements": staging_prepare_symbol,
    }
    for name in sorted(OPTIONAL_FUNCTION_SYMBOLS -
                       {"initialize_storage_part", "prepare_staging_statements"}):
        optional_sql_symbols[name] = _select_optional_symbol(
            all_symbols, FUNCTION_MATCHERS[name])
    optional_sql_frame_failures = []
    for name, symbol in optional_sql_symbols.items():
        frame = 0 if symbol is None else _compiled_frame(frame_sets, symbol, name)
        frame_sizes[name] = frame
        if symbol is not None and frame > OPTIONAL_COMPILED_FRAME_BUDGETS[name]:
            optional_sql_frame_failures.append((
                name, frame, OPTIONAL_COMPILED_FRAME_BUDGETS[name]))
    staging_prepare_frame = frame_sizes["prepare_staging_statements"]
    initializer_part_frame = 0 if initializer_part_symbol is None else \
        _compiled_frame(frame_sets, initializer_part_symbol,
                        "initialize_storage_part")
    frame_budget_failures = list(_frame_budget_failures(frame_sizes))
    optional_part_failure = _initializer_part_frame_failure(
        initializer_part_frame) if initializer_part_symbol is not None else None
    if optional_part_failure is not None:
        frame_budget_failures.append(optional_part_failure)
    frame_budget_failures.extend(optional_sql_frame_failures)
    frame_budget_failures = tuple(frame_budget_failures)

    _require_indirect_targets(
        _indirect_call_targets(objdump, elf, symbols["load_ota_record"],
                               adjacent_only=True),
        OTA_JOURNAL_LOAD_INDIRECT_TARGETS, "OTA journal load")

    decoded_source_lines = None
    source_callers = _source_callers()
    caller_edges = {}
    for caller, callee in CALL_EDGES:
        # These logical SQL operations go through the Rust statement loan.
        # The second leg is checked in the Rust call graph below.
        if callee == "sqlite3_step":
            callee = "coffee_stmt_step"
        elif caller == "shot_store_prepare" and callee == "sqlite3_prepare_v2":
            callee = "coffee_stmt_prepare"
        if caller in ("journal_select", "ota_record_valid"):
            # The Rust ABI may schedule argument moves between loading a
            # callee and CALLX8. Resolve the register on all incoming edges.
            address, size, name = symbols[caller]
            body = _run([str(objdump), "-d", "--start-address=%#x" % address,
                         "--stop-address=%#x" % (address + size), str(elf)])
            targets = rust_stack.calls(body, address, size, frame_sizes[caller], name)
            if symbols[callee][0] not in targets:
                raise RuntimeError(f"compiled Rust call missing: {caller} -> {callee}")
            continue
        if caller not in caller_edges:
            caller_edges[caller] = _compiled_call_edges(
                objdump, elf, symbols[caller])
        edges = caller_edges[caller]
        if not _has_function_edge(edges, callee):
            # A linear disassembly can consume a call after Xtensa padding.
            # Re-enter at actual branch destinations before consulting DWARF.
            code = tasks._disassemble_blocks(objdump, elf, symbols[caller])
            edges = tuple(_parse_direct_edges(code)) + tuple(
                ("callx8", target) for target in _parse_indirect_call_targets(
                    code, adjacent_only=True))
        if not _has_function_edge(edges, callee) and caller in source_callers:
            if decoded_source_lines is None:
                decoded_source_lines = _run([
                    str(readelf), "--debug-dump=decodedline", str(elf)])
            call_locations = _source_call_locations_for_edge(
                source_units, caller, callee)
            for actual_source_name, source_line in call_locations:
                edges = tuple(edges) + _source_line_direct_edges(
                    objdump, elf, symbols[caller], decoded_source_lines,
                    actual_source_name, (source_line,))
        _require_direct_call_edge(caller, callee, edges)
        caller_edges[caller] = edges

    initializer_symbols = dict(symbols)
    if initializer_part_symbol is not None:
        initializer_symbols["initialize_storage_part"] = initializer_part_symbol
    for caller, callee in _initializer_call_edges(
            initializer_part_symbol is not None):
        edges = _compiled_call_edges(objdump, elf, initializer_symbols[caller])
        if not any(FUNCTION_MATCHERS[callee](target)
                   for _kind, target in edges):
            raise RuntimeError("compiled direct call edge missing: %s -> %s" %
                               (caller, callee))

    storage_helper_matchers = (
        ("capture", lambda name: "storage_capture" in name),
        ("shot", lambda name: "storage_shot_service" in name),
        ("log", lambda name: "storage_task_log_batch" in name),
        ("resource", lambda name:
            "storage_task_resource_history_batch" in name),
    )
    storage_helpers = tuple(
        _select_optional_symbol(all_symbols, matcher)
        for _label, matcher in storage_helper_matchers)
    if any(symbol is not None for symbol in storage_helpers) and \
            any(symbol is None for symbol in storage_helpers):
        raise RuntimeError("compiled storage scratch helper split is incomplete")
    compiled_storage_helper_frames = None
    if all(symbol is not None for symbol in storage_helpers):
        loop_edges = caller_edges["storage_service"]
        for (label, matcher), helper in zip(storage_helper_matchers,
                                            storage_helpers):
            if not any(matcher(target) for _kind, target in loop_edges):
                raise RuntimeError("compiled storage loop does not call %s helper" %
                                   label)
        compiled_storage_helper_frames = tuple(
            _compiled_frame(frame_sets, helper,
                            "storage_task_%s_batch" % label)
            for (label, _matcher), helper in zip(storage_helper_matchers,
                                                 storage_helpers))

    router = _select_optional_symbol(
        all_symbols, _is_process_ota_dispatcher_symbol)
    confirm_handler = _select_optional_symbol(
        all_symbols, _is_process_ota_confirm_symbol)
    nonconfirm_handler = _select_optional_symbol(
        all_symbols, _is_process_ota_nonconfirm_symbol)
    if router is None:
        raise RuntimeError("OTA router is missing from the ELF")
    if (confirm_handler is None) != (nonconfirm_handler is None):
        raise RuntimeError("compiled OTA confirmation split is incomplete")
    split_confirmation_route = confirm_handler is not None
    poc_writer_targets = _indirect_call_targets(
        objdump, elf, symbols["write_usb_ota_poc_block"])
    if not {"fwrite", "mbedtls_sha256_update"}.issubset(poc_writer_targets):
        raise RuntimeError("compiled POC shared writer no longer writes and hashes blocks")
    loop_edges = _compiled_call_edges(objdump, elf, symbols["storage_service"])
    if not any("process_ota_command" in target for _kind, target in loop_edges):
        raise RuntimeError("compiled direct call edge missing: storage_service -> process_ota_command")
    router_frame = _compiled_frame(frame_sets, router, "process_ota_command")
    confirm_handler_frame = 0
    confirm_core_frame = 0
    nonconfirm_frame = 0
    confirmation_core = router
    if split_confirmation_route:
        noinline_patterns = (
            r"__attribute__\s*\(\(\s*noinline\s*\)\)\s*"
            r"void\s+process_ota_command\s*\(",
            r"__attribute__\s*\(\(\s*noinline\s*\)\)\s*"
            r"void\s+process_ota_confirm_command\s*\(",
            r"__attribute__\s*\(\(\s*noinline\s*\)\)\s*"
            r"void\s+process_ota_nonconfirm_command\s*\(",
        )
        if not all(re.search(pattern, source) for pattern in noinline_patterns):
            raise RuntimeError("OTA router and command handlers must remain noinline")
        router_edges = _reachable_direct_edges(objdump, elf, router)
        if not any(_is_process_ota_confirm_symbol(target)
                   for _kind, target in router_edges):
            raise RuntimeError("compiled call edge missing: OTA router -> confirmation handler")
        if not any(_is_process_ota_nonconfirm_symbol(target)
                   for _kind, target in router_edges):
            raise RuntimeError("compiled call edge missing: OTA router -> non-confirm handler")
        confirm_handler_frame = _compiled_frame(
            frame_sets, confirm_handler, "process_ota_confirm_command")
        nonconfirm_frame = _compiled_frame(
            frame_sets, nonconfirm_handler, "process_ota_nonconfirm_command")
        confirmation_core = confirm_handler
        confirm_edges = _compiled_call_edges(objdump, elf, confirm_handler)
        if not any(FUNCTION_MATCHERS["confirm_running_main"](target)
                   for _kind, target in confirm_edges):
            confirm_image = _select_optional_symbol(
                all_symbols, lambda name: "confirm_running_image" in name)
            if confirm_image is None:
                raise RuntimeError("confirmation handler reaches no compiled confirmation core")
            if not any(FUNCTION_MATCHERS["confirm_running_main"](target)
                       for _kind, target in _compiled_call_edges(objdump, elf, confirm_image)):
                raise RuntimeError("compiled call edge missing: confirm_running_image -> main confirmation")
            confirm_core_frame = _compiled_frame(
                frame_sets, confirm_image, "confirm_running_image")
            confirmation_core = confirm_image
        print("  confirmation router: %d B  %s" %
              (router_frame, router[2]))
        print("  confirmation handler: %d B  %s" %
              (confirm_handler_frame, confirm_handler[2]))
        if confirm_core_frame:
            print("  confirmation core:   %d B  %s" %
                  (confirm_core_frame, confirmation_core[2]))
        print("  non-confirm dispatcher is outside the confirmation call path")
    else:
        # Negative control for pre-split ELFs: the old giant dispatcher was
        # itself on the hash path and must fail the read-path reserve below.
        legacy_edges = _compiled_call_edges(objdump, elf, router)
        if not any(FUNCTION_MATCHERS["confirm_running_main"](target)
                   for _kind, target in legacy_edges):
            raise RuntimeError("legacy OTA dispatcher does not expose the confirmation path")
        print("  legacy OTA dispatcher on confirmation path: %d B  %s" %
              (router_frame, router[2]))

    confirm_source_start = source.index("bool confirm_running_image(")
    confirm_source_end = source.index("\n}", confirm_source_start)
    confirm_source = source[confirm_source_start:confirm_source_end]
    if "load_ota_record(journal)" not in confirm_source:
        raise RuntimeError("confirmation no longer validates a fresh durable journal")
    confirm_ops_start = source.index("const coffee_ota_ops_t kConfirmOtaOps")
    confirm_ops_end = source.index("};", confirm_ops_start)
    if ".verify_file" in source[confirm_ops_start:confirm_ops_end]:
        raise RuntimeError("healthy confirmation must not read the SD backup")
    confirm_transaction_source = _source_function_body(
        ota_transaction_source, "coffee_ota_confirm_running_main(")
    if "ops->verify_file" in confirm_transaction_source:
        raise RuntimeError("healthy confirmation must not revalidate the SD backup")

    nonconfirm_owner = nonconfirm_handler if split_confirmation_route else router
    nonconfirm_owner_edges = _compiled_call_edges(objdump, elf, nonconfirm_owner)
    candidate_restore_symbol = _select_optional_symbol(
        all_symbols, lambda name: "process_ota_candidate_restore" in name)
    backup_running_symbol = _select_optional_symbol(
        all_symbols, lambda name: "backup_running_main" in name)
    ota_release_symbol = _select_optional_symbol(
        all_symbols, lambda name: "ota_file_release_id" in name)

    candidate_owner = nonconfirm_owner
    if candidate_restore_symbol is not None:
        if not any("process_ota_candidate_restore" in target
                   for _kind, target in nonconfirm_owner_edges):
            raise RuntimeError("compiled non-confirm owner does not dispatch candidate restore")
        candidate_owner = candidate_restore_symbol
    candidate_edges = _compiled_call_edges(objdump, elf, candidate_owner)
    if not any(FUNCTION_MATCHERS["hash_file"](target)
               for _kind, target in candidate_edges):
        raise RuntimeError("compiled candidate restore path no longer reaches hash_file")
    release_owner = candidate_owner
    if ota_release_symbol is not None:
        if not any("ota_file_release_id" in target
                   for _kind, target in candidate_edges):
            raise RuntimeError("compiled candidate restore does not reach ota_file_release_id")
        release_owner = ota_release_symbol
    if not any(FUNCTION_MATCHERS["coffee_ota_find_release_id"](target)
               for _kind, target in _compiled_call_edges(objdump, elf, release_owner)):
        raise RuntimeError("compiled candidate restore no longer reaches the release scanner")

    activation_owner = nonconfirm_owner
    if backup_running_symbol is not None:
        if not any("backup_running_main" in target
                   for _kind, target in nonconfirm_owner_edges):
            raise RuntimeError("compiled non-confirm owner does not dispatch activation preparation")
        activation_owner = backup_running_symbol
    activation_edges = _compiled_call_edges(objdump, elf, activation_owner)
    if not any(FUNCTION_MATCHERS["hash_file"](target)
               for _kind, target in activation_edges):
        raise RuntimeError("compiled activation preparation no longer hashes the staged candidate")
    if not any(FUNCTION_MATCHERS["coffee_ota_record_set_backup"](target)
               for _kind, target in activation_edges):
        raise RuntimeError("compiled activation preparation no longer persists the verified backup")

    journal_path_frames = tuple(
        frame_sizes[key] for key in (
            "load_ota_record", "journal_load", "journal_read", "journal_select",
            "ota_record_valid", "ota_record_crc32"))

    initializer_part_present = initializer_part_symbol is not None
    startup_path = _initializer_path(STARTUP_PATH, initializer_part_present)
    retry_mount_path = _initializer_path(RETRY_MOUNT_PATH,
                                         initializer_part_present)

    # Callers in the combined gate pass the freshly decoded graph in
    # memory. Running this tool independently requires the same evidence.
    if rust is None:
        rust = {}
        rust_stack.check(objdump, elf, all_symbols, frame_sets, rust)
        tasks.verify_port_layout(objdump, elf, all_symbols)
    # Charge the loan in addition to the SQLite ENTRY. sqlite3_exec also
    # prepares SQL internally without passing through the Rust adapter.
    prefixes = _statement_prefixes(rust)
    frame_sizes["shot_store_prepare"] += prefixes["coffee_stmt_prepare"]
    frame_sizes["sqlite3_step"] += prefixes["coffee_stmt_step"]
    frame_sizes["run_transaction"] += prefixes["coffee_db_transaction"]
    owner = rust["retained_at_callback_bytes"]["coffee_storage_task"]
    table = tasks._select_symbol(all_symbols, "storage driver",
                                 lambda name: name.endswith("::storage_driver"))
    tasks._verify_callbacks(objdump, elf, table, [symbols["storage_dispatch"][0], 0])
    # Charge all retained Rust frames on every return through this driver.
    frame_sizes["storage_dispatch"] += owner
    if "coffee_admission_step" in rust["retained_at_callback_bytes"]:
        raise RuntimeError("SQLite admission must return before driver I/O")
    frame_sizes["coffee_admission_step"] = rust["entry_peaks_bytes"]["coffee_admission_step"]

    def selected_path_depth(path):
        return sum(initializer_part_frame if key == "initialize_storage_part" else
                   frame_sizes[key] for key in path)

    startup_depth = selected_path_depth(startup_path)
    staging_path = STAGING_PREPARE_PATH if staging_prepare_symbol is not None \
        else STAGING_PREPARE_INLINE_PATH
    staging_prepare_depth = _max_compiled_path_depth(frame_sizes, (staging_path,))
    retry_mount_depth = selected_path_depth(retry_mount_path)
    retry_store_depth = sum(frame_sizes[key] for key in RETRY_STORE_PATH)
    port = tasks.FIXED_PORT_RESERVE_BYTES + tasks.MINIMUM_IRQ_ADMISSION_BYTES
    safe_depth = task_bytes - reserve_bytes - port
    task_loop_edges = _compiled_call_edges(objdump, elf, symbols["storage_dispatch"])
    task_loop_kind = next(
        kind for kind, target in task_loop_edges
        if FUNCTION_MATCHERS["storage_service"](target))
    steady_outer_depth = frame_sizes["storage_service"]
    if task_loop_kind not in ("j", "j.l"):
        steady_outer_depth += frame_sizes["storage_dispatch"]
    poc_nvs_initialization_depths = _usb_ota_poc_nvs_initialization_depths(
        frame_sizes["storage_dispatch"], steady_outer_depth, frame_sizes,
        initializer_part_frame)

    initializer_frame_depth = frame_sizes["initialize_storage"] + \
        initializer_part_frame

    catalog_owner_depths = (
        ("startup", frame_sizes["storage_dispatch"] +
         initializer_frame_depth + frame_sizes["refresh_catalog"]),
        ("mount retry", steady_outer_depth +
         initializer_frame_depth + frame_sizes["refresh_catalog"]),
        ("capture rollover", steady_outer_depth +
         frame_sizes["storage_capture"] + frame_sizes["refresh_catalog"]),
        ("log request", steady_outer_depth +
         frame_sizes["storage_task_log_batch"] + frame_sizes["refresh_catalog"]),
    )
    catalog_owner_depth = max(depth for _name, depth in catalog_owner_depths)
    resource_history_owner_depth = _resource_history_guarded_depth(
        frame_sizes, steady_outer_depth)
    shot_event_owner_depth = _shot_event_owner_depth(
        frame_sizes, steady_outer_depth)
    shot_loss_owner_depth = _shot_loss_owner_depth(
        frame_sizes, steady_outer_depth)
    shot_query_store_frame = _shot_query_store_frame(frame_sizes)
    shot_query_root = sum(frame_sizes[key] for key in (
        "storage_shot_service", "storage_shot_query",
        "process_shot_request")) + steady_outer_depth
    recipe_sql_frame = max(frame_sizes["sqlite3_step"], sum(
        frame_sizes[key] for key in SHOT_STORE_SQL_PREPARE_PATH))
    shot_query_owner_depth = shot_query_root + max(
        shot_query_store_frame + frame_sizes["sqlite3_step"],
        _recipe_revision_store_frame(frame_sizes) + recipe_sql_frame)
    shot_query_error_depth = sum(frame_sizes[key] for key in (
        "storage_shot_service", "storage_shot_query",
        "process_shot_request", "set_job")) + steady_outer_depth
    shot_owner_depth = _shot_owner_depth(
        frame_sizes, steady_outer_depth, shot_query_owner_depth,
        shot_query_error_depth)

    confirm_main_frame = frame_sizes["confirm_running_main"]
    # The adapter stages the record until successful acknowledgement.
    # No Rust frame survives an I/O command. Charge the full internal cap
    # in addition to the out-of-line adapter and verified I/O cap.
    if any(name == "coffee_ota_advance" for _, _, name in all_symbols):
        confirm_main_frame += rust_stack.MAX_INTERNAL_BYTES
        for helper in ("ota_run_plan", "fail"):
            confirm_main_frame += max((
                _compiled_frame(frame_sets, sym, helper) for sym in all_symbols
                if sym[2] == helper or sym[2].startswith((helper + "$", helper + "."))),
                default=0)
    hash_frame = frame_sizes["hash_file"]
    confirmation_path_depth = _confirmation_guarded_depth((
        steady_outer_depth, router_frame, confirm_handler_frame,
        confirm_core_frame, confirm_main_frame))
    journal_decode_depth = _journal_decode_depth(
        frame_sizes["journal_read"], frame_sizes["journal_select"],
        frame_sizes["ota_record_valid"], frame_sizes["ota_record_crc32"])
    # The reader returns before selection runs. Include the checked Rust
    # subtrees (including ROM leaves) on both paths through the driver.
    roots = rust["entry_peaks_bytes"]
    journal_decode_depth = max(journal_decode_depth,
        frame_sizes["journal_read"] + roots["coffee_ota_record_valid"],
        roots["coffee_ota_record_select"])
    journal_io = _journal_guarded_depth((
        frame_sizes["load_ota_record"], frame_sizes["journal_load"],
        journal_decode_depth))
    _require_direct_call_edge("confirmation", "load_ota_record",
                              _compiled_call_edges(objdump, elf, confirmation_core))
    journal_depth = (steady_outer_depth + router_frame + confirm_handler_frame +
                     confirm_core_frame + journal_io)
    mount_journal_depth = (max(steady_outer_depth, frame_sizes["storage_dispatch"])
                           + initializer_frame_depth + journal_io)

    ota_owner_frames = [steady_outer_depth, router_frame]
    if split_confirmation_route:
        ota_owner_frames.append(nonconfirm_frame)
    candidate_restore_helper_frame = 0 if candidate_restore_symbol is None else \
        _compiled_frame(frame_sets, candidate_restore_symbol,
                        "process_ota_candidate_restore")
    backup_running_helper_frame = 0 if backup_running_symbol is None else \
        _compiled_frame(frame_sets, backup_running_symbol, "backup_running_main")
    reuse = _select_optional_symbol(
        all_symbols, lambda name: "ota_backup_matches_candidate" in name)
    reuse_frame = 0
    if reuse is not None:
        if not any("ota_backup_matches_candidate" in target for _, target in activation_edges):
            raise RuntimeError("missing activation backup reuse edge")
        reuse_frame = _compiled_frame(frame_sets, reuse, "ota_backup_matches_candidate")
    reuse_edges = activation_edges if reuse is None else _compiled_call_edges(objdump, elf, reuse)
    _require_direct_call_edge("activation", "load_ota_record", reuse_edges)
    _require_direct_call_edge("backup reuse", "verify_ota_file", reuse_edges)
    reuse_owner = sum(ota_owner_frames) + backup_running_helper_frame + reuse_frame
    activation_journal_depth = reuse_owner + journal_io
    backup_copy_symbol = symbols["copy_active_main_to_backup"]
    backup_copy_owner = nonconfirm_owner if backup_running_symbol is None else \
        backup_running_symbol
    if not any("copy_active_main_to_backup" in target
               for _kind, target in _compiled_call_edges(objdump, elf, backup_copy_owner)):
        raise RuntimeError("compiled activation path no longer calls the bounded backup copier")
    backup_copy_helper_frame = _compiled_frame(
        frame_sets, backup_copy_symbol, "copy_active_main_to_backup")
    ota_release_helper_frame = 0 if ota_release_symbol is None else \
        _compiled_frame(frame_sets, ota_release_symbol, "ota_file_release_id")
    hash_frame = frame_sizes["hash_file"]
    candidate_restore_hash_depth = _file_hash_guarded_depth(
        tuple(ota_owner_frames) + (candidate_restore_helper_frame,), hash_frame)
    candidate_release_scan_depth = _release_scan_guarded_depth(
        tuple(ota_owner_frames) +
        (candidate_restore_helper_frame, ota_release_helper_frame),
        frame_sizes["coffee_ota_find_release_id"],
        frame_sizes["read_ota_image_file"])
    activation_candidate_hash_depth = _file_hash_guarded_depth(
        tuple(ota_owner_frames) + (backup_running_helper_frame,), hash_frame)
    activation_backup_verify_depth = _file_hash_guarded_depth(
        tuple(ota_owner_frames) + (
            backup_running_helper_frame,
            frame_sizes["coffee_ota_record_set_backup"],
            frame_sizes["verify_ota_file"]), hash_frame)
    activation_backup_copy_depth = sum(
        tuple(ota_owner_frames) +
        (backup_running_helper_frame, backup_copy_helper_frame)) + \
        FILE_CAP
    ota_file_depths = {
        "candidate restore hash": candidate_restore_hash_depth,
        "candidate release scan": candidate_release_scan_depth,
        "activation candidate hash": activation_candidate_hash_depth,
        "activation backup copy": activation_backup_copy_depth,
        "activation backup verification": activation_backup_verify_depth,
        "reuse backup verification": _file_hash_guarded_depth(
            (reuse_owner, frame_sizes["verify_ota_file"]), hash_frame),
    }
    poc_storage_depths = _usb_ota_poc_storage_depths(
        (steady_outer_depth, router_frame), frame_sizes,
        # Each Rust operation returns before the adapter starts I/O. Include
        # the Rust cap even if the driver cap is reduced in the future.
        io_allowance=max(FILE_CAP, rust_stack.MAX_INTERNAL_BYTES))

    known_depth = max(startup_depth, staging_prepare_depth,
                      retry_mount_depth, retry_store_depth,
                      confirmation_path_depth, journal_depth,
                      mount_journal_depth, activation_journal_depth,
                      resource_history_owner_depth,
                      *ota_file_depths.values(),
                      *poc_nvs_initialization_depths.values(),
                      *poc_storage_depths.values())
    all_guarded_depth = max(known_depth, catalog_owner_depth, shot_owner_depth)
    depths = {
        "initial mount": startup_depth, "staging": staging_prepare_depth,
        "mount retry": retry_mount_depth, "database retry": retry_store_depth,
        "catalog": catalog_owner_depth, "resource history": resource_history_owner_depth,
        "shot event": shot_event_owner_depth, "shot loss": shot_loss_owner_depth,
        "shot query": max(shot_query_owner_depth, shot_query_error_depth),
        "confirmation": confirmation_path_depth, "journal": journal_depth,
        "mount journal": mount_journal_depth, "activation journal": activation_journal_depth,
        "OTA files": max(ota_file_depths.values()),
        "USB operations": max(poc_storage_depths.values()),
        "NVS setup": max(poc_nvs_initialization_depths.values()),
    }
    if max(depths.values()) != all_guarded_depth:
        raise RuntimeError("missing storage owner path")
    rust["storage"] = {
        "owner_bytes": owner, "reserve_bytes": reserve_bytes,
        "io_cap_bytes": FILE_CAP, "statement_prefix_bytes": prefixes,
        "native_depths": {name: depth - owner for name, depth in depths.items()},
    }
    paths = rust.setdefault("selected_task_paths", {})
    for name, depth in depths.items():
        paths["Storage " + name] = {"depth_bytes": depth, "available_bytes": safe_depth}
    print("Rust storage task retains %d B across driver calls" % owner)
    print("Compiled storage-task startup and OTA path checks for %s" % elf)
    for key in startup_path:
        if key == "initialize_storage_part":
            print("  %-25s %4d B  %s" %
                  (key, initializer_part_frame, initializer_part_symbol[2]))
        else:
            print("  %-25s %4d B  %s" %
                  (key, frame_sizes[key], symbols[key][2]))
    print("  initializer topology: %s" %
          ("outlined part" if initializer_part_present else "direct"))
    print("  initial SQLite depth: %d B" % startup_depth)
    print("  cached TEMP statement compilation depth: %d B" %
          staging_prepare_depth)
    if staging_prepare_symbol is None:
        print("  cached TEMP preparation helper: inlined into SQLite open owner")
    else:
        print("  cached TEMP preparation helper frame: %d B" %
              staging_prepare_frame)
    print("  mount-retry SQLite depth (wrapper+loop conservative): %d B" %
          retry_mount_depth)
    print("  store-retry SQLite depth (wrapper+loop conservative): %d B" %
          retry_store_depth)
    print("  worst guarded startup/OTA depth: %d B" % known_depth)
    print("  configured stack:   %d B" % task_bytes)
    print("  required reserve:   %d B plus %d B for the port and interrupts" % (reserve_bytes, port))
    print("  safe depth limit:   %d B" % safe_depth)
    print("  steady loop outer frames: %d B (tail transfer=%s; deeper calls excluded)" %
          (steady_outer_depth, task_loop_kind in ("j", "j.l")))
    print("  catalog compiled owner chains (filesystem descent excluded): %s" %
          ", ".join("%s=%d B" % item for item in catalog_owner_depths))
    print("  resource-history guarded storage path: %d B (includes bounded SD I/O allowance)" %
          resource_history_owner_depth)
    print("  shot event SQL owner-chain depth: %d B "
          "(prepared-query and finalization transaction frames included)" %
          shot_event_owner_depth)
    print("  shot loss owner-chain depth: %d B (snapshot and staged cleanup including SQL)" %
          shot_loss_owner_depth)
    print("  shot query/error owner-chain max: %d B" %
          max(shot_query_owner_depth, shot_query_error_depth))
    print("  shot event/loss/query/error owner-chain max: %d B" % shot_owner_depth)
    print("  worst checked path depth: %d B" % all_guarded_depth)
    print("  selected compiled frame budgets: bindings=%d B, shot helpers=%d B, catalog=%d B" %
          (COMPILED_FRAME_BUDGETS["coffee_uart_control_poll"],
           COMPILED_FRAME_BUDGETS["storage_shot_event"],
           COMPILED_FRAME_BUDGETS["refresh_catalog"]))
    print("  brew status/command/boxing frames: %d/%d/%d B" %
          (frame_sizes["coffee_uart_brew_status"],
           frame_sizes["brew_issue_command"], frame_sizes["brew_status_object"]))
    if compiled_storage_helper_frames is not None:
        print("  returned-before-OTA queue helper frames: capture=%d shot=%d log=%d resource=%d B" %
              compiled_storage_helper_frames)
    else:
        print("  legacy ELF retains queue scratch in storage_service")
    if split_confirmation_route:
        print("  non-confirm dispatcher frame: %d B (excluded from confirmation path)" %
              nonconfirm_frame)
    print("  confirmation native frames: outer=%d router=%d handler=%d core=%d "
          "confirm=%d" % (
              steady_outer_depth, router_frame, confirm_handler_frame,
              confirm_core_frame, confirm_main_frame))
    print("  storage driver cap: %d B" %
          FILE_CAP)
    print("  guarded confirmation path depth: %d B" % confirmation_path_depth)
    print("  guarded journal depth: confirmation=%d B, mount=%d B, activation=%d B" %
          (journal_depth, mount_journal_depth, activation_journal_depth))
    print("  guarded candidate/activation file paths: %s" %
          ", ".join("%s=%d B" % item for item in ota_file_depths.items()))
    print("  guarded dual-slot POC storage paths: %s" %
          ", ".join("%s=%d B" % item for item in poc_storage_depths.items()))
    print("  guarded dual-slot POC NVS initialization paths: %s" %
          ", ".join("%s=%d B" % item
                    for item in poc_nvs_initialization_depths.items()))
    print("  fresh journal/CRC compiled frames (individual, not a summed path): "
          "load=%d load-detail=%d read=%d select=%d validate=%d crc=%d B" %
          journal_path_frames)
    if journal_depth > safe_depth:
        print("FAIL: fresh-journal/CRC path exceeds reserve budget by %d B" %
              (journal_depth - safe_depth))
        return 1
    if confirmation_path_depth > safe_depth:
        print("FAIL: confirmation path exceeds reserve budget by %d B" %
              (confirmation_path_depth - safe_depth))
        return 1
    for path_name, path_depth in ota_file_depths.items():
        if path_depth > safe_depth:
            print("FAIL: %s path exceeds reserve budget by %d B" %
                  (path_name, path_depth - safe_depth))
            return 1
    if resource_history_owner_depth > safe_depth:
        print("FAIL: resource-history path exceeds reserve budget by %d B" %
              (resource_history_owner_depth - safe_depth))
        return 1
    for path_name, path_depth in poc_storage_depths.items():
        if path_depth > safe_depth:
            print("FAIL: %s path exceeds reserve budget by %d B" %
                  (path_name, path_depth - safe_depth))
            return 1
    for path_name, path_depth in poc_nvs_initialization_depths.items():
        if path_depth > safe_depth:
            print("FAIL: %s path exceeds reserve budget by %d B" %
                  (path_name, path_depth - safe_depth))
            return 1
    if steady_outer_depth > task_bytes:
        print("FAIL: steady task+loop frames exceed stack capacity by %d B" %
              (steady_outer_depth - task_bytes))
        return 1
    if known_depth > safe_depth:
        print("FAIL: known path exceeds the reserve budget by %d B" %
              (known_depth - safe_depth))
        return 1
    if all_guarded_depth > safe_depth:
        print("FAIL: storage owner path exceeds the reserve budget by %d B" %
              (all_guarded_depth - safe_depth))
        return 1
    if catalog_owner_depth > safe_depth or shot_owner_depth > safe_depth:
        print("FAIL: compiled storage owner-chain frames exceed the reserve")
        return 1
    if frame_budget_failures:
        for name, frame, budget in frame_budget_failures:
            print("FAIL: %s frame is %d B; budget is %d B" %
                  (name, frame, budget))
        return 1
    print("PASS: guarded paths retain at least %d B" %
          (task_bytes - port - all_guarded_depth))
    return 0


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("elf", type=Path, help="linked Xtensa firmware ELF")
    parser.add_argument("--toolchain-dir", type=Path, required=True,
                        help="directory containing xtensa-esp32s3-elf-nm/objdump/readelf")
    args = parser.parse_args(argv)
    try:
        return _check_elf(args.elf, args.toolchain_dir)
    except (OSError, RuntimeError) as exc:
        print("ERROR: %s" % exc, file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
