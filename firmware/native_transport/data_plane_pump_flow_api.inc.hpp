extern "C" bool coffee_data_plane_stop_learning_status(
    coffee_stop_learning_runtime_status_t *status) {
    if (status == nullptr) return false;
    memset(status, 0, sizeof(*status));
    portENTER_CRITICAL(&s_lock);
    status->loaded = s_stop_learning_loaded;
    status->pending = s_stop_learning_pending;
    status->available = s_stop_learning_state.available;
    status->revision = s_stop_learning_state.revision;
    status->correction_cg = s_stop_learning_state.available ?
        s_stop_learning_state.correction_cg : 0;
    coffee_text_copy(status->profile_key, sizeof(status->profile_key),
        s_stop_learning_state.available ?
            s_stop_learning_state.profile_key : "");
    coffee_text_copy(status->last_trained_shot_id, sizeof(status->last_trained_shot_id),
        s_stop_learning_state.available ?
            s_stop_learning_state.last_trained_shot_id : "");
    coffee_text_copy(status->error, sizeof(status->error), s_stop_learning_error);
    portEXIT_CRITICAL(&s_lock);
    return true;
}

extern "C" bool coffee_data_plane_selected_recipe(
    coffee_shot_recipe_t *recipe) {
    if (recipe == nullptr) return false;
    portENTER_CRITICAL(&s_lock);
    *recipe = s_recipes.selected().recipe;
    portEXIT_CRITICAL(&s_lock);
    return recipe->id[0] != '\0';
}

extern "C" bool coffee_data_plane_pump_strength_status(
    coffee_pump_strength_status_t *status) {
    if (status == nullptr) return false;
    portENTER_CRITICAL(&s_lock);
    pump_strength_copy_status(s_pump_strength, status);
    status->flow_model_flow_valid = s_pump_flow_model.flow_valid;
    status->flow_model_pressure_valid = s_pump_flow_model.pressure_valid;
    status->flow_model_revision = s_pump_flow_model_revision;
    status->flow_learning_state = s_pump_flow_learning_state;
    coffee_text_copy(status->flow_learning_completed_shot_id,
        sizeof(status->flow_learning_completed_shot_id),
        s_pump_flow_learning_completed_shot_id);
    status->flow_learning_completed_revision =
        s_pump_flow_learning_completed_revision;
    status->link = s_pump_link_status;
    portEXIT_CRITICAL(&s_lock);
    return true;
}

extern "C" bool coffee_data_plane_pump_interface_select(
    uint8_t mode, uint32_t expected_idle_generation) {
    bool accepted = false;
    portENTER_CRITICAL(&s_lock);
    const bool machine_idle =
        s_brew_observations.shot_idle_locked(s_status) &&
        !s_pump_auto_stop_handoff.pending && s_pump_strength_task != nullptr;
    coffee_drive_request_t request = {};
    request.start_percent = mode;
    request.revision = expected_idle_generation;
    accepted = machine_idle && coffee_pump_apply(
        &s_pump_strength, COFFEE_DRIVE_QUEUE_INTERFACE, &request);
    if (accepted) coffee_pump_link_pending(&s_pump_link_status);
    portEXIT_CRITICAL(&s_lock);
    if (accepted) pump_strength_notify_worker();
    return accepted;
}

extern "C" void coffee_data_plane_pump_strength_startup_notify(void) {
    pump_strength_notify_worker();
}

extern "C" bool coffee_data_plane_pump_strength_auto_stop_admit(
    const char *shot_id, uint32_t owner_id, uint32_t run_generation,
    uint32_t lifecycle_epoch, uint64_t admitted_us) {
    if (shot_id == nullptr || owner_id == 0 || run_generation == 0 ||
        lifecycle_epoch == 0 ||
        admitted_us == 0 ||
        strnlen(shot_id, COFFEE_SHOT_ID_BYTES) == 0 ||
        strnlen(shot_id, COFFEE_SHOT_ID_BYTES) >= COFFEE_SHOT_ID_BYTES)
        return false;
    const uint64_t observed_now_us = now_us();
    if (observed_now_us == 0 || admitted_us > observed_now_us) return false;
    bool accepted = false;
    portENTER_CRITICAL(&s_lock);
    char id[COFFEE_SHOT_ID_BYTES];
    const bool current_pump_shot = pump_view(s_pump_strength, id).shot_active &&
        strcmp(id, shot_id) == 0;
    const bool current_observation =
        s_brew_observations.auto_stop_observation_current_locked(
            s_status, shot_id, run_generation, lifecycle_epoch, admitted_us);
    if (current_pump_shot && current_observation &&
        !s_pump_auto_stop_handoff.pending) {
        s_pump_auto_stop_handoff.pending = 1;
        s_pump_auto_stop_handoff.owner_id = owner_id;
        s_pump_auto_stop_handoff.run_generation = run_generation;
        s_pump_auto_stop_handoff.lifecycle_epoch = lifecycle_epoch;
        s_pump_auto_stop_handoff.admitted_us = admitted_us;
        accepted = true;
    }
    portEXIT_CRITICAL(&s_lock);
    return accepted;
}

