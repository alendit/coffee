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
    coffee_storage_snapshot_locked(status);
    coffee_telemetry_snapshot_locked(status);
    status->touch_input_available = s_touch_task_ready ? 1U : 0U;
    status->touch_events_overwritten = s_touch_event_ring.overwritten;
    coffee_log_snapshot_locked(status);
    status->display_uart_activity_us = s_last_uart_activity_us;
    portEXIT_CRITICAL(&s_lock);
    status->display_sampled_at_us = now_us();
    auto queue = __atomic_load_n(&s_telemetry_queue, __ATOMIC_ACQUIRE);
    status->telemetry_queue_depth = queue ? uxQueueMessagesWaiting(queue) : 0;
    status->display_ui_stale = display_ui_stale_at(
        status->display_ui_available != 0,
        status->display_ui_last_publish_us, status->display_sampled_at_us);
    return true;
}
