extern "C" bool coffee_data_plane_brew_lifecycle(
    uint8_t kind, uint64_t at_us, uint8_t terminal_status,
    uint8_t thermal_close_reason, const char *stop_reason) {
    if (at_us == 0 || kind < COFFEE_BREW_LIFECYCLE_REQUEST ||
        kind > COFFEE_BREW_LIFECYCLE_PUMP_ON) return false;
    const bool terminal = kind == COFFEE_BREW_LIFECYCLE_STOP ||
        kind == COFFEE_BREW_LIFECYCLE_WEIGHT_STOP;
    if ((terminal && terminal_status != COFFEE_SHOT_COMPLETE &&
         terminal_status != COFFEE_SHOT_INTERRUPTED) ||
        (kind == COFFEE_BREW_LIFECYCLE_WEIGHT_STOP &&
         terminal_status != COFFEE_SHOT_COMPLETE) ||
        (!terminal && (terminal_status != 0U ||
            thermal_close_reason != COFFEE_SHOT_THERMAL_CLOSE_NONE)) ||
        thermal_close_reason > COFFEE_SHOT_THERMAL_CLOSE_OWNER_REVOKED ||
        (terminal_status == COFFEE_SHOT_COMPLETE &&
            thermal_close_reason != COFFEE_SHOT_THERMAL_CLOSE_NONE)) return false;
    TelemetryInput input = {};
    input.kind = TELEMETRY_INPUT_BREW_LIFECYCLE;
    auto &event = input.value.brew_lifecycle;
    event.kind = kind;
    event.terminal_status = terminal_status;
    event.thermal_close_reason = thermal_close_reason;
    event.at_us = at_us;
    if (kind == COFFEE_BREW_LIFECYCLE_REQUEST) {
        uint8_t random_id[16] = {};
        static const char hex[] = "0123456789abcdef";
        esp_fill_random(random_id, sizeof(random_id));
        for (size_t i = 0; i < sizeof(random_id); ++i) {
            event.provisional_shot_id[i * 2U] = hex[random_id[i] >> 4];
            event.provisional_shot_id[i * 2U + 1U] = hex[random_id[i] & 0x0fU];
        }
    }
    bool track_terminal = terminal;
    if (terminal) {
        if (stop_reason != nullptr)
            coffee_text_copy(event.stop_reason,
                sizeof(event.stop_reason), stop_reason);
        portENTER_CRITICAL(&s_lock);
        if (s_recipes.request.requested_us <= at_us) {
            memcpy(event.provisional_shot_id, s_recipes.request.shot_id,
                   sizeof(event.provisional_shot_id));
            s_recipes.request.valid = 0U;
        }
        if (s_pending_brew_terminal_state != kPendingBrewTerminalEmpty) {
            if (s_pending_brew_terminal.same_terminal(event)) {
                portEXIT_CRITICAL(&s_lock);
                return true;
            }
            track_terminal = false;
        } else {
            s_pending_brew_terminal = event;
            s_pending_brew_terminal_state = kPendingBrewTerminalQueued;
        }
        portEXIT_CRITICAL(&s_lock);
    } else {
        portENTER_CRITICAL(&s_lock);
        if (kind == COFFEE_BREW_LIFECYCLE_REQUEST) {
            if (!s_recipes.begin(at_us, event.provisional_shot_id)) {
                portEXIT_CRITICAL(&s_lock);
                return false;
            }
        } else if (kind == COFFEE_BREW_LIFECYCLE_ADMISSION ||
                   kind == COFFEE_BREW_LIFECYCLE_START) {
            auto &request = s_recipes.request;
            if (!request.valid || at_us < request.requested_us) {
                portEXIT_CRITICAL(&s_lock);
                return false;
            }
            if (kind == COFFEE_BREW_LIFECYCLE_ADMISSION) request.admission_us = at_us;
            else request.execution_start_us = at_us;
        } else if (kind == COFFEE_BREW_LIFECYCLE_PUMP_ON) {
            event.pump_on = s_progress.trace(COFFEE_PROFILE_TRACE_PUMP_ON);
        }
        memcpy(event.provisional_shot_id,
               s_recipes.request.shot_id, sizeof(event.provisional_shot_id));
        portEXIT_CRITICAL(&s_lock);
    }
    auto queue = __atomic_load_n(&s_telemetry_queue, __ATOMIC_ACQUIRE);
    const bool queued = queue && xQueueSend(queue, &input, 0) == pdTRUE;
    if (!queued && terminal) {
        if (!track_terminal) return false;
        portENTER_CRITICAL(&s_lock);
        const bool retained = s_pending_brew_terminal_state != kPendingBrewTerminalEmpty &&
            s_pending_brew_terminal.same_terminal(event);
        if (retained) s_pending_brew_terminal_state = kPendingBrewTerminalDeferred;
        portEXIT_CRITICAL(&s_lock);
        return retained;
    }
    const uint32_t depth = queued ? uxQueueMessagesWaiting(queue) : 0;
    portENTER_CRITICAL(&s_lock);
    auto &request = s_recipes.request;
    if (kind == COFFEE_BREW_LIFECYCLE_CANCEL && request.valid &&
        at_us >= request.requested_us) s_recipes.cancel();
    if (!queued) {
        if (request.valid && (kind == COFFEE_BREW_LIFECYCLE_REQUEST ||
            kind == COFFEE_BREW_LIFECYCLE_ADMISSION || kind == COFFEE_BREW_LIFECYCLE_START))
            request.recording_update_pending = 1U;
        if (s_shot_admission_dropped != UINT32_MAX) ++s_shot_admission_dropped;
    } else if (depth > s_telemetry_high_water) s_telemetry_high_water = depth;
    portEXIT_CRITICAL(&s_lock);
    coffee_data_plane_control_owner_wake();
    return true;
}