extern "C" bool coffee_data_plane_pump_strength_auto_stop_cancel(
    const char *shot_id, uint32_t owner_id, uint32_t run_generation,
    uint32_t lifecycle_epoch) {
    if (shot_id == nullptr || owner_id == 0 || run_generation == 0 ||
        lifecycle_epoch == 0) return false;
    bool cancelled = false;
    char id[COFFEE_SHOT_ID_BYTES];
    portENTER_CRITICAL(&s_lock);
    if (s_pump_auto_stop_handoff.pending &&
        s_pump_auto_stop_handoff.owner_id == owner_id &&
        s_pump_auto_stop_handoff.run_generation == run_generation &&
        s_pump_auto_stop_handoff.lifecycle_epoch == lifecycle_epoch &&
        pump_view(s_pump_strength, id).shot_active &&
        strcmp(id, shot_id) == 0) {
        memset(&s_pump_auto_stop_handoff, 0,
               sizeof(s_pump_auto_stop_handoff));
        cancelled = true;
    }
    portEXIT_CRITICAL(&s_lock);
    return cancelled;
}

extern "C" void coffee_data_plane_preinfusion_stop_failed(
    const char *shot_id, uint32_t generation) {
    coffee_drive_request_t request = {};
    if (!coffee_pump_strength_copy_id(request.shot_id, shot_id)) return;
    request.revision = generation;
    portENTER_CRITICAL(&s_lock);
    if (coffee_pump_apply(&s_pump_strength, COFFEE_DRIVE_STOP_FAILED, &request))
        coffee_pump_strength_next_generation(&s_brew_pump_command_generation);
    portEXIT_CRITICAL(&s_lock);
}

static bool pump_manual_command(uint8_t command, uint32_t percent,
    const char *expected_shot_id, uint32_t generation) {
    coffee_drive_request_t request = {};
    if (!pump_drive_id(request.shot_id, expected_shot_id)) return false;
    request.revision = generation;
    request.percent = percent;
    if (command == COFFEE_DRIVE_RESET) request.at = now_us();
    coffee_drive_effects_t effects = {};
    portENTER_CRITICAL(&s_lock);
    const bool accepted = !s_pump_auto_stop_handoff.pending &&
        coffee_pump_apply(&s_pump_strength, command, &request, nullptr, nullptr, &effects);
    if (accepted) coffee_pump_strength_next_generation(&s_brew_pump_command_generation);
    portEXIT_CRITICAL(&s_lock);
    if (effects.notify) pump_strength_notify_worker();
    if (effects.idle_started) coffee_uart_startup_prime_cancel();
    return accepted;
}

extern "C" bool coffee_data_plane_pump_strength_override(
    uint32_t percent, const char *expected_shot_id,
    uint32_t expected_idle_generation) {
    return percent <= 100U && pump_manual_command(COFFEE_DRIVE_OVERRIDE, percent,
        expected_shot_id, expected_idle_generation);
}

extern "C" bool coffee_data_plane_pump_strength_reset(
    const char *expected_shot_id, uint32_t expected_idle_generation) {
    return pump_manual_command(COFFEE_DRIVE_RESET, 0,
        expected_shot_id, expected_idle_generation);
}

extern "C" bool coffee_data_plane_pump_flow_configure(
    bool enabled, uint32_t delay_ms, uint32_t expected_revision) {
    if (delay_ms > 5000U) return false;
    coffee_pump_flow_settings_t settings = {};
    portENTER_CRITICAL(&s_lock);
    coffee_pump_view(&s_pump_strength, nullptr, nullptr, nullptr, nullptr, &settings);
    portEXIT_CRITICAL(&s_lock);
    settings.enabled = enabled ? 1U : 0U;
    settings.delay_ms = static_cast<uint16_t>(delay_ms);
    return coffee_data_plane_pump_flow_configure_settings(
        &settings, expected_revision);
}

