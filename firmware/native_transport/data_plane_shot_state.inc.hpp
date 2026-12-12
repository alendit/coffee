

void publish_selected_recipe(const coffee_shot_recipe_t &recipe,
                             const coffee_profile_program_t &program) {
    const float profile_yield = coffee_profile_yield_target(&program);
    bool notify_worker = false;
    portENTER_CRITICAL(&s_lock);
    const uint32_t previous_generation = s_pump_strength.desired_generation;
    const bool idle_target_pending = s_pump_strength.idle_apply_pending != 0;
    const bool reset_once = s_pump_strength.reset_once != 0;
    s_selected_recipe = recipe;
    s_selected_profile_yield_g = profile_yield;
    if (program.version != 0) s_selected_recipe_program = program;
    else s_selected_recipe_program.version = 0;
    (void)coffee_pump_strength_select_recipe(&s_pump_strength, recipe.id,
        recipe.revision, recipe.preinfusion_enabled ?
            recipe.preinfusion_start_percent : recipe.pump_strength_percent);
    notify_worker = (reset_once || idle_target_pending) &&
        s_pump_strength.desired_generation != previous_generation;
    portEXIT_CRITICAL(&s_lock);
    if (notify_worker) pump_strength_notify_worker();
}

void set_shot_store_health(uint8_t state, const char *error) {
    bool ready_changed = false;
    portENTER_CRITICAL(&s_lock);
    ready_changed = s_status.shot_store_state != state;
    s_status.shot_store_state = state;
    coffee_text_copy(s_status.shot_store_error, sizeof(s_status.shot_store_error),
        error == nullptr ? "" : error);
    portEXIT_CRITICAL(&s_lock);
    if (ready_changed) coffee_data_plane_control_owner_wake_ui();
}

void set_stop_learning_status(const coffee_stop_learning_state_t *state,
                              bool loaded, const char *error) {
    portENTER_CRITICAL(&s_lock);
    if (state != nullptr) s_stop_learning_state = *state;
    s_stop_learning_loaded = loaded;
    s_stop_learning_pending = coffee_stop_learning_pending(
        s_stop_learning_outstanding);
    coffee_text_copy(s_stop_learning_error, sizeof(s_stop_learning_error),
        error == nullptr ? "" : error);
    portEXIT_CRITICAL(&s_lock);
}

void finish_stop_learning_request(const coffee_stop_learning_state_t *state,
                                  bool loaded, const char *error) {
    portENTER_CRITICAL(&s_lock);
    (void)coffee_stop_learning_pending_finish(&s_stop_learning_outstanding);
    if (state != nullptr) s_stop_learning_state = *state;
    s_stop_learning_loaded = loaded || s_stop_learning_loaded;
    s_stop_learning_pending = coffee_stop_learning_pending(
        s_stop_learning_outstanding);
    coffee_text_copy(s_stop_learning_error, sizeof(s_stop_learning_error),
        error == nullptr ? "" : error);
    portEXIT_CRITICAL(&s_lock);
}

void set_stop_learning_error(const char *error) {
    finish_stop_learning_request(nullptr, false,
        error == nullptr ? "stop learning write failed" : error);
}

static void copy_temperature_fit_status(
    coffee_temperature_learning_runtime_status_t *destination,
    const coffee_temperature_learning_state_t *source) {
    if (destination == nullptr || source == nullptr) return;
    destination->thermal_model_available = source->thermal_model_available;
    destination->thermal_fit_reason = source->thermal_fit_reason;
    destination->thermal_fit_support_count = source->thermal_fit_support_count;
    destination->heater_gain_micro_c_s = source->heater_gain_micro_c_s;
    destination->heater_delay_ms = source->heater_delay_ms;
    destination->thermal_fit_rmse_milli_c = source->thermal_fit_rmse_milli_c;
    destination->thermal_fit_sample_count = source->thermal_fit_sample_count;
    destination->thermal_fit_delay_grid_index =
        source->thermal_fit_delay_grid_index;
    destination->thermal_fit_recipe_revision =
        source->thermal_fit_recipe_revision;
    coffee_text_copy(destination->thermal_fit_shot_id,
        sizeof(destination->thermal_fit_shot_id), source->thermal_fit_shot_id);
    coffee_text_copy(destination->thermal_fit_recipe_id,
        sizeof(destination->thermal_fit_recipe_id), source->thermal_fit_recipe_id);
}

