extern "C" bool coffee_data_plane_touch_events(
    uint32_t after_sequence, uint8_t limit,
    coffee_touch_event_batch_t *batch) {
    if (batch == nullptr || limit == 0 ||
        limit > COFFEE_TOUCH_EVENT_BATCH_MAX) return false;
    portENTER_CRITICAL(&s_lock);
    const bool result = s_touch_task_ready && coffee_touch_event_ring_read(
        &s_touch_event_ring, after_sequence, limit, batch);
    if (result) {
        const auto geometry = display_rotation_locked().geometry;
        batch->display_rotation = geometry.rotation;
        batch->display_width = geometry.width;
        batch->display_height = geometry.height;
        batch->display_geometry_generation =
            geometry.generation;
    }
    portEXIT_CRITICAL(&s_lock);
    return result;
}

extern "C" coffee_display_capture_result_t
coffee_data_plane_display_capture_request(
    const char *capture_id, const char *expected_runtime,
    coffee_display_capture_status_t *status) {
    if (status == nullptr ||
        !coffee_display_capture::valid_id(capture_id)) {
        return COFFEE_DISPLAY_CAPTURE_INVALID_ID;
    }
    if (!display_capture_runtime_matches(expected_runtime)) {
        return COFFEE_DISPLAY_CAPTURE_INVALID_RUNTIME;
    }
    if (!display_capture_take()) return COFFEE_DISPLAY_CAPTURE_BUSY;
    coffee_display_geometry_t geometry;
    portENTER_CRITICAL(&s_lock);
    geometry = display_rotation_locked().geometry;
    portEXIT_CRITICAL(&s_lock);
    coffee_display_capture::Result result = coffee_display_capture::request(
        &s_display_capture_slot, capture_id, s_display_capture_available,
        s_display_has_presented, &geometry);
    if (result == coffee_display_capture::kOk ||
        result == coffee_display_capture::kExisting) {
        display_capture_status_copy(s_display_capture_slot, status);
    }
    xSemaphoreGive(s_display_capture_mutex);
    return display_capture_result(result);
}

extern "C" coffee_display_capture_result_t
coffee_data_plane_display_capture_status(
    const char *capture_id, const char *expected_runtime,
    coffee_display_capture_status_t *status) {
    if (status == nullptr ||
        !coffee_display_capture::valid_id(capture_id)) {
        return COFFEE_DISPLAY_CAPTURE_INVALID_ID;
    }
    if (!display_capture_runtime_matches(expected_runtime)) {
        return COFFEE_DISPLAY_CAPTURE_INVALID_RUNTIME;
    }
    if (!display_capture_take()) return COFFEE_DISPLAY_CAPTURE_BUSY;
    coffee_display_capture::Result result = coffee_display_capture::inspect(
        &s_display_capture_slot, capture_id);
    if (result == coffee_display_capture::kOk) {
        display_capture_status_copy(s_display_capture_slot, status);
    }
    xSemaphoreGive(s_display_capture_mutex);
    return display_capture_result(result);
}

extern "C" coffee_display_capture_result_t
coffee_data_plane_display_capture_read(
    const char *capture_id, const char *expected_runtime, uint32_t offset,
    uint16_t length, uint8_t *output,
    coffee_display_capture_status_t *status) {
    if (status == nullptr || output == nullptr ||
        !coffee_display_capture::valid_id(capture_id)) {
        return COFFEE_DISPLAY_CAPTURE_INVALID_ID;
    }
    if (!display_capture_runtime_matches(expected_runtime)) {
        return COFFEE_DISPLAY_CAPTURE_INVALID_RUNTIME;
    }
    if (!display_capture_take()) return COFFEE_DISPLAY_CAPTURE_BUSY;
    coffee_display_capture::Result result = coffee_display_capture::read(
        &s_display_capture_slot, capture_id, offset, length, output);
    if (result == coffee_display_capture::kOk) {
        display_capture_status_copy(s_display_capture_slot, status);
    }
    xSemaphoreGive(s_display_capture_mutex);
    return display_capture_result(result);
}

extern "C" coffee_display_capture_result_t
coffee_data_plane_display_capture_release(
    const char *capture_id, const char *expected_runtime) {
    if (!coffee_display_capture::valid_id(capture_id)) {
        return COFFEE_DISPLAY_CAPTURE_INVALID_ID;
    }
    if (!display_capture_runtime_matches(expected_runtime)) {
        return COFFEE_DISPLAY_CAPTURE_INVALID_RUNTIME;
    }
    if (!display_capture_take()) return COFFEE_DISPLAY_CAPTURE_BUSY;
    coffee_display_capture::Result result = coffee_display_capture::release(
        &s_display_capture_slot, capture_id);
    xSemaphoreGive(s_display_capture_mutex);
    return display_capture_result(result);
}