extern "C" bool coffee_data_plane_pump_flow_configure_settings(
    const coffee_pump_flow_settings_t *settings,
    uint32_t expected_revision) {
    return coffee_data_plane_pump_flow_configure_model(
        settings, nullptr, expected_revision);
}

extern "C" bool coffee_data_plane_pump_flow_configure_model(
    const coffee_pump_flow_settings_t *settings,
    const coffee_pump_flow_model_t *model,
    uint32_t expected_revision) {
    return coffee_data_plane_pump_flow_configure_state(
        settings, model, nullptr, expected_revision);
}

extern "C" bool coffee_data_plane_pump_flow_configure_state(
    const coffee_pump_flow_settings_t *settings,
    const coffee_pump_flow_model_t *model,
    const coffee_pump_flow_learning_state_t *learning_state,
    uint32_t expected_revision) {
    if (!coffee_pump_calibration_valid(settings, model, learning_state)) return false;
    bool notify_worker = false;
    portENTER_CRITICAL(&s_lock);
    const bool accepted = !s_pump_auto_stop_handoff.pending &&
        coffee_pump_configure(&s_pump_strength, &s_pump_flow_model,
            &s_pump_flow_learning_state, &s_pump_flow_model_revision,
            expected_revision, settings, model, learning_state, &notify_worker);
    if (accepted) coffee_pump_strength_next_generation(&s_brew_pump_command_generation);
    portEXIT_CRITICAL(&s_lock);
    if (notify_worker) pump_strength_notify_worker();
    return accepted;
}

extern "C" bool coffee_data_plane_pump_flow_shot_fit(const char *shot_id,
    uint32_t expected_revision, coffee_pump_flow_shot_fit_t *fit) {
    if (shot_id == nullptr || fit == nullptr) return false;
    portENTER_CRITICAL(&s_lock);
    const bool matches = expected_revision == s_pump_flow_learning_completed_revision &&
        strcmp(shot_id, s_pump_flow_learning_completed_shot_id) == 0;
    if (matches) *fit = s_pump_flow_completed_fit;
    portEXIT_CRITICAL(&s_lock);
    return matches;
}

extern "C" bool coffee_data_plane_pump_flow_learning_commit(const char *shot_id,
    uint32_t expected_revision, const coffee_pump_flow_learning_state_t *learning) {
    if (shot_id == nullptr || !coffee_pump_flow_learning_state_valid(learning))
        return false;
    portENTER_CRITICAL(&s_lock);
    const bool accepted = !pump_view(s_pump_strength).shot_active &&
        expected_revision == s_pump_flow_learning_completed_revision &&
        strcmp(shot_id, s_pump_flow_learning_completed_shot_id) == 0 &&
        coffee_pump_strength_flow_learning_promote(&s_pump_strength, shot_id,
            expected_revision, expected_revision, learning);
    if (accepted) s_pump_flow_learning_state = *learning;
    portEXIT_CRITICAL(&s_lock);
    return accepted;
}

extern "C" bool coffee_data_plane_steam_water_ready(void) {
    bool ready = false;
    portENTER_CRITICAL(&s_lock);
    if (pump_view(s_pump_strength).steam_ready) {
        coffee_brew_input_t input = {};
        s_brew_observations.copy_brew_input_locked(&input);
        input.now_us = now_us();
        ready = coffee_brew_steam_input_safe(&input);
    }
    portEXIT_CRITICAL(&s_lock);
    return ready;
}

// Called after the brew owner has disarmed. Expire the old client's pending
// handoffs without erasing the recorder's observation of the physical shot.
extern "C" void coffee_data_plane_release_pump_control(void) {
    portENTER_CRITICAL(&s_lock);
    coffee_recipes_update(&s_recipes, COFFEE_BOOK_FINISH);
    s_pump_auto_stop_handoff = {};
    coffee_pump_strength_next_generation(&s_brew_pump_command_generation);
    const coffee_drive_request_t request = {};
    const bool notify = coffee_pump_apply(&s_pump_strength, COFFEE_DRIVE_RELEASE, &request);
    portEXIT_CRITICAL(&s_lock);
    if (notify) pump_strength_notify_worker();
}