void set_temperature_learning_status(
    const coffee_temperature_learning_state_t *state, bool loaded,
    const char *error) {
    portENTER_CRITICAL(&s_lock);
    if (state != nullptr) s_temperature_learning_state = *state;
    s_temperature_learning_loaded = loaded;
    s_temperature_learning_pending = coffee_stop_learning_pending(
        s_temperature_learning_outstanding);
    s_temperature_learning_status.loaded = loaded ? 1U : 0U;
    s_temperature_learning_status.pending =
        s_temperature_learning_pending ? 1U : 0U;
    s_temperature_learning_status.reset_pending =
        s_temperature_learning_reset_unresolved ? 1U : 0U;
    s_temperature_learning_status.reset_epoch =
        s_temperature_learning_reset_epoch;
    s_temperature_learning_status.revision =
        s_temperature_learning_state.revision;
    copy_temperature_fit_status(&s_temperature_learning_status,
        &s_temperature_learning_state);
    coffee_text_copy(s_temperature_learning_status.profile_key,
        sizeof(s_temperature_learning_status.profile_key), s_temperature_learning_state.thermal_model_available ?
            s_temperature_learning_state.profile_key : "");
    coffee_text_copy(s_temperature_learning_status.error,
        sizeof(s_temperature_learning_status.error), error == nullptr ? "" : error);
    coffee_text_copy(s_temperature_learning_error, sizeof(s_temperature_learning_error),
        error == nullptr ? "" : error);
    portEXIT_CRITICAL(&s_lock);
}

void finish_temperature_learning_request(
    const coffee_temperature_learning_state_t *state, bool loaded,
    bool reset_succeeded, const char *error) {
    portENTER_CRITICAL(&s_lock);
    (void)coffee_stop_learning_pending_finish(
        &s_temperature_learning_outstanding);
    if (state != nullptr) s_temperature_learning_state = *state;
    s_temperature_learning_loaded = loaded || s_temperature_learning_loaded;
    if (reset_succeeded) s_temperature_learning_reset_unresolved = false;
    s_temperature_learning_pending = coffee_stop_learning_pending(
        s_temperature_learning_outstanding);
    s_temperature_learning_status.loaded =
        s_temperature_learning_loaded ? 1U : 0U;
    s_temperature_learning_status.pending =
        s_temperature_learning_pending ? 1U : 0U;
    s_temperature_learning_status.reset_pending =
        s_temperature_learning_reset_unresolved ? 1U : 0U;
    s_temperature_learning_status.reset_epoch =
        s_temperature_learning_reset_epoch;
    s_temperature_learning_status.revision =
        s_temperature_learning_state.revision;
    copy_temperature_fit_status(&s_temperature_learning_status,
        &s_temperature_learning_state);
    coffee_text_copy(s_temperature_learning_status.profile_key,
        sizeof(s_temperature_learning_status.profile_key), s_temperature_learning_state.thermal_model_available ?
            s_temperature_learning_state.profile_key : "");
    coffee_text_copy(s_temperature_learning_error, sizeof(s_temperature_learning_error),
        error == nullptr ? "" : error);
    coffee_text_copy(s_temperature_learning_status.error,
        sizeof(s_temperature_learning_status.error), error == nullptr ? "" : error);
    portEXIT_CRITICAL(&s_lock);
}

void set_temperature_learning_error(const char *error) {
    finish_temperature_learning_request(nullptr, false, false,
        error == nullptr ? "temperature learning write failed" : error);
}

