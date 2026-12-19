extern "C" bool coffee_data_plane_status(coffee_data_plane_status_t *status) {
    if (status == nullptr) return false;
    uint32_t storage_depth = 0, storage_high_water = 0, storage_dropped = 0;
    coffee_uart_storage_queue_snapshot(&storage_depth, &storage_high_water,
                                       &storage_dropped);
    uint32_t shot_depth = s_shot_event_queue == nullptr ? 0 :
        uxQueueMessagesWaiting(s_shot_event_queue);
    portENTER_CRITICAL(&s_lock);
    *status = s_status;
    status->native_request_valid = s_recipes.status().request.valid;
    status->native_request_requested_monotonic_us =
        s_recipes.status().request.requested_us;
    memcpy(status->native_request_shot_id,
        s_recipes.status().request.shot_id,
        sizeof(status->native_request_shot_id));
    status->storage_queue_depth = storage_depth;
    status->storage_queue_high_water = storage_high_water;
    status->storage_dropped_records = storage_dropped;
    status->shot_queue_depth = shot_depth;
    coffee_resource_snapshot_locked(status);
    status->storage_errors = s_storage_errors;
    status->telemetry_queue_high_water = s_telemetry_high_water;
    status->telemetry_dropped_records = s_telemetry_dropped;
    status->scale_input_dropped = s_scale_input.dropped_locked();
    status->pressure_input_dropped = s_pressure_input.dropped_locked();
    status->touch_input_available = s_touch_task_ready ? 1U : 0U;
    status->touch_events_overwritten = s_touch_event_ring.overwritten;
    status->storage_state = s_storage_state;
    coffee_text_copy(status->storage_error, sizeof(status->storage_error),
        s_storage_error);
    status->log_total_bytes = s_total_log_bytes;
    status->log_files = s_file_count;
    status->log_pruned_files = s_pruned_files;
    status->display_uart_activity_us = s_last_uart_activity_us;
    portEXIT_CRITICAL(&s_lock);
    status->display_sampled_at_us = now_us();
    auto queue = __atomic_load_n(&s_telemetry_queue, __ATOMIC_ACQUIRE);
    status->telemetry_queue_depth = queue ? uxQueueMessagesWaiting(queue) : 0;
    status->scale_input_capacity = status->pressure_input_capacity = kCaptureQueueDepth;
    status->scale_input_depth = s_scale_input.depth();
    status->scale_input_high_water = s_scale_input.high_water();
    status->pressure_input_depth = s_pressure_input.depth();
    status->pressure_input_high_water = s_pressure_input.high_water();
    status->display_ui_stale = display_ui_stale_at(
        status->display_ui_available != 0,
        status->display_ui_last_publish_us, status->display_sampled_at_us);
    return true;
}

extern "C" __attribute__((noinline)) bool
coffee_data_plane_storage_failure_diagnostics(
    coffee_storage_failure_diagnostics_t *diagnostics) {
    if (diagnostics == nullptr) return false;
    portENTER_CRITICAL(&s_lock);
    diagnostics->first_capture_failure = s_first_capture_failure;
    diagnostics->first_shot_store_failure = s_first_shot_store_failure;
    portEXIT_CRITICAL(&s_lock);
    return true;
}
