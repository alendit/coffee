extern "C" bool coffee_data_plane_status(coffee_data_plane_status_t *status) {
    if (status == nullptr) return false;
    uint32_t storage_depth = 0, storage_high_water = 0, storage_dropped = 0;
    coffee_uart_storage_queue_snapshot(&storage_depth, &storage_high_water,
                                       &storage_dropped);
    uint32_t shot_depth = s_shot_event_queue == nullptr ? 0 :
        uxQueueMessagesWaiting(s_shot_event_queue);
    uint32_t resource_depth = s_resource_ready_queue == nullptr ? 0 :
        uxQueueMessagesWaiting(s_resource_ready_queue);
    portENTER_CRITICAL(&s_lock);
    *status = s_status;
    status->native_request_valid = s_native_request_snapshot.valid;
    status->native_request_requested_monotonic_us =
        s_native_request_snapshot.requested_us;
    memcpy(status->native_request_shot_id,
        s_native_request_snapshot.shot_id,
        sizeof(status->native_request_shot_id));
    status->storage_queue_depth = storage_depth;
    status->storage_queue_high_water = storage_high_water;
    status->storage_dropped_records = storage_dropped;
    status->shot_queue_depth = shot_depth;
    status->shot_queue_high_water = s_shot_event_queue_high_water;
    status->shot_queue_dropped = s_shot_events_dropped;
    status->resource_history_queue_depth = resource_depth;
    status->shot_admission_dropped = s_shot_admission_dropped;
    status->shot_loss_generation = s_shot_loss_generation;
    status->storage_errors = s_storage_errors;
    status->telemetry_queue_high_water = s_telemetry_high_water;
    status->telemetry_dropped_records = s_telemetry_dropped;
    status->telemetry_queue_depth = s_telemetry_queue == nullptr ? 0 :
                                    uxQueueMessagesWaiting(s_telemetry_queue);
    status->scale_input_capacity = kCaptureQueueDepth;
    const int32_t scale_depth = __atomic_load_n(&s_scale_input_depth,
                                                 __ATOMIC_RELAXED);
    status->scale_input_depth = scale_depth > 0 ? (uint32_t)scale_depth : 0;
    status->scale_input_high_water = __atomic_load_n(
        &s_scale_input_high_water, __ATOMIC_RELAXED);
    status->scale_input_dropped = s_scale_input_dropped;
    status->pressure_input_capacity = kCaptureQueueDepth;
    const int32_t pressure_depth = __atomic_load_n(&s_pressure_input_depth,
                                                    __ATOMIC_RELAXED);
    status->pressure_input_depth = pressure_depth > 0 ?
        (uint32_t)pressure_depth : 0;
    status->pressure_input_high_water = __atomic_load_n(
        &s_pressure_input_high_water, __ATOMIC_RELAXED);
    status->pressure_input_dropped = s_pressure_input_dropped;
    status->touch_input_available = s_touch_task_ready ? 1U : 0U;
    status->touch_events_overwritten = s_touch_event_ring.overwritten;
    status->storage_state = s_storage_state;
    coffee_text_copy(status->storage_error, sizeof(status->storage_error),
        s_storage_error);
    status->log_total_bytes = s_total_log_bytes;
    status->log_files = s_file_count;
    status->log_pruned_files = s_pruned_files;
    status->display_uart_activity_us = s_last_uart_activity_us;
    status->display_sampled_at_us = now_us();
    portEXIT_CRITICAL(&s_lock);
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

extern "C" bool coffee_data_plane_resource_submit(const char *line,
                                                    size_t length) {
    if (line == nullptr || length == 0 ||
        length > COFFEE_RESOURCE_LOG_LINE_MAX_BYTES || line[length - 1] != '\n') {
        resource_history_drop("resource row is outside bounds", false);
        return false;
    }
    if (s_resource_free_queue == nullptr || s_resource_ready_queue == nullptr) {
        resource_history_drop("resource queue is unavailable", false);
        return false;
    }
    ResourceHistoryBuffer *buffer = nullptr;
    if (xQueueReceive(s_resource_free_queue, &buffer, 0) != pdTRUE ||
        buffer == nullptr) {
        resource_history_drop("resource queue is full", false);
        return false;
    }
    memcpy(buffer->line, line, length);
    buffer->length = static_cast<uint16_t>(length);
    if (xQueueSend(s_resource_ready_queue, &buffer, 0) != pdTRUE) {
        resource_history_release(buffer);
        resource_history_drop("resource queue is full", false);
        return false;
    }
    const uint32_t depth = uxQueueMessagesWaiting(s_resource_ready_queue);
    portENTER_CRITICAL(&s_lock);
    if (depth > s_status.resource_history_queue_high_water)
        s_status.resource_history_queue_high_water = depth;
    portEXIT_CRITICAL(&s_lock);
    return true;
}