uint32_t latch_shot_loss(const coffee_shot_event_t *event,
                         uint32_t quality_flags, bool count_as_drop) {
    if (event == nullptr) return 0;
    quality_flags |= event->quality_flags;
    uint32_t generation = 0;
    portENTER_CRITICAL(&s_lock);
    if (!s_shot_loss_pending) {
        memset(&s_shot_loss, 0, sizeof(s_shot_loss));
        ++s_shot_loss_generation;
        if (s_shot_loss_generation == 0) ++s_shot_loss_generation;
        s_shot_loss.start = event->start;
        s_shot_loss.failed_sequence = event->sequence;
        s_shot_loss.failed_at_us = event->event_at_us;
        s_shot_loss.minimum_duration_observed =
            coffee_shot_event_has_minimum_duration(event) ? 1U : 0U;
        s_shot_loss.quality_flags = quality_flags |
                                    COFFEE_SHOT_QUALITY_STORAGE_LOSS;
        s_shot_loss.generation = s_shot_loss_generation;
        s_shot_loss_revision = 1;
        s_shot_loss.revision = s_shot_loss_revision;
        s_shot_loss_pending = true;
    } else if (strcmp(s_shot_loss.start.id, event->start.id) != 0 &&
               (!s_shot_loss.has_secondary ||
                strcmp(s_shot_loss.secondary_start.id,
                       event->start.id) == 0)) {
        if (!s_shot_loss.has_secondary) {
            s_shot_loss.secondary_start = event->start;
            s_shot_loss.secondary_failed_sequence = event->sequence;
            s_shot_loss.secondary_failed_at_us = event->event_at_us;
            s_shot_loss.secondary_quality_flags = quality_flags |
                COFFEE_SHOT_QUALITY_STORAGE_LOSS;
            s_shot_loss.secondary_minimum_duration_observed =
                coffee_shot_event_has_minimum_duration(event) ? 1U : 0U;
            s_shot_loss.has_secondary = 1;
            ++s_shot_loss_revision;
            if (s_shot_loss_revision == 0) ++s_shot_loss_revision;
            s_shot_loss.revision = s_shot_loss_revision;
        }
    }
    generation = s_shot_loss.generation;
    if (count_as_drop && s_shot_events_dropped != UINT32_MAX)
        ++s_shot_events_dropped;
    s_status.shot_queue_dropped = s_shot_events_dropped;
    s_status.shot_loss_generation = generation;
    portEXIT_CRITICAL(&s_lock);
    return generation;
}

bool recorder_emit_event(void *, coffee_shot_event_t *event,
                         uint32_t *loss_generation) {
    if (loss_generation != nullptr) *loss_generation = 0;
    if (event == nullptr) {
        uint32_t generation = latch_shot_loss(event,
            COFFEE_SHOT_QUALITY_STORAGE_LOSS, true);
        if (loss_generation != nullptr) *loss_generation = generation;
        return false;
    }
    if (s_shot_event_queue == nullptr) {
        if (event->type == COFFEE_SHOT_EVENT_THERMAL ||
            event->type == COFFEE_SHOT_EVENT_PROFILE) return false;
        uint32_t generation = latch_shot_loss(event,
            COFFEE_SHOT_QUALITY_STORAGE_LOSS, true);
        if (loss_generation != nullptr) *loss_generation = generation;
        return false;
    }
    portENTER_CRITICAL(&s_lock);
    bool loss_pending = s_shot_loss_pending;
    uint32_t pending_generation = s_shot_loss.generation;
    if (event->type == COFFEE_SHOT_EVENT_TERMINAL) {
        s_display_stop_start_us = event->start.start_monotonic_us;
        memcpy(s_display_stop_reason, event->stop_reason, sizeof(s_display_stop_reason));
    }
    if (event->type == COFFEE_SHOT_EVENT_SAMPLE) {
        event->pump_strength_percent_valid = 0;
        event->pump_strength_percent = 0;
        /* Bind a sample to the request for its own active shot at emission. */
        if (s_pump_strength.shot_active && s_pump_strength.desired_valid &&
            s_pump_strength.desired_percent <= 100U &&
            strcmp(s_pump_strength.shot_id, event->start.id) == 0) {
            event->pump_strength_percent_valid = 1;
            event->pump_strength_percent = s_pump_strength.desired_percent;
        }
    }
    portEXIT_CRITICAL(&s_lock);
    if (loss_pending) {
        if (event->type == COFFEE_SHOT_EVENT_THERMAL ||
            event->type == COFFEE_SHOT_EVENT_PROFILE) return false;
        uint32_t generation = latch_shot_loss(event,
            COFFEE_SHOT_QUALITY_STORAGE_LOSS, false);
        if (loss_generation != nullptr) *loss_generation = generation == 0 ?
            pending_generation : generation;
        return false;
    }
    const bool boundary = event->type == COFFEE_SHOT_EVENT_START ||
        event->type == COFFEE_SHOT_EVENT_TERMINAL ||
        event->type == COFFEE_SHOT_EVENT_DISCARD ||
        (event->type == COFFEE_SHOT_EVENT_SCALE_UPDATE &&
         event->scale_metrics.has_scale_tail_end);
    if ((!boundary && uxQueueSpacesAvailable(s_shot_event_queue) <= 3U) ||
        xQueueSend(s_shot_event_queue, event, 0) != pdTRUE) {
        portENTER_CRITICAL(&s_lock);
        s_status.shot_queue_last_drop_event = event->type;
        s_status.shot_queue_last_drop_us = event->event_at_us;
        portEXIT_CRITICAL(&s_lock);
        if (!boundary) {
            // Sequences advance in the recorder even when this reading is
            // dropped. The store retains the next event and marks the gap;
            // losing one reading must not discard the entire staged shot.
            portENTER_CRITICAL(&s_lock);
            if (s_shot_events_dropped != UINT32_MAX) ++s_shot_events_dropped;
            s_status.shot_queue_dropped = s_shot_events_dropped;
            portEXIT_CRITICAL(&s_lock);
            return false;
        }
        uint32_t generation = latch_shot_loss(event,
            COFFEE_SHOT_QUALITY_STORAGE_LOSS, true);
        if (loss_generation != nullptr) *loss_generation = generation;
        return false;
    }
    const uint32_t depth = uxQueueMessagesWaiting(s_shot_event_queue);
    portENTER_CRITICAL(&s_lock);
    if (depth > s_shot_event_queue_high_water)
        s_shot_event_queue_high_water = depth;
    s_status.shot_queue_high_water = s_shot_event_queue_high_water;
    portEXIT_CRITICAL(&s_lock);
    return true;
}