extern "C" bool coffee_data_plane_brew_flush_override(bool active) {
    bool accepted = !active;
    bool notify_worker = false;
    portENTER_CRITICAL(&s_lock);
    if (active) {
        accepted = coffee_pump_strength_brew_flush_set(
            &s_pump_strength, true);
        notify_worker = accepted;
    } else {
        notify_worker = coffee_pump_strength_brew_flush_set(
            &s_pump_strength, false);
    }
    portEXIT_CRITICAL(&s_lock);
    if (notify_worker) pump_strength_notify_worker();
    return accepted;
}

extern "C" bool coffee_data_plane_live_recipe(
    coffee_shot_recipe_t *recipe) {
    if (recipe == nullptr) return false;
    portENTER_CRITICAL(&s_lock);
    const bool available = s_recipes.status().live_valid &&
        !s_brew_observations.shot_idle_locked(s_status);
    if (available) *recipe = s_recipes.live().recipe;
    portEXIT_CRITICAL(&s_lock);
    return available;
}

extern "C" bool coffee_data_plane_flow_debug_capture_configure(
    bool enabled) {
    coffee_pump_flow_debug_slot_t *candidate = nullptr;
    if (enabled && __atomic_load_n(&s_pump_flow_debug_slots,
            __ATOMIC_ACQUIRE) == nullptr) {
        candidate = static_cast<coffee_pump_flow_debug_slot_t *>(
            heap_caps_calloc(COFFEE_PUMP_FLOW_DEBUG_SLOT_COUNT,
                sizeof(coffee_pump_flow_debug_slot_t),
                MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (candidate == nullptr) return false;
    }
    bool discard_candidate = false;
    portENTER_CRITICAL(&s_lock);
    coffee_pump_flow_debug_slot_t *slots =
        __atomic_load_n(&s_pump_flow_debug_slots, __ATOMIC_ACQUIRE);
    if (candidate != nullptr && slots == nullptr)
        __atomic_store_n(&s_pump_flow_debug_slots, candidate, __ATOMIC_RELEASE);
    else if (candidate != nullptr)
        discard_candidate = true;
    __atomic_store_n(&s_pump_flow_debug_enabled, enabled, __ATOMIC_RELEASE);
    if (enabled) s_pump_flow_debug_error[0] = '\0';
    portEXIT_CRITICAL(&s_lock);
    if (discard_candidate) heap_caps_free(candidate);
    return true;
}

extern "C" bool coffee_data_plane_flow_debug_capture_status(
    coffee_pump_flow_debug_status_t *status) {
    if (status == nullptr) return false;
    memset(status, 0, sizeof(*status));
    portENTER_CRITICAL(&s_lock);
    status->enabled = __atomic_load_n(&s_pump_flow_debug_enabled,
        __ATOMIC_ACQUIRE) ? 1U : 0U;
    status->decision_capacity = COFFEE_PUMP_FLOW_DEBUG_DECISIONS_PER_SLOT;
    status->command_capacity = COFFEE_PUMP_FLOW_DEBUG_COMMANDS_PER_SLOT;
    status->dropped_shots = s_pump_flow_debug_dropped_shots;
    status->dropped_decisions = s_pump_flow_debug_dropped_decisions;
    status->dropped_commands = s_pump_flow_debug_dropped_commands;
    status->storage_errors = s_pump_flow_debug_storage_errors;
    coffee_text_copy(status->error, sizeof(status->error),
        s_pump_flow_debug_error);
    coffee_pump_flow_debug_slot_t *slots =
        __atomic_load_n(&s_pump_flow_debug_slots, __ATOMIC_ACQUIRE);
    if (slots != nullptr) {
        for (uint8_t index = 0;
             index < COFFEE_PUMP_FLOW_DEBUG_SLOT_COUNT; ++index) {
            const coffee_pump_flow_debug_slot_t &slot =
                slots[index];
            if (slot.state == COFFEE_PUMP_FLOW_DEBUG_SLOT_ACTIVE) {
                status->active = 1U;
                coffee_text_copy(status->active_shot_id,
                    sizeof(status->active_shot_id),
                    slot.start_snapshot.shot_id);
            }
        }
    }
    portEXIT_CRITICAL(&s_lock);
    return true;
}