extern "C" void coffee_brew_enter(coffee_brew_access_t *access) {
    portENTER_CRITICAL(&s_lock);
    access->pump = &s_pump_strength;
    access->model = &s_pump_flow_model;
    access->prior = &s_pump_flow_learning_state;
    access->generation = s_brew_pump_command_generation;
    access->model_revision = s_pump_flow_model_revision;
    access->request_valid = s_recipes.request.valid;
    access->requested_us = s_recipes.request.requested_us;
}

extern "C" void coffee_brew_leave(void) { portEXIT_CRITICAL(&s_lock); }

extern "C" void coffee_brew_prepare_locked(
        const coffee_brew_runtime_snapshot_t *snapshot, bool executing,
        coffee_profile_program_t *program) {
    if (executing) s_pump_auto_stop_handoff = {};
    if (executing && strcmp(s_recipes.request.shot_id, snapshot->native_request.shot_id) == 0)
        *program = s_recipes.requested.program;
    else if (s_recipes.live.program.version != 0 && s_recipes.live_valid &&
        strcmp(snapshot->shot_live.shot_id, s_status.shot_live.shot_id) == 0)
        *program = s_recipes.live.program;
    else program->version = 0;
}

extern "C" bool coffee_brew_observe_locked(
        const coffee_brew_runtime_snapshot_t *snapshot, bool closing) {
    return closing ?
        s_brew_observations.matches_current_shot_close_locked(s_status, snapshot) :
        s_brew_observations.matches_current_locked(s_status, snapshot);
}

extern "C" void coffee_brew_publish_locked(
        const coffee_brew_pump_decision_status_t *status, uint64_t shot_start,
        uint64_t stage_start, uint32_t cancel_owner) {
    if (status) s_progress.publish(*status, shot_start, stage_start);
    if (cancel_owner && s_pump_auto_stop_handoff.pending &&
        s_pump_auto_stop_handoff.owner_id == cancel_owner)
        s_pump_auto_stop_handoff = {};
}