bool recorder_make_start(void *, uint64_t at_us,
                         coffee_shot_start_t *start) {
    if (start == nullptr || at_us == 0) return false;
    memset(start, 0, sizeof(*start));
    uint8_t random_id[16] = {};
    esp_fill_random(random_id, sizeof(random_id));
    static const char hex[] = "0123456789abcdef";
    for (size_t i = 0; i < sizeof(random_id); ++i) {
        start->id[i * 2] = hex[random_id[i] >> 4];
        start->id[i * 2 + 1] = hex[random_id[i] & 0x0f];
    }
    start->id[32] = '\0';
    portENTER_CRITICAL(&s_lock);
    const coffee_shot_recipe_t &selected = s_native_request_recipe_valid ?
        s_native_request_recipe : s_selected_recipe;
    if (s_native_request_recipe_valid &&
        s_native_request_shot_id[0] != '\0') {
        memcpy(start->id, s_native_request_shot_id,
               sizeof(start->id));
    }
    start->requested_monotonic_us = s_native_request_recipe_valid ?
        s_native_request_us : at_us;
    // A new recorder identity fences off any prior auto-stop handoff.
    if (!s_native_request_recipe_valid) s_pump_auto_stop_handoff = {};
    // This callback runs nested in telemetry_task's shot-start stack; copy
    // fixed fields directly instead of entering the printf formatter.
    // Stock timer observations can arrive without a native brew request.
    // They have no staged controller owner and are recorded as unspecified.
    if (selected.id[0] != '\0' &&
        (selected.profile_kind != COFFEE_RECIPE_STAGES || s_native_request_recipe_valid)) {
        size_t recipe_id_length = 0;
        while (recipe_id_length < sizeof(start->recipe_id) - 1 &&
               selected.id[recipe_id_length] != '\0')
            ++recipe_id_length;
        memcpy(start->recipe_id, selected.id, recipe_id_length);
        start->recipe_id[recipe_id_length] = '\0';
        start->recipe_revision = selected.revision;
        s_live_recipe = selected;
        s_live_profile_yield_g = s_native_request_recipe_valid ? s_request_profile_yield_g : 0.0f;
        if (s_native_request_recipe_valid && s_native_request_recipe_program.version != 0)
            s_live_recipe_program = s_native_request_recipe_program;
        else s_live_recipe_program.version = 0;
        start->preinfusion_enabled = s_live_recipe.preinfusion_enabled;
        s_live_recipe_valid = true;
    } else {
        memcpy(start->recipe_id, "unspecified", sizeof("unspecified"));
        start->recipe_revision = 1;
        memset(&s_live_recipe, 0, sizeof(s_live_recipe));
        s_live_recipe_program.version = 0;
        s_live_profile_yield_g = 0.0f;
        memcpy(s_live_recipe.id, "unspecified", sizeof("unspecified"));
        memcpy(s_live_recipe.name, "Unspecified", sizeof("Unspecified"));
        s_live_recipe.revision = 1;
        s_live_recipe.pump_strength_percent =
            COFFEE_PUMP_STRENGTH_DEFAULT_PERCENT;
        s_live_recipe.is_unspecified = 1;
        start->preinfusion_enabled = 0;
        s_live_recipe_valid = true;
    }
    size_t runtime_id_length = 0;
    while (runtime_id_length < sizeof(start->runtime_id) - 1 &&
           s_runtime_id[runtime_id_length] != '\0')
        ++runtime_id_length;
    memcpy(start->runtime_id, s_runtime_id, runtime_id_length);
    start->runtime_id[runtime_id_length] = '\0';
    size_t firmware_revision_length = 0;
    while (firmware_revision_length < sizeof(start->firmware_revision) - 1 &&
           s_firmware_revision[firmware_revision_length] != '\0')
        ++firmware_revision_length;
    memcpy(start->firmware_revision, s_firmware_revision,
           firmware_revision_length);
    start->firmware_revision[firmware_revision_length] = '\0';
    size_t profile_revision_length = 0;
    while (profile_revision_length < sizeof(start->profile_revision) - 1 &&
           s_profile_revision[profile_revision_length] != '\0')
        ++profile_revision_length;
    memcpy(start->profile_revision, s_profile_revision,
           profile_revision_length);
    start->profile_revision[profile_revision_length] = '\0';
    portEXIT_CRITICAL(&s_lock);
    start->start_monotonic_us = at_us;
    start->metric_definition_revision = 1;
    const uint64_t monotonic_before_wall_us = now_us();
    struct timeval wall = {};
    const int wall_result = gettimeofday(&wall, nullptr);
    const uint64_t monotonic_after_wall_us = now_us();
    if (wall_result == 0 && wall.tv_sec >= 1577836800) {
        const int64_t wall_utc_us = static_cast<int64_t>(wall.tv_sec) *
                                    1000000LL + wall.tv_usec;
        const uint64_t monotonic_at_wall_us = monotonic_before_wall_us +
            (monotonic_after_wall_us - monotonic_before_wall_us) / 2;
        start->start_utc_us = coffee_shot_start_utc_for_capture(
            wall_utc_us, monotonic_at_wall_us, at_us);
    }
    const bool ready = start->runtime_id[0] != '\0' &&
        start->firmware_revision[0] != '\0' &&
        start->profile_revision[0] != '\0';
    if (ready) {
        portENTER_CRITICAL(&s_lock);
        if (s_native_request_recipe_valid &&
            s_native_request_us == start->requested_monotonic_us) {
            s_native_request_recipe_valid = false;
            s_native_request_us = 0;
            memset(s_native_request_shot_id, 0,
                   sizeof(s_native_request_shot_id));
        }
        portEXIT_CRITICAL(&s_lock);
    }
    return ready;
}

bool shot_loss_snapshot(coffee_shot_loss_t *loss) {
    if (loss == nullptr) return false;
    portENTER_CRITICAL(&s_lock);
    const bool pending = s_shot_loss_pending;
    if (pending) *loss = s_shot_loss;
    portEXIT_CRITICAL(&s_lock);
    return pending;
}

bool acknowledge_shot_loss(uint32_t generation, uint32_t revision) {
    if (generation == 0 || revision == 0) return false;
    bool acknowledged = false;
    portENTER_CRITICAL(&s_lock);
    if (s_shot_loss_pending && s_shot_loss.generation == generation &&
        s_shot_loss.revision == revision) {
        s_shot_loss_pending = false;
        s_shot_loss_ack_generation = generation;
        acknowledged = true;
    }
    portEXIT_CRITICAL(&s_lock);
    return acknowledged;
}

uint32_t shot_loss_ack_snapshot() {
    portENTER_CRITICAL(&s_lock);
    const uint32_t generation = s_shot_loss_ack_generation;
    portEXIT_CRITICAL(&s_lock);
    return generation;
}
