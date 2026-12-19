"""Bound the linked Coffee Rust call graph on the ESP32-S3.

Track possible code addresses in the windowed ABI, joining facts at branches
and around loops until stable. No extrapolation from source-level frame sizes.
An unknown instruction, stack adjustment, target, or cycle blocks the build.
"""
from collections import deque
import hashlib
import os
from pathlib import Path
import re
import subprocess


# The pinned IDF ROM image contains jump veneers and the leaf implementations.
# The hash covers the veneers, auxiliary unaligned memcpy code and loop bodies.
ROM_SHA256 = "c0ce0f338d1de1bdc6efbef1591779a2a42c1ab7d759d3c6ae8ae63a7dd34cfd"
ROM_LEAVES = {
    # veneer      implementation  entry bytes
    0x400011E8: ("memset",   0x400570C8, 16),
    0x400011F4: ("memcpy",   0x40056F44, 16),
    0x40001200: ("memmove",  0x4005703C, 32),
    0x4000120C: ("memcmp", 0x40056EB0, 32),
    0x40001224: ("strncpy", 0x400557AC, 16),
    0x40001248: ("strlen", 0x40055698, 16),
    0x40001C38: ("_xtos_set_intlevel", 0x400559CC, 16),
    0x40002184: ("__adddf3", 0x400547C4, 16),
    0x400021B4: ("__ashldi3", 0x400560D8, 16),
    0x40002250: ("__divdf3", 0x40054B98, 16),
    0x4000225C: ("__divdi3", 0x400563A0, 32),
    0x40002274: ("__divsf3", 0x40056124, 16),
    0x4000228C: ("__eqdf2", 0x400336DC, 16),
    0x400022A4: ("__extendsfdf2", 0x40054E78, 16),
    0x400022C8: ("__fixdfdi", 0x40054D08, 16),
    0x400022D4: ("__fixdfsi", 0x40054CBC, 16),
    0x400022F8: ("__fixunsdfsi", 0x40054D74, 16),
    0x40002304: ("__fixunssfdi", 0x40054728, 16),
    0x4000231C: ("__floatdidf", 0x400562A4, 16),
    0x40002334: ("__floatsidf", 0x40056260, 16),
    0x4000234C: ("__floatundidf", 0x40056294, 16),
    0x40002358: ("__floatundisf", 0x400561CC, 16),
    0x40002364: ("__floatunsidf", 0x40056254, 16),
    0x40002388: ("__gedf2", 0x4003379C, 16),
    0x400023A0: ("__gtdf2", 0x40033710, 16),
    0x400023B8: ("__ledf2", 0x40033738, 16),
    0x400023DC: ("__ltdf2", 0x400337C4, 16),
    0x400023F4: ("__moddi3", 0x4005664C, 32),
    0x40002418: ("__muldf3", 0x400335C0, 32),
    0x4000246C: ("__nedf2", 0x400336DC, 16),
    0x40002478: ("__negdf2", 0x400334D0, 16),
    0x400024FC: ("__subdf3", 0x40054920, 16),
    0x4000252C: ("__truncdfsf2", 0x40054DD4, 16),
    0x40002544: ("__udivdi3", 0x400568FC, 32),
    0x40002574: ("__umoddi3", 0x40056B6C, 32),
    0x4000258C: ("__unorddf2", 0x40033828, 16),
}
MATH_HELPERS = {"log", "__ieee754_log", "pow", "__ieee754_pow", "fabs", "finite",
                "__math_oflow", "__math_uflow", "scalbn", "nan", "xflow", "with_errno",
                "expf", "__ieee754_expf", "finitef", "__math_oflowf", "__math_uflowf",
                "xflowf", "with_errnof", "__errno", "__getreent", "sqrt", "__ieee754_sqrt",
                "llround", "lrint", "powf", "__ieee754_powf", "fabsf", "scalbnf",
                "logf", "__ieee754_logf", "hypotf", "__ieee754_hypotf", "nanf"}
PRESSURE = "coffee_pressure_acquisition_step"
# Keep the per-call cap for all reusable entries, including the storage
# subroutines whose caller budgets depend on it. The brew task now owns
# the calculation previously behind a C call. Freeze its *entire* synchronous
# peak at the previous linked depth, including all platform descendants.
MAX_INTERNAL_BYTES = 880
COMPLETE_TASK_CAPS = {"coffee_brew_task": 1952}
# The old 224-byte schedule called back through C before re-entering an
# independently capped Rust operation. The direct Rust task must fit in
# their sum, with each operation still checked against MAX_INTERNAL_BYTES.
INTERNAL_CAPS = {**COMPLETE_TASK_CAPS, "coffee_storage_task": 224 + MAX_INTERNAL_BYTES}
# In addition to the internal cap, check these workers a second time
# from their entry point with every native import expanded.
TASK_STACK = {"coffee_brew_task": 4096, "coffee_telemetry_task": 4096,
              "coffee_uart_worker_task": 5120, "coffee_uart_supervisor_task": 4096,
              "coffee_pump_task": 3584, "coffee_scale_task": 4096,
              "coffee_touch_task": 3072, "coffee_display_task": 4096}
JOURNAL_READ = {"coffee_journal_open", "coffee_journal_read", "coffee_journal_tail",
                "coffee_journal_close"}
JOURNAL_WRITE = {"coffee_journal_write", "coffee_journal_flush", "coffee_journal_sync"}
SLOT_DRIVERS = JOURNAL_READ | JOURNAL_WRITE | {
    "coffee_queue_take",
    "coffee_slot_lock", "coffee_slot_clock", "coffee_slot_free",
    "coffee_slot_remove", "coffee_slot_open", "coffee_slot_unbuffered",
    "coffee_slot_write", "coffee_slot_sync", "coffee_slot_close",
    "coffee_slot_hash_begin", "coffee_slot_hash_update", "coffee_slot_hash_end",
    "coffee_slot_hash_free",
    "coffee_slot_main", "coffee_slot_release_id",
    "coffee_slot_alloc", "coffee_stage_directory", "coffee_stage_size",
    "coffee_stage_reader", "coffee_stage_read", "coffee_stage_open", "coffee_stage_discard",
    "coffee_stage_rename", "coffee_stage_dma",
    "coffee_stage_metrics",
    "coffee_stage_panic",
    "coffee_stage_running", "coffee_stage_layout", "coffee_stage_verify",
    "coffee_stage_state", "coffee_stage_wait",
    "coffee_slot_health", "coffee_slot_mark_valid",
    "coffee_slot_read", "coffee_slot_select_recovery", "coffee_slot_restart",
    "coffee_slot_yield", "coffee_storage_transition",
}
NVS_READ = {"coffee_kv_open", "coffee_kv_blob", "nvs_close"}
NVS_WRITE = {"coffee_kv_open", "nvs_set_blob", "nvs_set_u64", "nvs_commit", "nvs_close"}
QUEUE = {"coffee_queue_" + op for op in ("available", "send", "pause")}
PRODUCERS = {"coffee_usb_receive_open", "coffee_usb_receive_next"} | {"coffee_data_plane_ota_" + op for op in (
    "upload_begin", "candidate_restore", "upload_stream", "upload_complete", "activate",
    "confirm_boot",
)} | {"coffee_data_plane_usb_ota_poc_" + op for op in (
    "http_receive_begin", "http_receive_stream", "http_receive_complete",
    "http_receive_abort", "provision", "activate", "activate_expected",
)}
UART_BOOT_IO = {"coffee_uart_" + op for op in (
    "core_storage", "events", "control_lock", "tx_lock", "claim", "release", "spawn",
)}
DISPLAY_CAPTURE_IO = {"coffee_display_capture_" + op for op in (
    "runtime", "lock", "unlock", "alloc", "rgb", "clock",
)} | {"coffee_display_geometry_snapshot"}
DISPLAY_LAYOUT_IO = {"coffee_layout_" + op for op in (
    "allocate", "lock", "unlock",
)} | {"coffee_display_geometry_snapshot", "coffee_slot_lock", "coffee_slot_clock"}
DISPLAY_LAYOUT = {
    "coffee_data_plane_display_ui_error": {"coffee_slot_lock"},
    "coffee_layout_open": {"coffee_layout_allocate", "coffee_slot_lock"},
    "coffee_data_plane_display_ui_validate_for_geometry": {"coffee_display_geometry_snapshot"},
    "coffee_data_plane_display_ui_submit_for_geometry": {
        "coffee_layout_lock", "coffee_layout_unlock", "coffee_slot_clock", "coffee_slot_lock",
        "coffee_display_geometry_snapshot"},
}
DISPLAY_CAPTURE = {"coffee_data_plane_display_capture_" + op for op in (
    "request", "status", "read", "release",
)}
START_IO = {"coffee_start_" + op for op in (
    "initialize", "capture_lock", "ui_lock", "ring", "target",
    "reserve", "release", "bind", "unbind", "publish", "storage", "gate",
    "reader", "wait", "touch", "touch_ready", "display", "pump", "pump_ready",
    "heap", "failure",
)} | {"coffee_data_plane_control_owner_wake_init",
     "coffee_display_capture_lock", "coffee_display_capture_unlock",
     "coffee_startup_diagnostics_begin", "coffee_startup_diagnostics_flush",
     "coffee_startup_diagnostics_started", "coffee_startup_diagnostics_checkpoint"}
