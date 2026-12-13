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
    *recipe = s_recipes.selected.recipe;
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
    accepted = machine_idle && coffee_pump_strength_interface_request(
        &s_pump_strength, mode, expected_idle_generation);
    if (accepted) {
        s_pump_link_status.interface_transition_pending = 1;
        pump_link_clear_stale_readback(&s_pump_link_status);
        s_pump_strength.readiness = COFFEE_PUMP_STRENGTH_WAITING;
        coffee_pump_strength_startup_calibration_update(
            &s_pump_strength, COFFEE_PUMP_STARTUP_CALIBRATION_WAITING,
            false, 0, false, 0, nullptr);
        coffee_pump_strength_set_error(&s_pump_strength, nullptr);
    }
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
    const bool current_pump_shot = s_pump_strength.shot_active &&
        strcmp(s_pump_strength.shot_id, shot_id) == 0;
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
    portENTER_CRITICAL(&s_lock);
    if (s_pump_auto_stop_handoff.pending &&
        s_pump_auto_stop_handoff.owner_id == owner_id &&
        s_pump_auto_stop_handoff.run_generation == run_generation &&
        s_pump_auto_stop_handoff.lifecycle_epoch == lifecycle_epoch &&
        s_pump_strength.shot_active &&
        strcmp(s_pump_strength.shot_id, shot_id) == 0) {
        memset(&s_pump_auto_stop_handoff, 0,
               sizeof(s_pump_auto_stop_handoff));
        cancelled = true;
    }
    portEXIT_CRITICAL(&s_lock);
    return cancelled;
}

extern "C" void coffee_data_plane_preinfusion_stop_failed(
    const char *shot_id, uint32_t generation) {
    if (shot_id == nullptr || generation == 0) return;
    portENTER_CRITICAL(&s_lock);
    if (s_pump_strength.shot_active &&
        strcmp(s_pump_strength.shot_id, shot_id) == 0 &&
        s_pump_strength.preinfusion.generation == generation) {
        coffee_preinfusion_stop_request_failed(
            &s_pump_strength.preinfusion);
        coffee_pump_strength_next_generation(&s_brew_pump_command_generation);
    }
    portEXIT_CRITICAL(&s_lock);
}

extern "C" bool coffee_data_plane_pump_strength_override(
    uint32_t percent, const char *expected_shot_id,
    uint32_t expected_idle_generation) {
    if (percent > 100U) return false;
    bool accepted = false;
    bool notify_worker = false;
    bool idle_target_started = false;
    portENTER_CRITICAL(&s_lock);
    const uint32_t previous_generation = s_pump_strength.desired_generation;
    accepted = !s_pump_auto_stop_handoff.pending &&
        coffee_pump_strength_override(&s_pump_strength, percent,
            expected_shot_id, expected_idle_generation);
    if (accepted) coffee_pump_strength_next_generation(&s_brew_pump_command_generation);
    notify_worker = accepted &&
        s_pump_strength.desired_generation != previous_generation;
    idle_target_started = accepted && !s_pump_strength.shot_active &&
        s_pump_strength.idle_apply_pending;
    portEXIT_CRITICAL(&s_lock);
    if (notify_worker) pump_strength_notify_worker();
    if (idle_target_started) coffee_uart_startup_prime_cancel();
    return accepted;
}

extern "C" bool coffee_data_plane_pump_strength_reset(
    const char *expected_shot_id, uint32_t expected_idle_generation) {
    bool accepted = false;
    bool notify_worker = false;
    bool idle_target_started = false;
    const uint64_t handback_us = now_us();
    portENTER_CRITICAL(&s_lock);
    const uint32_t previous_generation = s_pump_strength.desired_generation;
    accepted = !s_pump_auto_stop_handoff.pending &&
        coffee_pump_strength_reset(&s_pump_strength,
            expected_shot_id, expected_idle_generation, handback_us);
    if (accepted) coffee_pump_strength_next_generation(&s_brew_pump_command_generation);
    notify_worker = accepted &&
        s_pump_strength.desired_generation != previous_generation;
    idle_target_started = accepted && !s_pump_strength.shot_active &&
        s_pump_strength.idle_apply_pending;
    portEXIT_CRITICAL(&s_lock);
    if (notify_worker) pump_strength_notify_worker();
    if (idle_target_started) coffee_uart_startup_prime_cancel();
    return accepted;
}

