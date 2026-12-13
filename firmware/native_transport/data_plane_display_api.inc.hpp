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
    if (!s_display_ui || commands == nullptr || count == 0 ||
        count > COFFEE_DISPLAY_UI_MAX_COMMANDS ||
        commands[0].opcode != COFFEE_DISPLAY_UI_FILL_SCREEN) {
        return false;
    }
    portENTER_CRITICAL(&s_lock);
    geometry = s_display_geometry;
    portEXIT_CRITICAL(&s_lock);
    if (!coffee_display_geometry_valid(&geometry) ||
        (expected_geometry_generation != 0 &&
         expected_geometry_generation != geometry.generation)) return false;
    size_t graph_count = 0;
    for (size_t i = 0; i < count; ++i) {
        if (!display_ui_command_valid(commands[i], geometry.width,
                                      geometry.height)) return false;
        if (commands[i].opcode == COFFEE_DISPLAY_UI_TASK_GRAPH &&
            ++graph_count > 1U) return false;
    }
    return graph_count == (graph == nullptr ? 0U : 1U);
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
    const uint32_t geometry = s_display_geometry.generation;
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
    if (expected_runtime == nullptr || expected_runtime[0] == '\0' ||
        strlen(expected_runtime) >= sizeof(s_runtime_id) ||
        seconds < 1 || seconds > 30) {
        return false;
    }
    const uint64_t requested_until_us = now_us() +
        static_cast<uint64_t>(seconds) * 1000000ULL;
    portENTER_CRITICAL(&s_lock);
    const bool accepted = s_started && s_display_task_ready &&
        strcmp(expected_runtime, s_runtime_id) == 0;
    if (accepted) {
        if (!s_display_ui_wake_pending ||
            requested_until_us > s_display_ui_wake_deadline_us) {
            s_display_ui_wake_deadline_us = requested_until_us;
        }
        s_display_ui_wake_pending = true;
    }
    portEXIT_CRITICAL(&s_lock);
    return accepted;
}

extern "C" bool coffee_data_plane_display_rotation_initialize(
    uint8_t rotation) {
    coffee_display_geometry_t requested = {};
    if (!coffee_display_geometry_for_rotation(rotation, &requested)) return false;
    portENTER_CRITICAL(&s_lock);
    const bool accepted = !s_started && !s_display_task_ready;
    if (accepted) {
        coffee_display_rotation::initialize(&s_display_rotation_state,
                                            rotation);
        s_display_rotation_initialized = false;
        display_rotation_state_publish_locked();
    }
    portEXIT_CRITICAL(&s_lock);
    return accepted;
}

extern "C" bool coffee_data_plane_display_rotation_request(uint8_t rotation) {
    coffee_display_geometry_t requested = {};
    if (!coffee_display_geometry_for_rotation(rotation, &requested)) return false;
    portENTER_CRITICAL(&s_lock);
    const bool accepted = s_started;
    TaskHandle_t touch_task = nullptr;
    if (accepted) {
        coffee_display_rotation::request(&s_display_rotation_state, rotation,
            s_display_geometry.rotation, s_touch_task_ready);
        if (!s_display_rotation_state.pending) {
            touch_task = s_touch_task;
        }
        display_rotation_state_publish_locked();
    }
    portEXIT_CRITICAL(&s_lock);
    if (touch_task != nullptr) xTaskNotifyGive(touch_task);
    return accepted;
}