DIRECT_IMPORTS = {
    *START_IO,
    *DISPLAY_CAPTURE_IO, *DISPLAY_LAYOUT_IO,
    *UART_BOOT_IO,
    *QUEUE,
    *SLOT_DRIVERS, *NVS_READ, *NVS_WRITE, "nvs_get_u64",
    "storage_task_id", "coffee_sql_message", "coffee_sql_error",
    "coffee_sql_file", "coffee_sql_heap", "coffee_sql_stage",
    "coffee_sqlite_vfs_error_scope_begin", "coffee_sqlite_vfs_error_scope_end",
    "sqlite3_config", "sqlite3_initialize", "coffee_sqlite_vfs_register",
    "sqlite3_open_v2", "sqlite3_db_config", "sqlite3_limit", "sqlite3_busy_timeout",
    "sqlite3_extended_result_codes", "sqlite3_changes", "sqlite3_extended_errcode",
    "sqlite3_errmsg", "sqlite3_errstr",
    "sqlite3_get_autocommit", "sqlite3_close", "sqlite3_shutdown",
    "coffee_sql_revoke", "coffee_sql_free",
    "sqlite3_prepare_v2", "sqlite3_finalize", "sqlite3_step",
    "sqlite3_reset", "sqlite3_clear_bindings",
    "sqlite3_bind_int64", "sqlite3_bind_double",
    "sqlite3_bind_blob", "sqlite3_bind_text", "sqlite3_column_int64",
    "sqlite3_column_type", "sqlite3_column_text",
    "sqlite3_column_double", "sqlite3_column_blob", "sqlite3_column_bytes",
    "coffee_watch_clock", "coffee_watch_spawn", "coffee_watch_wait", "coffee_watch_delete",
    "coffee_watch_refused", "coffee_watch_expired", "coffee_watch_running", "coffee_watch_release",
    "coffee_panic_record_boot_timeout", "esp_restart",
    "coffee_watch_announce", "coffee_panic_record_set_candidate_trial", "coffee_canvas_draw", "coffee_display_primitive",
    "coffee_net_current", "coffee_net_limit", "coffee_net_clock",
    "coffee_net_alloc", "coffee_net_free", "coffee_net_queue", "coffee_net_delete_queue",
    "coffee_net_send", "coffee_net_receive", "coffee_net_select", "coffee_net_read",
    "coffee_net_spawn", "coffee_net_delete_task", "coffee_net_park",
    "coffee_workspace_booted", "coffee_workspace_profile",
    "coffee_workspace_bind", "coffee_data_plane_stop_input_run_begin", "coffee_data_plane_stop_input_run_invalidate",
    "coffee_brew_launch_io", "coffee_uart_wake_stop", "coffee_workspace_ledger",
    "coffee_data_plane_release_pump_control",
    "coffee_brew_has_task", "coffee_brew_try_lock", "coffee_brew_unlock", "coffee_brew_pause",
    "coffee_uart_command_io", "coffee_uart_tx_io", "coffee_uart_worker_io", "coffee_uart_frame_io", "coffee_uart_supervisor_io", "coffee_uart_lock_state",
    "coffee_record_waiting",
    "coffee_event_available", "coffee_event_publish", "coffee_event_drop",
    "coffee_event_space", "coffee_event_send",
    "coffee_storage_history",
    "coffee_failure_shots", "coffee_failure_volume",
    "coffee_sqlite_vfs_copy_last_error",
    "coffee_storage_read", "coffee_wake_ready", "coffee_wake_give",
    "coffee_sd_bus", "coffee_sd_mount", "coffee_sd_info", "coffee_sd_logs",
    "coffee_sd_error_name",
    "coffee_dir_open", "coffee_dir_entry", "coffee_dir_close", "coffee_file_exists",
    "coffee_file_read", "coffee_file_write",
    "coffee_log_available", "coffee_log_send", "coffee_log_receive",
    "sdmmc_get_status", "esp_vfs_fat_sdcard_unmount", "coffee_storage_parts",
    "coffee_file_size", "coffee_file_seek", "coffee_file_open", "coffee_file_remove",
    "fwrite", "fflush", "fileno", "fsync", "fclose", "ftell", "fgetc", "fputc", "rename",
    "coffee_storage_receive", "coffee_storage_depth",
    "coffee_storage_stack_free", "coffee_storage_warning", "coffee_storage_wait",
    "coffee_storage_directory",
    "coffee_query_available", "coffee_query_send", "coffee_storage_detail",
    "coffee_status_shots", "coffee_status_telemetry", "coffee_status_copy_locked",
    "coffee_history_lock", "coffee_history_allocate", "coffee_history_free",
    "coffee_capture_read_pref", "coffee_capture_write_pref",
    "coffee_sensor_send_scale", "coffee_sensor_send_pressure", "coffee_capture_send",
    "coffee_wake_phase", "coffee_wake_take",
    "telemetry_service", "coffee_record_clock", "coffee_record_wall",
    "coffee_ble_output_stop_snapshot", "coffee_scale_startup", "coffee_scale_service",
    "coffee_scale_tare_enter", "coffee_scale_leave",
    "coffee_scale_lifecycle_enter",
    "coffee_capture_allocate", "coffee_capture_free", "coffee_brew_trace",
    "coffee_uart_preinfusion_update",
    "coffee_brew_enter",
    "coffee_uart_control_auto_stop_cancel",
    "coffee_brew_leave",
    "coffee_brew_read_events",
    "coffee_mail_enter", "coffee_mail_leave",
    "coffee_brew_take",
    "coffee_brew_tick",
    "coffee_brew_wait",
    "coffee_data_plane_brew_flush_override",
    "coffee_data_plane_brew_input",
    "coffee_record_random", "coffee_record_send",
    "coffee_data_plane_brew_request_snapshot",
    "coffee_data_plane_brew_runtime_snapshot",
    "coffee_data_plane_pump_strength_auto_stop_admit",
    "coffee_data_plane_pump_strength_auto_stop_cancel",
    "coffee_data_plane_stop_input_snapshot",
    "coffee_signal_take", "coffee_signal_give", "coffee_signal_begin",
    "coffee_signal_settle", "coffee_signal_end",
    "coffee_data_plane_pump_strength_startup_notify",
}