extern "C" void coffee_brew_fit_locked(const char *id, uint32_t revision,
        const coffee_pump_flow_shot_fit_t *fit,
        const coffee_pump_flow_learning_state_t *promoted) {
    if (promoted) s_pump_flow_learning_state = *promoted;
    memcpy(s_pump_flow_learning_completed_shot_id, id,
           sizeof(s_pump_flow_learning_completed_shot_id));
    s_pump_flow_learning_completed_revision = revision;
    if (fit) s_pump_flow_completed_fit = *fit;
    else memset(&s_pump_flow_completed_fit, 0, sizeof(s_pump_flow_completed_fit));
    s_control_owner_wake_reasons |= COFFEE_CONTROL_OWNER_WAKE_FLOW_LEARNING;
}

extern "C" void coffee_brew_trace(uint64_t at, const char *shot_id,
                                  const coffee_profile_trace_entry_t *entry) {
    auto queue = __atomic_load_n(&s_telemetry_queue, __ATOMIC_ACQUIRE);
    if (!queue) return;
    TelemetryInput input = {};
    input.kind = TELEMETRY_INPUT_BREW_PROFILE;
    input.value.brew_profile.at_us = at;
    memcpy(input.value.brew_profile.shot_id, shot_id, sizeof(input.value.brew_profile.shot_id));
    input.value.brew_profile.entry = *entry;
    (void)xQueueSend(queue, &input, 0);
}

extern "C" void coffee_brew_capture(int8_t *slot, bool begin,
        const char *shot_id, uint32_t revision, uint32_t model_revision,
        uint64_t start, uint64_t now, const coffee_pump_flow_settings_t *settings,
        const coffee_pump_flow_model_t *model,
        const coffee_pump_flow_learning_state_t *posterior) {
    if (begin)
        flow_debug_capture_begin(slot, shot_id, revision, model_revision,
            start, now, settings, model, posterior);
    else
        flow_debug_capture_finish(slot, shot_id, revision, model_revision,
            start, now, settings, model, posterior);
}

extern "C" void coffee_brew_finish_decision(uint32_t cancel_owner,
        int8_t slot, const coffee_pump_flow_debug_decision_t *debug,
        const char *shot_id, bool notify) {
    if (cancel_owner) (void)coffee_uart_control_auto_stop_cancel(cancel_owner);
    if (debug) flow_debug_capture_decision(slot, debug, shot_id);
    if (notify) pump_strength_notify_worker();
}


extern "C" void coffee_data_plane_brew_request_snapshot(
    coffee_brew_request_snapshot_t *request) {
    portENTER_CRITICAL(&s_lock);
    *request = s_recipes.request;
    portEXIT_CRITICAL(&s_lock);
}

