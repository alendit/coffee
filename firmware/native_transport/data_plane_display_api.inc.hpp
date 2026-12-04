extern "C" coffee_display_ui_command_t *
coffee_data_plane_display_ui_parser_buffer(void) {
    return s_display_ui_parse_buffer;
}

extern "C" coffee_display_ui_graph_t *
coffee_data_plane_display_ui_graph_parser_buffer(void) {
    return s_display_ui_graph_parse_buffer;
}

extern "C" bool coffee_data_plane_display_ui_validate(
    const coffee_display_ui_command_t *commands, size_t count,
    const coffee_display_ui_graph_t *graph) {
    return coffee_data_plane_display_ui_validate_for_geometry(
        commands, count, graph, 0);
}

extern "C" bool coffee_data_plane_display_ui_validate_for_geometry(
    const coffee_display_ui_command_t *commands, size_t count,
    const coffee_display_ui_graph_t *graph,
    uint32_t expected_geometry_generation) {
    if (!s_display_ui_storage_available || commands == nullptr || count == 0 ||
        count > COFFEE_DISPLAY_UI_MAX_COMMANDS ||
        commands[0].opcode != COFFEE_DISPLAY_UI_FILL_SCREEN) {
        return false;
    }
    coffee_display_geometry_t geometry;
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
    if (!s_display_ui_storage_available || s_display_ui_commands[0] == nullptr ||
        s_display_ui_commands[1] == nullptr ||
        !coffee_data_plane_display_ui_validate_for_geometry(
            commands, count, graph, expected_geometry_generation) ||
        s_display_ui_mutex == nullptr ||
        xSemaphoreTake(s_display_ui_mutex, portMAX_DELAY) != pdTRUE) {
        return false;
    }
    coffee_display_geometry_t geometry;
    portENTER_CRITICAL(&s_lock);
    geometry = s_display_geometry;
    portEXIT_CRITICAL(&s_lock);
    if ((expected_geometry_generation != 0 &&
         expected_geometry_generation != geometry.generation) ||
        !coffee_display_geometry_valid(&geometry)) {
        xSemaphoreGive(s_display_ui_mutex);
        return false;
    }
    for (size_t i = 0; i < count; ++i) {
        if (!display_ui_command_valid(commands[i], geometry.width,
                                      geometry.height)) {
            xSemaphoreGive(s_display_ui_mutex);
            return false;
        }
    }
    const uint8_t active = s_display_ui_active_buffer;
    // coffee_uart zeroes each validated command struct before filling fields,
    // making byte equality stable across unused args and text tails.
    const bool unchanged = s_display_ui_available &&
        s_display_ui_geometry_generations[active] == geometry.generation &&
        s_display_ui_command_counts[active] == count &&
        memcmp(s_display_ui_commands[active], commands,
               count * sizeof(commands[0])) == 0 &&
        (graph == nullptr ||
         memcmp(s_display_ui_graph_commands[active], graph,
                sizeof(*graph)) == 0);
    if (!unchanged) {
        const uint8_t inactive = static_cast<uint8_t>(1U - active);
        memcpy(s_display_ui_commands[inactive], commands,
               count * sizeof(commands[0]));
        if (graph != nullptr) {
            memcpy(s_display_ui_graph_commands[inactive], graph,
                   sizeof(*graph));
        } else {
            memset(s_display_ui_graph_commands[inactive], 0,
                   sizeof(*s_display_ui_graph_commands[inactive]));
        }
        s_display_ui_command_counts[inactive] = static_cast<uint16_t>(count);
        s_display_ui_geometry_generations[inactive] = geometry.generation;
        s_display_ui_active_buffer = inactive;
    }
    s_display_ui_available = true;
    portENTER_CRITICAL(&s_lock);
    if (!unchanged) ++s_status.display_ui_generation;
    s_status.display_ui_command_count = static_cast<uint16_t>(count);
    s_status.display_ui_available = 1;
    s_status.display_ui_stale = 0;
    s_status.display_ui_last_publish_us = now_us();
    portEXIT_CRITICAL(&s_lock);
    xSemaphoreGive(s_display_ui_mutex);
    return true;
}

extern "C" bool coffee_data_plane_display_ui_acquire(
    const coffee_display_ui_command_t **commands, size_t *count,
    const coffee_display_ui_graph_t **graph, uint32_t *generation) {
    return coffee_data_plane_display_ui_acquire_for_geometry(
        commands, count, graph, generation, nullptr);
}

extern "C" bool coffee_data_plane_display_ui_acquire_for_geometry(
    const coffee_display_ui_command_t **commands, size_t *count,
    const coffee_display_ui_graph_t **graph, uint32_t *generation,
    uint32_t *geometry_generation) {
    if (commands == nullptr || count == nullptr || generation == nullptr ||
        graph == nullptr ||
        !s_display_ui_storage_available || s_display_ui_commands[0] == nullptr ||
        s_display_ui_commands[1] == nullptr ||
        s_display_ui_mutex == nullptr ||
        xSemaphoreTake(s_display_ui_mutex, 0) != pdTRUE) {
        return false;
    }
    if (!s_display_ui_available) {
        xSemaphoreGive(s_display_ui_mutex);
        return false;
    }
    const uint8_t active = s_display_ui_active_buffer;
    coffee_display_geometry_t geometry;
    portENTER_CRITICAL(&s_lock);
    geometry = s_display_geometry;
    if (s_display_ui_geometry_generations[active] != geometry.generation) {
        portEXIT_CRITICAL(&s_lock);
        xSemaphoreGive(s_display_ui_mutex);
        return false;
    }
    *commands = s_display_ui_commands[active];
    *graph = s_display_ui_graph_commands[active];
    *count = s_display_ui_command_counts[active];
    *generation = s_status.display_ui_generation;
    portEXIT_CRITICAL(&s_lock);
    if (geometry_generation != nullptr)
        *geometry_generation = geometry.generation;
    return true;
}

extern "C" void coffee_data_plane_display_ui_release(void) {
    if (s_display_ui_mutex != nullptr) xSemaphoreGive(s_display_ui_mutex);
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