# Only these single-purpose C ABI thunks may dispatch an argument as code.
# Every one must call precisely the pointer received in a2. The call graph
# ends at the external callback, whose separate budget includes all reentry.
CALLBACKS = {"coffee::display::worker::invoke"}
CALLBACKS.add("coffee::display::touch::invoke")
CALLBACKS.update("coffee::pump::port::" + name for name in (
    "create", "attach", "release", "read", "write", "probe",
    "clock", "pressure", "serial", "power", "selection", "publish", "exchange",
))
CALLBACKS.update("coffee::scale::gatt::" + name for name in (
    "request", "characteristics", "descriptors", "subscribe",
))
# The BLE diagnostic configuration links probe operations on demand.
DIAGNOSTICS = {
    "coffee_scale_att_rx_diag_bucket",
    "coffee_scale_att_rx_diag_dispatch",
    "coffee_scale_att_rx_diag_notify_pullup_failure",
    "coffee_scale_att_rx_diag_snapshot",
    "coffee_scale_link_diag_current_locked",
    "coffee_scale_link_diag_init",
    "coffee_scale_link_diag_kind_name",
    "coffee_scale_link_diag_origin_name",
    "coffee_scale_link_diag_record",
    "coffee_scale_link_diag_record_disconnect",
    "coffee_scale_link_diag_record_termination",
    "coffee_scale_link_diag_record_termination_failure",
    "coffee_scale_link_diag_snapshot",
    "coffee_scale_link_diag_sort_snapshot",
    "coffee_scale_link_diag_status",
    "coffee_scale_att_trace_bind_birth",
    "coffee_scale_att_trace_complete_copy",
    "coffee_scale_att_trace_connected",
    "coffee_scale_att_trace_disconnected",
    "coffee_scale_att_trace_expire",
    "coffee_scale_att_trace_finish_packet",
    "coffee_scale_att_trace_generation",
    "coffee_scale_att_trace_next_deadline",
    "coffee_scale_att_trace_read",
    "coffee_scale_att_trace_receive_fault",
    "coffee_scale_att_trace_record_gattc_timeout",
    "coffee_scale_att_trace_reserve_packet",
    "coffee_scale_att_trace_set_storage",
    "coffee_scale_att_trace_snapshot",
    "coffee_scale_att_trace_start",
    "coffee_scale_att_trace_state",
    "coffee_scale_att_trace_state_name",
    "coffee_scale_att_trace_stop",
    "coffee_scale_att_trace_storage",
    "coffee_scale_att_trace_storage_failed",
    "coffee_scale_ingress_locked", "coffee_scale_lifecycle_pending_locked",
    "coffee_scale_readback_begin_locked", "coffee_scale_readback_result_locked",
    "coffee_scale_readback_snapshot_locked", "coffee_scale_probe_busy_locked",
    "coffee_scale_probe_request_locked",
    "coffee_scale_probe_commit_locked",
    "coffee_scale_probe_start_locked",
    "coffee_scale_probe_reject_locked",
    "coffee_scale_probe_snapshot_locked",
    "coffee_scale_probe_generation_locked",
    "coffee_scale_probe_matches_locked",
    "coffee_scale_probe_finish_locked",
    "coffee_scale_probe_disconnect_locked",
    "coffee_scale_probe_lost_locked",
    "coffee_scale_probe_clear_locked",
    "coffee_scale_probe_descriptor_locked",
}
OTA_COMMON = {"coffee_usb_ota_poc_record_valid", "coffee_ota_record_crc32",
              "coffee_ota_record_valid"}
# Direct calls from the single recovery owner. The recovery graph
# must expand every one down to ROM or a checked leaf. No allowance.
REPORT_DRIVERS = {"coffee_boot_save", "coffee_boot_warning", "coffee_recover_phase"}
SLOT_RECOVERY_DRIVERS = REPORT_DRIVERS | {"coffee_recover_" + operation for operation in (
    "clock", "stat", "open", "read", "close", "erase", "write",
    "hash_start", "hash_update", "hash_end", "hash_free", "select",
)} | {"coffee_recovery_yield_image"} | NVS_WRITE
IMAGE_DRIVERS = {"coffee_image_" + operation for operation in (
    "stat", "open", "read", "close", "hash_start", "hash_update", "hash_end", "hash_free",
)} | {"coffee_recovery_yield_image"}
SD_DRIVERS = JOURNAL_READ | JOURNAL_WRITE | IMAGE_DRIVERS | REPORT_DRIVERS | {"coffee_recover_select"} | {
    "coffee_sd_" + operation for operation in (
        "directory", "loaded", "failed", "state", "verified_size", "read",
        "begin", "write", "abort", "end",
    )}
BOARD_DRIVERS = {"coffee_board_" + operation for operation in (
    "bus", "device", "read", "write", "latch", "configure", "released",
)} | REPORT_DRIVERS | {"mount_sd", "coffee_recover_clock"}
BOOT_DRIVERS = {"coffee_boot_" + operation for operation in (
    "startup", "console", "delay", "running", "confirm", "layout", "loaded", "failure",
    "flush", "restart",
)} | NVS_READ
RECOVERY_DRIVERS = SLOT_RECOVERY_DRIVERS | SD_DRIVERS | BOARD_DRIVERS | BOOT_DRIVERS
RECOVERY_CALLERS = {"coffee_recovery_mount": BOARD_DRIVERS,
                    "coffee_recover_slots": SLOT_RECOVERY_DRIVERS,
                    "coffee_recover_sd": SD_DRIVERS,
                    "coffee_recovery_run": RECOVERY_DRIVERS}