extern "C" bool coffee_data_plane_brew_runtime_snapshot(
    coffee_brew_runtime_snapshot_t *snapshot) {
    if (snapshot == nullptr) return false;
    memset(snapshot, 0, sizeof(*snapshot));
    portENTER_CRITICAL(&s_lock);
    s_brew_observations.copy_runtime_projection_locked(s_status, snapshot);
    snapshot->machine_powered_at_us = s_machine_powered_at_us;
    snapshot->temperature_learning = s_temperature_learning_status;
    memcpy(snapshot->runtime_id, s_runtime_id,
           sizeof(snapshot->runtime_id) - 1U);
    snapshot->temperature_learning_reset_epoch =
        s_temperature_learning_reset_epoch;
    s_recipes.project(*snapshot);
    if (snapshot->pump_recipe.valid &&
        snapshot->pump_recipe.profile_kind == COFFEE_RECIPE_STAGES) {
        snapshot->pump_decision = s_progress.decision;
    } else {
        coffee_pump_preinfusion_snapshot(&s_pump_strength.preinfusion,
                                         &snapshot->pump_decision.preinfusion);
        snapshot->pump_decision.flow_ramp_complete = s_pump_strength.flow.ramp_complete;
        snapshot->pump_decision.flow_ramp_complete_us = s_pump_strength.flow.ramp_complete_us;
    }
    if (snapshot->native_request.valid) {
        snapshot->native_request.flow_ramp_complete =
            s_pump_strength.flow.ramp_complete;
        snapshot->native_request.flow_ramp_complete_us =
            s_pump_strength.flow.ramp_complete_us;
        snapshot->native_request.output_so_far_g =
            snapshot->native_request.execution_start_us == snapshot->shot_live.start_monotonic_us &&
            strcmp(snapshot->native_request.shot_id, snapshot->shot_live.shot_id) == 0 &&
            snapshot->shot_live.has_last_weight_delta &&
            snapshot->shot_live.last_weight_delta_cg > 0 ?
                (float)snapshot->shot_live.last_weight_delta_cg / 100.0f :
                0.0f;
    }
    if (s_pump_strength.shot_active &&
        s_pump_strength.preinfusion.phase == COFFEE_PREINFUSION_FAILED) {
        snapshot->preinfusion_failure_reason =
            s_pump_strength.preinfusion.failure_reason;
        snapshot->preinfusion_generation =
            s_pump_strength.preinfusion.generation;
        memcpy(snapshot->preinfusion_shot_id, s_pump_strength.shot_id,
               sizeof(snapshot->preinfusion_shot_id));
    }
    portEXIT_CRITICAL(&s_lock);
    return true;
}

extern "C" uint32_t coffee_data_plane_temperature_learning_reset(
    const char *profile_key) {
    const size_t profile_length = profile_key == nullptr ? 0 :
        strnlen(profile_key, COFFEE_STOP_LEARNING_PROFILE_KEY_BYTES);
    if (profile_length >= COFFEE_STOP_LEARNING_PROFILE_KEY_BYTES) return 0;
    coffee_shot_request_t request = {};
    request.kind = COFFEE_SHOT_REQUEST_TEMPERATURE_LEARNING_RESET;
    if (profile_key != nullptr)
        coffee_text_copy(request.payload.temperature_learning_profile_key,
            sizeof(request.payload.temperature_learning_profile_key), profile_key);
    portENTER_CRITICAL(&s_lock);
    if (++s_temperature_learning_reset_epoch == 0)
        s_temperature_learning_reset_epoch = 1;
    s_temperature_learning_reset_unresolved = true;
    s_temperature_learning_status.reset_epoch =
        s_temperature_learning_reset_epoch;
    s_temperature_learning_status.reset_pending = 1;
    s_temperature_learning_status.error[0] = '\0';
    s_temperature_learning_error[0] = '\0';
    portEXIT_CRITICAL(&s_lock);
    const uint32_t job_id = coffee_data_plane_shot_submit(&request);
    if (job_id == 0) {
        portENTER_CRITICAL(&s_lock);
        coffee_text_copy(s_temperature_learning_error,
            sizeof(s_temperature_learning_error), "temperature learning reset unavailable");
        coffee_text_copy(s_temperature_learning_status.error,
            sizeof(s_temperature_learning_status.error), "temperature learning reset unavailable");
        portEXIT_CRITICAL(&s_lock);
    }
    return job_id;
}

extern "C" bool coffee_data_plane_temperature_learning_status(
    coffee_temperature_learning_runtime_status_t *status) {
    if (status == nullptr) return false;
    portENTER_CRITICAL(&s_lock);
    *status = s_temperature_learning_status;
    status->loaded = s_temperature_learning_loaded ? 1U : 0U;
    status->pending = s_temperature_learning_pending ? 1U : 0U;
    status->reset_pending = s_temperature_learning_reset_unresolved ? 1U : 0U;
    status->reset_epoch = s_temperature_learning_reset_epoch;
    // Both buffers have the same fixed size and the source is always terminated.
    // Keep this recurring snapshot copy out of the printf stack descent.
    memcpy(status->error, s_temperature_learning_error, sizeof(status->error));
    portEXIT_CRITICAL(&s_lock);
    return true;
}