extern "C" bool coffee_data_plane_pump_flow_configure(
    bool enabled, uint32_t delay_ms, uint32_t expected_revision) {
    if (delay_ms > 5000U) return false;
    coffee_pump_flow_settings_t settings = {};
    portENTER_CRITICAL(&s_lock);
    settings = s_pump_strength.flow_settings;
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
    if (!coffee_pump_flow_settings_valid(settings)) return false;
    if (learning_state != nullptr &&
        (!coffee_pump_flow_learning_state_valid(learning_state) ||
         fabsf(learning_state->mean_drive_exponent -
             settings->drive_exponent) > 0.0001f ||
         fabsf(learning_state->mean_pressure_coefficient_per_bar -
             settings->pressure_coefficient_per_bar) > 0.0001f ||
         learning_state->delay_ms != settings->delay_ms)) return false;
    if (model != nullptr && (model->flow_valid > 1U ||
            model->pressure_valid > 1U)) return false;
    if (model != nullptr) {
        for (uint8_t index = 0;
             index < COFFEE_PUMP_FLOW_CALIBRATION_POINTS; ++index) {
            if (model->flow_cg_s[index] >
                    2000U ||
                model->pressure_mbar[index] > 12000U) return false;
        }
    }
    bool accepted = false;
    bool notify_worker = false;
    portENTER_CRITICAL(&s_lock);
    const uint32_t previous_generation = s_pump_strength.desired_generation;
    const coffee_pump_flow_settings_t previous_settings =
        s_pump_strength.flow_settings;
    accepted = !s_pump_auto_stop_handoff.pending &&
        coffee_pump_strength_flow_configure_settings(&s_pump_strength,
            settings, expected_revision);
    if (accepted) {
        if (model != nullptr) s_pump_flow_model = *model;
        if (learning_state != nullptr) {
            s_pump_flow_learning_state = *learning_state;
        } else {
            coffee_pump_flow_learning_state_t next_learning =
                s_pump_flow_learning_state;
            if (!coffee_pump_flow_learning_state_valid(&next_learning))
                coffee_pump_flow_learning_state_default(settings,
                                                        &next_learning);
            const bool coefficients_changed =
                fabsf(previous_settings.drive_exponent -
                    settings->drive_exponent) > 0.0001f ||
                fabsf(previous_settings.pressure_coefficient_per_bar -
                    settings->pressure_coefficient_per_bar) > 0.0001f;
            const bool delay_changed = previous_settings.delay_ms !=
                settings->delay_ms;
            if (coefficients_changed) {
                next_learning.covariance_nn = 4.0f;
                next_learning.covariance_nk = 0.0f;
                next_learning.covariance_kk = 0.25f;
            }
            if (delay_changed) {
                memset(next_learning.delay_log_evidence, 0,
                    sizeof(next_learning.delay_log_evidence));
                next_learning.delay_observations = 0U;
            }
            next_learning.mean_drive_exponent = settings->drive_exponent;
            next_learning.mean_pressure_coefficient_per_bar =
                settings->pressure_coefficient_per_bar;
            next_learning.delay_ms = settings->delay_ms;
            s_pump_flow_learning_state = next_learning;
        }
        s_pump_flow_model_revision = s_pump_strength.flow_revision;
        coffee_pump_strength_next_generation(&s_brew_pump_command_generation);
    }
    notify_worker = accepted &&
        s_pump_strength.desired_generation != previous_generation;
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
    const bool accepted = !s_pump_strength.shot_active &&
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
    if (s_pump_strength.steam_mode && s_pump_strength.worker_available &&
        !s_pump_strength.shot_active && !s_pump_strength.active_override &&
        !s_pump_strength.brew_flush_override &&
        s_pump_strength.desired_valid &&
        s_pump_strength.desired_percent == COFFEE_PUMP_STRENGTH_DEFAULT_PERCENT &&
        !s_pump_strength.set_ack_uncertain) {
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
    s_recipes.request.valid = 0;
    s_pump_auto_stop_handoff = {};
    coffee_pump_strength_next_generation(&s_brew_pump_command_generation);
    const uint32_t previous = s_pump_strength.desired_generation;
    (void)coffee_pump_strength_brew_flush_set(&s_pump_strength, false);
    if (s_pump_strength.shot_active) {
        (void)coffee_pump_strength_end_shot(&s_pump_strength, s_pump_strength.shot_id);
    } else if (s_pump_strength.idle_request_valid) {
        coffee_pump_strength_reset_idle(&s_pump_strength);
    }
    const bool notify = previous != s_pump_strength.desired_generation;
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
    const bool available = s_recipes.live_valid &&
        !s_brew_observations.shot_idle_locked(s_status);
    if (available) *recipe = s_recipes.live.recipe;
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