RECOVERY_ROOTS = OTA_COMMON | RECOVERY_CALLERS.keys()
ROOTS = OTA_COMMON | {
    "coffee_recipes_slot",
    "coffee_recipes_project", "coffee_recipes_update",
    "coffee_recipes_status",
    *PRODUCERS, "coffee_receive_execute", "coffee_update_mount",
    "coffee_usb_drain_start", "coffee_usb_drain_read",
    "coffee_data_plane_ota_status",
    "coffee_data_plane_usb_ota_poc_status", "coffee_data_plane_usb_ota_poc_diagnostics",
    "coffee_ota_untracked_boot_decision",
    "coffee_data_plane_scale_event", "coffee_data_plane_pressure_event", "coffee_submit_scale_quality",
    "coffee_uart_activity_locked",
    "coffee_uart_run_flags_locked", "coffee_uart_run_fault_locked", "coffee_uart_copy_current_stop_input",
    "coffee_uart_run_generation_locked", "coffee_uart_run_reset_locked", "coffee_uart_stop_workers",
    "coffee_uart_traffic_event_locked", "coffee_uart_traffic_snapshot_locked",
    "coffee_capture_drops_locked",
    "coffee_scale_loss_locked", "coffee_pressure_loss_locked",
    "coffee_telemetry_task", "coffee_telemetry_observe", "coffee_telemetry_next",
    "coffee_storage_task", "coffee_storage_take", "coffee_storage_deliver",
    "coffee_db_apply",
    *DISPLAY_LAYOUT, "coffee_layout_snapshot", "coffee_layout_invalidate_locked",
    "coffee_layout_parse_begin", "coffee_layout_parse_end",
    "coffee_display_link", "coffee_display_compose", "coffee_display_next", "coffee_display_paint",
    "coffee_touch_task", "coffee_touch_store_locked", "coffee_touch_read_locked",
    "coffee_data_plane_sound_settings_set", "coffee_data_plane_display_sleep_settings_set",
    "coffee_rotation_machine_locked",
    "coffee_rotation_read_locked", "coffee_rotation_request_locked", "coffee_rotation_init_locked",
    "coffee_rotation_open_locked", "coffee_rotation_complete_locked", "coffee_rotation_begin_locked",
    "coffee_rotation_poll_locked",
    "coffee_panel_profile_locked",
    *DISPLAY_CAPTURE, "coffee_display_capture_service",
    "coffee_display_model_init", "coffee_display_graph_clear",
    "coffee_display_publish_locked", "coffee_display_read_locked", "coffee_display_context_locked",
    "coffee_display_recipe_locked", "coffee_display_observe", "coffee_display_project",
    "coffee_display_unchanged", "coffee_display_remember",
    "coffee_display_task", "coffee_display_utc",
    "coffee_brew_task",
    "coffee_brew_runtime_revoke", "coffee_brew_runtime_command",
    "coffee_brew_runtime_status",
    "coffee_brew_runtime_revocation",
    "coffee_machine_profile_decode",
    "coffee_drive_status", "coffee_pump_view", "coffee_pump_project",
    "coffee_pump_calibration_valid", "coffee_drive_configure",
    "coffee_observe_input", "coffee_observe_signals", "coffee_panel_sound_locked",
    "coffee_observe_projection", "coffee_observe_drive", "coffee_observe_live",
    "coffee_observe_begin", "coffee_observe_invalidate", "coffee_observe_run",
    "coffee_observe_prepare", "coffee_observe_publish", "coffee_observe_stop", "coffee_observe_flow",
    "coffee_drive_admit", "coffee_drive_cancel", "coffee_drive_telemetry",
    "coffee_drive_init", "coffee_drive_state",
    "coffee_drive_observe_idle", "coffee_drive_worker_created",
    "coffee_identity_bind_locked", "coffee_identity_matches_locked", "coffee_identity_copy_locked",
    "coffee_wake_request_locked",
    "coffee_drive_command", "coffee_drive_fit", "coffee_drive_learn",
    "coffee_profile_program_valid", "coffee_profile_yield_target",
    "coffee_pump_flow_learning_state_valid",
    "coffee_pump_flow_settings_valid",
    "coffee_thermal_fit_reason_name",
    "coffee_timer_admit", "coffee_timer_drain", "coffee_timer_prepare",
    "coffee_timer_receipt", "coffee_timer_snapshot",
    "coffee_bookoo_timer_command_name",
    "coffee_bookoo_timer_command_state_name",
    "coffee_timer_connection_lost",
    "coffee_timer_deadline_us",
    "coffee_timer_expire",
    "coffee_bookoo_timer_phase_observe",
    "coffee_bookoo_timer_reason_name",
    "coffee_bookoo_timer_state_name",
    "coffee_timer_write_pending",
    "coffee_scale_record_mtu_locked",
    "coffee_scale_notify_locked", "coffee_scale_notify_failed_locked",
    "coffee_scale_notifications_locked",
    "coffee_scale_lifecycle_discovery_locked",
    "coffee_scale_lifecycle_expire_startup_locked",
    "coffee_scale_lifecycle_fail_locked",
    "coffee_scale_lifecycle_on_sync_locked",
    "coffee_scale_lifecycle_remaining_locked",
    "coffee_scale_lifecycle_report_locked",
    "coffee_scale_lifecycle_request_start_locked",
    "coffee_scale_lifecycle_retry_deadline_locked",
    "coffee_scale_lifecycle_snapshot_locked",
    "coffee_scale_lifecycle_start_error_locked",
    "coffee_scale_lifecycle_state_locked",
    "coffee_scale_lifecycle_begin_attempt_locked",
    "coffee_scale_lifecycle_take_retry_locked",
    "coffee_scale_lifecycle_transition_locked",
    "coffee_scale_startup_timeout_us",
    "coffee_scale_candidates_locked",
    "coffee_scale_configure_locked",
    "coffee_scale_next_discovery_locked",
    "coffee_scale_dial_started_locked",
    "coffee_scale_peer_locked",
    "coffee_scale_reserve_scan_locked",
    "coffee_scale_reserve_selection_locked",
    "coffee_scale_resume_locked",
    "coffee_scale_scan_begin_locked",
    "coffee_scale_scan_error_locked",
    "coffee_scale_scan_finish_locked",
    "coffee_scale_scan_observe_locked",
    "coffee_scale_missed_locked", "coffee_scale_drops_locked", "coffee_scale_detach_losses_locked",
    "coffee_scale_selected_locked",
    "coffee_scale_submitted_locked",
    "coffee_scale_waiting_locked",
    "coffee_tare_step",
    "coffee_control_authority", "coffee_control_owner_mask",
    "coffee_control_session_matches", "coffee_control_active_session",
    "coffee_control_sync_receipt", "coffee_control_auto_stop_valid",
    "coffee_control_snapshot",
    "coffee_control_apply_service_request", "coffee_control_authorize_event",
    "coffee_control_close", "coffee_control_complete_event",
    "coffee_control_core_init", "coffee_control_decode_plan",
    "coffee_control_decode_service_request", "coffee_control_publish_routes",
    "coffee_control_generation", "coffee_control_inject",
    "coffee_control_admit", "coffee_control_poll",
    "coffee_control_preinfusion_update", "coffee_control_publish",
    "coffee_control_renew", "coffee_control_request_begin",
    "coffee_control_request_find",
    "coffee_control_service_cancel",
    "coffee_control_service_program",
    "coffee_control_service_renew",
    "coffee_control_startup_prime_claim", "coffee_control_startup_prime_current",
    "coffee_control_startup_prime_generated_command_allowed", "coffee_control_owned_mask",
    "coffee_control_startup_prime_preempt", "coffee_control_startup_prime_release",
    "coffee_control_startup_prime_start", "coffee_control_steam_water_mode_update",
    "coffee_ota_watchdog_start", "coffee_watch_task", "coffee_watch_elapsed",
    "coffee_ota_watchdog_trial_active", "coffee_usb_ota_poc_test_hold_if_requested",
    "coffee_body_task",
    "coffee_data_plane_start", "coffee_data_plane_started",
    "coffee_boot_take_brew", "coffee_boot_bind_locked",
    "coffee_data_plane_resource_submit",
    "coffee_machine_attach", "coffee_machine_detach",
    "coffee_uart_commit_run", "coffee_client_retry", "coffee_client_running",
    "coffee_client_may_open", "coffee_client_opened", "coffee_session_id_valid",
    "coffee_client_snapshot",
    "coffee_command_claim", "coffee_commands_settled", "coffee_command_submit",
    "coffee_command_read",
    "coffee_db_start", "coffee_data_plane_storage_failure_diagnostics",
    "coffee_data_plane_shot_submit", "coffee_db_query",
    "coffee_learning_read_locked", "coffee_stop_read_locked",
    "coffee_target_read", "coffee_target_begin", "coffee_target_profile",
    "coffee_data_plane_log_files", "coffee_data_plane_request_log_range",
    "coffee_job_read", "coffee_job_page",
    "coffee_db_fit_begin", "coffee_db_fit_next",
    "coffee_flow_restore", "coffee_flow_set", "coffee_data_plane_flow_debug_capture_status",
    "coffee_debug_store",
    "coffee_history_restore", "coffee_history_settings", "coffee_history_set",
    "coffee_data_plane_status",
    "coffee_data_plane_control_owner_wait", "coffee_data_plane_control_owner_wake",
    "coffee_data_plane_control_owner_wake_for_scale", "coffee_data_plane_control_owner_wake_ui",
    "coffee_uart_storage_queue_snapshot",
    "coffee_uart_record", "coffee_uart_record_control",
    "coffee_uart_worker_task",
    "coffee_command_pending", "coffee_command_drain",
    "coffee_command_cancel", "coffee_uart_supervisor_task",
    "coffee_machine_event_ring_push", "coffee_machine_event_ring_read", "coffee_subscription_next",
    "coffee_owner_claim_mask", "coffee_uart_boot",
    "coffee_scale_task",
    "coffee_cycle_stop", "coffee_cycle_gicar", "coffee_cycle_timeout", "coffee_cycle_loss",
    "coffee_machine_refresh", "coffee_temperature_profile", "coffee_telemetry_publish", "coffee_cycle_thermal",
    "coffee_cycle_stale", "coffee_cycle_drop", "coffee_cycle_boundary",
    "coffee_cycle_gap", "coffee_cycle_egress", "coffee_cycle_lcc", "coffee_cycle_event",
    "coffee_cleaning_expire", "coffee_cleaning_age",
    "coffee_cycle_scale", "coffee_cycle_pressure", "coffee_cycle_readiness", "coffee_cycle_profile",
    "coffee_cycle_live", "coffee_cycle_progress", "coffee_cycle_drain", "coffee_cycle_recover", "coffee_cycle_steam",
    "coffee_cycle_scale_drained", "coffee_cycle_pressure_drained",
    "coffee_telemetry_route", "coffee_brew_startup_prime_safe",
    "coffee_brew_steam_input_safe", "coffee_brew_steam_pump_exit_suppressed",
    "coffee_pump_task", "coffee_pump_link_pending",
    PRESSURE, "coffee_pressure_status_refresh",
    "coffee_scale_handoff_init", "coffee_scale_handoff_push", "coffee_scale_handoff_take",
    "coffee_scale_handles_locked", "coffee_scale_ready_locked",
    "coffee_scale_gatt_status_locked", "coffee_scale_timer_link_locked",
    "coffee_scale_link_locked", "coffee_scale_sample_locked",
    "coffee_scale_finish_connection_locked", "coffee_scale_peer_mtu_locked",
    "coffee_scale_fence_locked", "coffee_scale_disconnected_locked",
    "coffee_scale_recover_locked", "coffee_scale_parse_advertisement",
}
# All accepted instructions other than control flow, stores and ENTRY either
# write their first operand or leave integer registers unchanged.
WRITES = set("""
add add.n add.s addi addi.n addmi addx2 addx4 addx8 and extui float.s l16ui l16si
l32i l32i.n l32r l8ui lsi max maxu min minu mov.n mov.s movi movi.n
mul.s mul16s mul16u mull mulsh muluh neg ole.s olt.s or rfr sext sll slli src srl srai srli sub sub.s
trunc.s utrunc.s ufloat.s ule.s ult.s un.s wfr xor rsil rsr.prid moveqz neg.s saltu
madd.s msub.s sra movltz oeq.s ueq.s abs.s nsau movnez movf movt movf.s movt.s salt
addexp.s addexpm.s const.s divn.s maddn.s mksadj.s nexp01.s sqrt0.s
div0.s mkdadj.s rsr.ps rer movgez abs quos quou remu rems subx2 subx4 subx8
""".split())
STORES = {"s8i", "s16i", "s32i", "s32i.n", "ssi"}
BRANCHES = set("""
beq beqi beqz beqz.n bf bge bgei bgeu bgeui bgez blt blti bltu bltui bltz
bne bnei bnez bnez.n bt bbc bbs bbci bbsi bnall bany ball bnone loopnez
""".split())
INSTRUCTION = re.compile(r"^\s*([0-9a-f]+):\s+([0-9a-f]{4,6})\s+(\S+)\s*(.*)$")


