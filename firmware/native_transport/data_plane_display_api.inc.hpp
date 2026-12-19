extern "C" coffee_display_ui_command_t *
coffee_data_plane_display_ui_parser_buffer(void) {
    return s_display_ui ? s_display_ui->parser : nullptr;
}

extern "C" coffee_display_ui_graph_t *
coffee_data_plane_display_ui_graph_parser_buffer(void) {
    return s_display_ui ? &s_display_ui->parser_graph : nullptr;
}

extern "C" bool coffee_data_plane_display_ui_validate(
    const coffee_display_ui_command_t *commands, size_t count,
    const coffee_display_ui_graph_t *graph) {
    return coffee_data_plane_display_ui_validate_for_geometry(
        commands, count, graph, 0);
}

static bool display_ui_validate(
    const coffee_display_ui_command_t *commands, size_t count,
    const coffee_display_ui_graph_t *graph,
    uint32_t expected_geometry_generation, coffee_display_geometry_t &geometry) {
    if (!s_display_ui) return false;
    portENTER_CRITICAL(&s_lock);
    geometry = display_rotation_locked().geometry;
    portEXIT_CRITICAL(&s_lock);
    if (!coffee_display_geometry_valid(&geometry) ||
        (expected_geometry_generation != 0 &&
         expected_geometry_generation != geometry.generation)) return false;
    return coffee_display_validate(commands, count, geometry.width, geometry.height,
                                   graph != nullptr);
}

extern "C" bool coffee_data_plane_display_ui_validate_for_geometry(
    const coffee_display_ui_command_t *commands, size_t count,
    const coffee_display_ui_graph_t *graph, uint32_t expected_geometry_generation) {
    coffee_display_geometry_t geometry;
    return display_ui_validate(commands, count, graph, expected_geometry_generation, geometry);
}

extern "C" bool coffee_data_plane_display_ui_submit(
    const coffee_display_ui_command_t *commands, size_t count,
    const coffee_display_ui_graph_t *graph) {
    return coffee_data_plane_display_ui_submit_for_geometry(
        commands, count, graph, 0);
}

extern "C" bool coffee_data_plane_display_ui_submit_for_geometry(
    const coffee_display_ui_command_t *commands, size_t count,
    const coffee_display_ui_graph_t *graph,
    uint32_t expected_geometry_generation) {
    if (!s_display_ui_mutex || xSemaphoreTake(s_display_ui_mutex, portMAX_DELAY) != pdTRUE)
        return false;
    coffee_display_geometry_t geometry;
    const bool valid = display_ui_validate(commands, count, graph,
                                           expected_geometry_generation, geometry);
    if (valid) {
        auto &layout = s_display_ui->published;
        layout.publish(commands, count, graph, geometry.generation);
        const uint64_t published_at = now_us();
        portENTER_CRITICAL(&s_lock);
        s_status.display_ui_generation = layout.generation;
        s_status.display_ui_command_count = layout.count;
        s_status.display_ui_available = 1;
        s_status.display_ui_stale = 0;
        s_status.display_ui_last_publish_us = published_at;
        portEXIT_CRITICAL(&s_lock);
    }
    xSemaphoreGive(s_display_ui_mutex);
    return valid;
}

static bool display_ui_snapshot(DisplayLayout &out) {
    if (!s_display_ui || !s_display_ui_mutex ||
        xSemaphoreTake(s_display_ui_mutex, 0) != pdTRUE) return false;
    portENTER_CRITICAL(&s_lock);
    const uint32_t geometry = display_rotation_locked().geometry.generation;
    portEXIT_CRITICAL(&s_lock);
    const bool available = s_display_ui->published.snapshot(out, geometry);
    xSemaphoreGive(s_display_ui_mutex);
    return available;
}

extern "C" bool coffee_data_plane_display_model(coffee_display_model_t *model) {
    if (model == nullptr) return false;
    portENTER_CRITICAL(&s_lock);
    const bool available = s_display_model_available;
    if (available) *model = s_display_model;
    portEXIT_CRITICAL(&s_lock);
    return available;
}

extern "C" void coffee_data_plane_display_context(const coffee_display_frame_t *frame) {
    if (frame == nullptr) return;
    portENTER_CRITICAL(&s_lock);
    s_display_context = *frame;
    portEXIT_CRITICAL(&s_lock);
}

extern "C" void coffee_data_plane_display_profile(coffee_display_profile_t *profile) {
    portENTER_CRITICAL(&s_lock);
    *profile = s_display_profile;
    profile->at_us = now_us();
    portEXIT_CRITICAL(&s_lock);
}

extern "C" void coffee_data_plane_display_ui_error(void) {
    portENTER_CRITICAL(&s_lock);
    ++s_status.display_ui_errors;
    portEXIT_CRITICAL(&s_lock);
}

extern "C" void coffee_data_plane_start_error(char *buffer,
                                                size_t capacity) {
    if (buffer == nullptr || capacity == 0) return;
    portENTER_CRITICAL(&s_lock);
    coffee_text_copy(buffer, capacity, s_data_plane_start_error);
    portEXIT_CRITICAL(&s_lock);
}

extern "C" bool coffee_data_plane_display_ui_wake(
    const char *expected_runtime, uint8_t seconds) {
    const uint64_t now = now_us();
    portENTER_CRITICAL(&s_lock);
    const bool accepted = coffee_wake_request_locked(
        expected_runtime, seconds, now, s_started, s_display_task_ready);
    portEXIT_CRITICAL(&s_lock);
    return accepted;
}

extern "C" bool coffee_data_plane_display_rotation_initialize(
    uint8_t rotation) {
    portENTER_CRITICAL(&s_lock);
    const bool accepted = coffee_rotation_init_locked(rotation, s_started, s_display_task_ready);
    if (accepted) display_rotation_state_publish_locked(display_rotation_locked());
    portEXIT_CRITICAL(&s_lock);
    return accepted;
}

extern "C" bool coffee_data_plane_display_rotation_request(uint8_t rotation) {
    portENTER_CRITICAL(&s_lock);
    const bool accepted = coffee_rotation_request_locked(rotation, s_started);
    TaskHandle_t touch_task = nullptr;
    if (accepted) {
        const auto view = display_rotation_locked();
        if (!view.pending) touch_task = s_touch_task;
        display_rotation_state_publish_locked(view);
    }
    portEXIT_CRITICAL(&s_lock);
    if (touch_task != nullptr) xTaskNotifyGive(touch_task);
    return accepted;
}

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