def decode(disassembly, start, size, frame, *, disassemble_at=None, before=0,
           platform=None):
    code = {}
    pending = [start]
    while pending:
        pc = pending.pop()
        if pc in code:
            continue
        if not start - before <= pc < start + size:
            raise ValueError(f"branch outside body at {pc:#x}")
        # Newlib inserts padding after unconditional transfers. A linear
        # sweep can decode it together with part of the next instruction.
        # Restart objdump at each reachable destination following a gap.
        block = disassembly if pc == start else disassemble_at(pc)
        for line in block.splitlines():
            m = INSTRUCTION.match(line)
            if not m:
                continue
            address, raw, op, args = m.groups()
            if int(address, 16) != pc or len(raw) not in (4, 6):
                raise ValueError(f"discontinuous instructions at {pc:#x}")
            following = pc + len(raw) // 2
            if following > start + size:
                raise ValueError(f"instruction extends outside body at {pc:#x}")
            operands = [arg.strip() for arg in args.split(",")]
            code[pc] = (following, op, operands)
            pc = following
            if disassemble_at:
                if platform and platform.terminal(op, operands, pc == start + size):
                    break
                if op == "jx" and platform:
                    pending.extend(platform.decode_switch(code, int(address, 16)))
                    break
                if op in BRANCHES or op == "j":
                    pending.append(int(operands[-1].split()[0], 16))
                if op in ("j", "retw", "retw.n") or pc in code:
                    break
        else:
            if disassemble_at or pc != start + size:
                raise ValueError(f"missing instructions at {pc:#x}")
    if start not in code:
        raise ValueError(f"missing entry at {start:#x}")
    if disassemble_at:
        end = start - before
        for pc in sorted(code):
            if pc < end:
                raise ValueError(f"overlapping instructions at {pc:#x}")
            end = code[pc][0]
    _, op, args = code[start]
    if (op != "entry" or args[0] != "a1" or int(args[1], 0) != frame
            or frame < 16 or frame % 16):
        raise ValueError(f"ENTRY and unwind frame disagree at {start:#x}")
    return code


def _private_slots(code, frame, platform=None):
    """Exclude the register save area and address-taken locals from spill facts."""
    limit = frame - 16
    branches = {int(args[-1].split()[0], 16) for _, op, args in code.values()
                if op in BRANCHES or op == "j"}
    preceding = {end: (op, args) for end, op, args in code.values()}
    for pc, (_, op, args) in code.items():
        if op in STORES and args[1] == "a1":
            offset = int(args[2], 0)
            width = {"s8i": 1, "s16i": 2}.get(op, 4)
            if offset < 0 or offset + width > frame - 16 or offset % width:
                if platform and platform.incoming_argument(frame, op, args):
                    continue
                raise ValueError(f"invalid stack store at offset {offset} in {frame} B frame")
        if op not in WRITES or "a1" not in args[1:]:
            continue
        if op == "or" and args == ["a1", "a1", "a1"]:
            # Xtensa alignment NOP. The SP is unchanged and no other
            # register receives its value, so this cannot expose a slot.
            continue
        if op in ("l8ui", "l16ui", "l16si", "l32i", "l32i.n", "lsi"):
            continue
        if op in ("addi", "addi.n", "addmi") and args[1] == "a1":
            # Under the ABI, a pointer to a local may access its own object
            # or later bytes, never storage preceding that local.
            limit = min(limit, int(args[2], 0))
        elif op in ("add", "add.n") and args[1] == "a1" and pc not in branches:
            # Offsets above ADDI's range use MOVI followed by ADD.
            prev, src = preceding[pc]
            if prev not in ("movi", "movi.n") or src[0] != args[2]:
                limit = 0
                continue
            limit = min(limit, int(src[1], 0))
        else:
            limit = 0
    return limit


def calls(disassembly, start, size, frame, name, *, disassemble_at=None, before=0,
          platform=None, transient=(), call_sites=None):
    """Prove fixed SP and resolve every reachable call. Keep only must-facts."""
    code = decode(disassembly, start, size, frame, disassemble_at=disassemble_at,
                  before=before, platform=platform)
    private = _private_slots(code, frame, platform)
    if platform:
        platform.check(code)
        if platform.dynamic_bytes or platform.switch:
            # A table destination can also enter a spill calculation
            # between the MOVI and ADD checked by _private_slots.
            private = 0
    loops = {}
    for pc, (begin, op, args) in code.items():
        if op in ("loop", "loopnez"):
            end = int(args[-1].split()[0], 16)
            if begin >= end or end not in code or end in loops:
                raise ValueError(f"invalid hardware loop at {pc:#x}")
            loops[end] = begin
            private = 0
    first = code[start][0]
    pending = deque([first])
    states = {first: {"a3": "io"} if name == PRESSURE else {}}
    if platform:
        states[first].update(platform.initial())
        # Incoming stack words live in the caller's frame. Only register
        # arguments describe initial values inside this function.
        states[first].update((k, v) for k, v in platform.inputs.get(start, {}).items()
                             if not k.startswith("stack_arg"))
    if name in CALLBACKS:
        states[first]["a2"] = "callback"
    callees = set()
    callbacks = set()

    def join(pc, facts):
        if pc not in code or pc == start:
            raise ValueError(f"branch outside body or into ENTRY at {pc:#x}")
        if pc in states:
            previous = states[pc]
            # A single callx8 can implement several branches. Keep the
            # union of known addresses only if every path provided one.
            merged = {}
            for k in previous.keys() & facts.keys():
                old, new = previous[k], facts[k]
                if old == new:
                    merged[k] = old
                elif isinstance(old, frozenset) and isinstance(new, frozenset):
                    merged[k] = old | new
            facts = merged
            if facts == previous:
                return
        states[pc] = facts.copy()
        pending.append(pc)

    while pending:
        pc = pending.popleft()
        facts = states[pc].copy()
        following, op, args = code[pc]
        if pc in loops:
            # At LEND the processor may instead execute LBEG again. Include
            # that edge before the instruction at LEND changes registers.
            join(loops[pc], facts)
        dest = args[0]
        if op in ("retw.n", "retw"):
            if platform:
                platform.on_return(facts)
            continue
        if op == "jx" and platform:
            for case in platform.switch_targets(pc, facts.get(dest)):
                join(case, facts)
            continue
        if op in BRANCHES or op == "j":
            # Only prune a successor for facts proved at every predecessor.
            # Re-visiting a join with weaker facts explores both successors.
            if platform and (taken := platform.fixed_branch(pc, op, args, facts)) is not None:
                join(int(args[-1].split()[0], 16) if taken else following, facts)
                continue
            if platform and (fact := platform.fallthrough_fact(op, args, facts)):
                join(int(args[-1].split()[0], 16), facts)
                join(following, {**facts, fact: True})
                continue
            if platform and (index := platform.guarded_index(op, args, facts)):
                target = int(args[-1].split()[0], 16)
                inside, outside = (target, following) if op == "bgeu" else (following, target)
                join(inside, {**facts, index: "bounded_index"})
                join(outside, facts)
                continue
            nonnull = None
            if platform and op in ("beqz", "beqz.n", "bnez", "bnez.n"):
                value = facts.get(dest)
                if value in ("stack", "nonnull"):
                    nonnull = True
                elif value == frozenset({0}):
                    nonnull = False
                elif isinstance(value, frozenset) and 0 in value:
                    # Preserve the non-null subset on the call arm of
                    # an optional callback, including merged callers.
                    dest_pc = int(args[-1].split()[0], 16)
                    positive, zero = ((dest_pc, following) if op.startswith("bnez")
                                      else (following, dest_pc))
                    join(positive, {**facts, dest: value - {0}})
                    join(zero, {**facts, dest: frozenset([0])})
                    continue
                elif isinstance(value, frozenset) and value and all(
                        0x40000000 <= v < 0x44000000 for v in value):
                    nonnull = True
            if nonnull is None or op.startswith("bnez") == nonnull:
                join(int(args[-1].split()[0], 16), facts)
            if op == "j" or nonnull is not None and op.startswith("bnez") == nonnull:
                continue
        elif op in ("call8", "callx8"):
            target = frozenset([int(dest.split()[0], 16)]) if op == "call8" else facts.get(dest)
            if isinstance(target, frozenset):
                if platform:
                    platform.check_arguments(target, facts, pc)
                # Neither the original statement nor a reprepare may inherit
                # a destructor. Check the fifth CALL8 argument on *every*
                # incoming path to each text/blob bind, including joins.
                if transient and target & transient and facts.get("a14") != "transient":
                    raise ValueError(f"unverified SQLite destructor at {pc:#x}")
                if call_sites is not None:
                    call_sites.setdefault(pc, set()).update(target)
                callees.update(target)
            elif (target == "socket_dispatch" and op == "callx8" and dest == "a8"
                  and hasattr(platform, "socket_dispatch")):
                callees.update(platform.socket_dispatch(pc))
                target = None  # Unknown callbacks provide no return facts.
            elif name == PRESSURE and target in ("read", "start"):
                callbacks.add(target)
            elif name in CALLBACKS and target == "callback":
                callbacks.add(target)
            else:
                raise ValueError(f"unresolved call at {pc:#x} in {name} (+{pc-start:#x})")
            if platform and platform.terminal(op, args, following == start + size):
                if not target or not target <= platform.noreturn:
                    raise ValueError(f"unproven terminal call at {pc:#x}")
                continue
            # CALL8 rotates eight registers. The caller retains a0 through a7.
            for index in range(8, 16):
                facts.pop(f"a{index}", None)
            if platform and (result := platform.return_value(target)) is not None:
                facts["a10"] = result
        elif op == "or" and args == ["a1", "a1", "a1"]:
            pass  # Three-byte alignment NOP in newlib.
        elif op in WRITES:
            if dest in ("a1", "a0"):
                raise ValueError(f"unexpected SP or return register write at {pc:#x}")
            source = facts.get(args[1]) if len(args) > 1 else None
            indexed_base = facts.get(args[2]) if op == "addx4" else None
            result = platform.compute(op, args, facts) if platform else None
            facts.pop(dest, None)
            if result is not None:
                facts[dest] = result
            elif transient and op in ("movi", "movi.n") and int(args[1], 0) == -1:
                facts[dest] = "transient"
            elif op == "l32r":
                literal = re.search(r"\(([0-9a-f]+)(?: |\))", args[1])
                if literal:
                    facts[dest] = frozenset([int(literal[1], 16)])
            elif op == "mov.n" or (op == "or" and args[1] == args[2]):
                if platform and args[1] == "a1":
                    facts[dest] = "stack"
                elif source is not None:
                    facts[dest] = source
            elif (platform and op in ("addi", "addi.n") and source == "heap_or_null"
                  and 0 < int(args[2], 0) <= 128):
                # On this target neither NULL nor an IDF heap pointer can
                # wrap to zero when adding a small positive field offset.
                facts[dest] = "nonnull"
            elif platform and op in ("addi", "addi.n") and args[1] == "a1":
                facts[dest] = ("local", int(args[2], 0))
            elif platform and op == "addx4":
                if value := platform.indexed(indexed_base):
                    facts[dest] = value
            elif op == "l8ui" and platform:
                if value := platform.load_byte(source, int(args[2], 0)):
                    facts[dest] = value
            elif op in ("l32i", "l32i.n"):
                offset = int(args[2], 0)
                if args[1] == "a1" and offset in facts:
                    facts[dest] = facts[offset]
                elif source == "io" and offset in (4, 8):
                    facts[dest] = "start" if offset == 4 else "read"
                elif platform and isinstance(source, frozenset):
                    if addresses := platform.load(source, offset, pc):
                        facts[dest] = addresses
        elif op in STORES:
            if platform:
                platform.on_store(op, args, facts)
            # Register spills use private ABI slots, separate from borrowed
            # buffers and the rotating window save area. A partial overwrite
            # destroys any previous address fact for the whole word.
            if args[1] == "a1":
                slot = int(args[2], 0) & ~3
                facts.pop(slot, None)
                if (op in ("s32i", "s32i.n") and dest in facts and
                        (slot + 4 <= private or platform and platform.private_spill(slot, facts[dest]))):
                    facts[slot] = facts[dest]
        elif platform and op == "ill" and platform.terminal(op, args, False):
            continue
        elif op in ("s32c1i", "rsr.ccount"):
            if dest in ("a1", "a0") or (op == "s32c1i" and args[1] == "a1"):
                raise ValueError(f"invalid register or stack access at {pc:#x}")
            facts.pop(dest, None)
        elif platform and op in ("rsr.intenable", "xsr.intenable"):
            if dest in ("a1", "a0"):
                raise ValueError(f"unexpected interrupt register exchange at {pc:#x}")
            facts.pop(dest, None)
        elif platform and op in ("wsr.intclear", "wsr.intenable"):
            pass
        elif (platform and op == "break" and args == ["1", "15"] and name in {
                "heap_caps_free", "heap_caps_realloc_base", "heap_caps_get_allocated_size",
                "spi_hal_init", "esp_sha_dma"}):
            # IDF invalid-input trap. Include the continuation as well, even
            # when a debugger resumes execution after the breakpoint.
            pass
        elif platform and op in ("movsp", "ssa8b"):
            pass  # Any MOVSP must have been separately proven by platform.check.
        elif op not in ("nop", "nop.n", "ssl", "ssr", "ssai", "ssa8l",
                        "loop", "memw", "rsync", "wsr.ps", "wsr.scompare1"):
            raise ValueError(f"unsupported instruction {op} at {pc:#x}")
        join(following, facts)
    if name == PRESSURE and callbacks != {"start", "read"}:
        raise ValueError("could not identify both pressure I/O callback sites")
    if name in CALLBACKS and (callbacks != {"callback"} or callees):
        raise ValueError(f"unrecognized callback dispatch in {name}")
    return callees


def peaks(graph, frames, leaves):
    """Remove leaves iteratively. A remaining component has a cycle or unknown edge."""
    depths = leaves.copy()
    remaining = set(graph)
    while remaining:
        ready = {node for node in remaining if graph[node] <= depths.keys()}
        if not ready:
            missing = {target for node in remaining for target in graph[node]
                       if target not in graph and target not in leaves}
            if missing:
                raise ValueError("unresolved stack callees: " +
                                 ", ".join(hex(pc) for pc in sorted(missing)))
            raise ValueError("recursive or unresolved stack path: " +
                             ", ".join(hex(pc) for pc in sorted(remaining)))
        for node in ready:
            depths[node] = frames[node] + max((depths[c] for c in graph[node]), default=0)
        remaining -= ready
    return depths


def peak_path(entry, graph, frames, depths, functions):
    """Explain a failed budget using the same linked frames as peaks()."""
    path = []
    pc = entry
    while pc in graph:
        path.append(f"{functions[pc][1]} ({frames[pc]} B)")
        if not graph[pc]:
            return " -> ".join(path)
        pc = max(graph[pc], key=lambda callee: (depths[callee], callee))
    path.append(f"{ROM_LEAVES[pc][0]} ({depths[pc]} B)")
    return " -> ".join(path)


def callback_depths(graph, frames, depths, dispatch):
    """Maximum bytes still live when entering an external callback.

    The internal peak might instead be in a sibling returning before
    dispatch. Positive fixed frames make peak order a topological order.
    Absence from the result means the entry has no external calls.
    """
    retained = {}
    for node in sorted(graph, key=depths.__getitem__):
        below = [retained[t] for t in graph[node] if t in retained]
        if below or node in dispatch:
            retained[node] = frames[node] + max(below, default=0)
    return retained


def _verify_rom(objdump, rom):
    """Verify veneer, fixed frame and the entire reachable leaf body."""
    if hashlib.sha256(rom.read_bytes()).hexdigest() != ROM_SHA256:
        raise ValueError("unrecognized ESP32-S3 ROM image")

    def read(address, size):
        return subprocess.check_output([
            str(objdump), "-d", "--start-address=%#x" % address,
            "--stop-address=%#x" % (address + size), str(rom)], text=True)

    for veneer, (name, body, frame) in ROM_LEAVES.items():
        jump = [(int(m[1], 16), m[3], m[4]) for line in read(veneer, 6).splitlines()
                if (m := INSTRUCTION.match(line))]
        if (len(jump) != 2 or jump[0][:2] != (veneer, "l32r")
                or not jump[0][2].startswith("a9, ") or f"({body:x} " not in jump[0][2]
                or jump[1] != (veneer + 3, "jx", "a9")):
            raise ValueError(f"unrecognized ROM veneer for {name}")
        # ROM assembly shares tails and uses auxiliary blocks before the
        # symbol (e.g. unaligned memcpy). Permit a bounded decode window on
        # either side. Escaping it, allocating again or calling is an error.
        def block(pc):
            return read(pc, body + 1024 - pc)

        if calls(block(body), body, 1024, frame, name,
                 disassemble_at=block, before=1024):
            raise ValueError(f"non-leaf ROM function {name}")


def check(objdump, elf, symbols, frame_sets, evidence=None, *, recovery=False):
    directory = os.environ.get("ESP_ROM_ELF_DIR")
    if not directory:
        raise ValueError("source the pinned ESP-IDF environment for ESP_ROM_ELF_DIR")
    rom = Path(directory) / "esp32s3_rev0_rom.elf"
    _verify_rom(objdump, rom)
    print("Rust ROM SHA-256:", ROM_SHA256)
    roots = RECOVERY_ROOTS if recovery else ROOTS | DIAGNOSTICS.intersection(name for _, _, name in symbols)
    # During firmware builds also catch any newly linked FFI export. A
    # standalone recheck on an archived ELF can use the recorded root set.
    if archive := os.environ.get("COFFEE_RUST_ARCHIVE"):
        nm = Path(objdump).with_name("xtensa-esp32s3-elf-nm")
        defined = subprocess.check_output(
            [nm, "-g", "--defined-only", archive], text=True)
        exports = set(re.findall(r" T (coffee_\w+)$", defined, re.MULTILINE))
        linked = exports.intersection(name for _, _, name in symbols)
        if linked != roots:
            raise ValueError(f"Rust export coverage mismatch: {sorted(linked ^ roots)}")
    # Rust task storage also has demangled symbols. Identify objects by
    # their ELF symbol class, never by the absence of an unwind record.
    nm = Path(objdump).with_name("xtensa-esp32s3-elf-nm")
    listing = subprocess.check_output([nm, "--defined-only", elf], text=True)
    data = {int(a, 16) for a in re.findall(r"^([0-9a-f]+) [bBdDrR] ", listing, re.MULTILINE)}
    functions = {}
    for address, size, name in symbols:
        if address in data and name not in roots:
            continue
        if (name in roots or name.startswith(("coffee::", "<coffee::", "core::", "<core::", "<["))
                or " as core::" in name or " as coffee::" in name):
            if address in functions:
                # The linker can fold equivalent immutable and mutable
                # iterator helpers. Only merge identical instruction ranges
                # with identical (ordinary, no-callback) analysis rules.
                old_size, old_name = functions[address]
                if (size == old_size and " as core::" in old_name
                        and " as core::" in name and not old_name.startswith("<coffee::")
                        and not name.startswith("<coffee::")):
                    continue
                raise ValueError(f"ambiguous Rust symbol at {address:#x}: {old_name}, {name}")
            functions[address] = (size, name)
    missing = roots - {name for _, name in functions.values()}
    if missing:
        raise ValueError("missing Rust entry points: " + ", ".join(sorted(missing)))
    math = {addr: (size, name) for addr, size, name in symbols if name in MATH_HELPERS}
    # The pinned Xtensa library implements sqrtf in hand-written assembly
    # without size or CFI. Require its exact 98-byte, single-frame layout.
    matches = re.findall(r"^([0-9a-f]+) T __ieee754_sqrtf$", listing, re.MULTILINE)
    sqrtf = None
    if not recovery:
        if len(matches) != 1:
            raise ValueError("unrecognized newlib sqrtf symbol")
        sqrtf = int(matches[0], 16)
        math[sqrtf] = (98, "__ieee754_sqrtf")
    approved = RECOVERY_DRIVERS if recovery else DIRECT_IMPORTS
    imports = {a: name for a, _, name in symbols if name in approved}
    transient = {a for a, name in imports.items() if name in ("sqlite3_bind_text", "sqlite3_bind_blob")}
    native = {}
    frames, graph = {}, {}
    pending = deque(functions)
    while pending:
        address = pending.popleft()
        size, name = functions[address]
        values = frame_sets.get(address, set())
        if address == sqrtf and not values:
            values = {16}
        if len(values) != 1:
            raise ValueError(f"missing or ambiguous frame for {name}")
        frames[address] = next(iter(values))
        def disassemble(pc):
            return subprocess.check_output([
                str(objdump), "-d", "--start-address=%#x" % pc,
                "--stop-address=%#x" % (address+size), str(elf)], text=True)

        graph[address] = calls(disassemble(address), address, size, frames[address], name,
                               disassemble_at=disassemble if name in MATH_HELPERS else None,
                               transient=transient)
        native[address] = graph[address].intersection(imports)
        graph[address] -= native[address]
        if address == sqrtf and (frames[address] != 16 or graph[address]):
            raise ValueError("expected a leaf assembly sqrtf with a 16-byte frame")
        for target in graph[address]:
            if target in math and target not in functions:
                functions[target] = math[target]
                pending.append(target)
    depths = peaks(graph, frames, {a: item[2] for a, item in ROM_LEAVES.items()})
    dispatch = {a for a, (_, name) in functions.items()
                if name == PRESSURE or name in CALLBACKS or native[a]}
    retained = callback_depths(graph, frames, depths, dispatch)
    results, external = {}, {}
    violations = []
    for address, (_, name) in sorted(functions.items()):
        targets = [functions[t][1] if t in functions else ROM_LEAVES[t][0]
                   for t in sorted(graph[address])]
        targets.extend(imports[t] for t in sorted(native[address]))
        if name == PRESSURE or name in CALLBACKS:
            targets.append("external I/O excluded")
        print(f"Rust {name}: frame={frames[address]} peak={depths[address]} B",
              ", ".join(targets))
        if name in roots:
            results[name] = depths[address]
            if address in retained:
                external[name] = retained[address]
            limit = INTERNAL_CAPS.get(name, MAX_INTERNAL_BYTES)
            if depths[address] > limit:
                violations.append((depths[address] - limit, address, name, limit))
    if violations:
        # Several task entries can share one deep helper. Report the
        # largest deficit so one rebuild can cover every affected caller.
        _, entry, name, limit = max(violations)
        failed = ", ".join(f"{n} (+{delta} B)" for delta, _, n, _ in sorted(violations, reverse=True))
        raise ValueError(f"{name} requires {depths[entry]} B internally, "
                         f"above the {limit} B entry budget\n"
                         + peak_path(entry, graph, frames, depths, functions)
                         + f"\nOver budget: {failed}")
    print(f"Verified {len(results)} Rust entry points, {len(graph)} linked functions")
    print(f"Closed call graphs: {len(results) - len(external)}. "
          f"Entries requiring an external callback bound: {len(external)}.")
    for name, count in sorted(external.items()):
        print(f"{name}: up to {count} B retained across external dispatch")
    if evidence is not None:
        evidence.update({
            "rom_sha256": ROM_SHA256,
            "archive_sha256": hashlib.sha256(Path(archive).read_bytes()).hexdigest()
            if archive else None,
            "entry_peaks_bytes": results,
            "max_internal_bytes": max(results.values()),
            "internal_budget_bytes": MAX_INTERNAL_BYTES,
            "retained_at_callback_bytes": external,
            "rom_leaf_bytes": {hex(a): item[2] for a, item in ROM_LEAVES.items()},
            "functions": {hex(a): {
                "name": name, "frame_bytes": frames[a], "peak_bytes": depths[a],
                "callees": [hex(t) for t in sorted(graph[a])],
                "platform_callees": {hex(t): imports[t] for t in sorted(native[a])},
                "excludes_external_callback": a in dispatch,
            } for a, (_, name) in sorted(functions.items())},
        })
    return results
