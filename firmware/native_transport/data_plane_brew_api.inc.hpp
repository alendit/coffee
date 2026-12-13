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
            auto &trace = event.pump_on;
            trace.stage = s_profile_decision.profile_stage;
            trace.pump = s_profile_decision.profile_pump;
            trace.target = s_profile_decision.profile_target;
            trace.water_ml = s_profile_decision.profile_water_ml;
            trace.reason = COFFEE_PROFILE_TRACE_PUMP_ON;
        }
        memcpy(event.provisional_shot_id,
               s_recipes.request.shot_id, sizeof(event.provisional_shot_id));
        portEXIT_CRITICAL(&s_lock);
    }
    const bool queued = s_telemetry_queue &&
        xQueueSend(s_telemetry_queue, &input, 0) == pdTRUE;
    if (!queued && terminal) {
        if (!track_terminal) return false;
        portENTER_CRITICAL(&s_lock);
        const bool retained = s_pending_brew_terminal_state != kPendingBrewTerminalEmpty &&
            s_pending_brew_terminal.same_terminal(event);
        if (retained) s_pending_brew_terminal_state = kPendingBrewTerminalDeferred;
        portEXIT_CRITICAL(&s_lock);
        return retained;
    }
    const uint32_t depth = queued ? uxQueueMessagesWaiting(s_telemetry_queue) : 0;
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

extern "C" bool coffee_data_plane_brew_pump_decision_step(
    const coffee_brew_runtime_snapshot_t *snapshot,
    coffee_brew_pump_decision_status_t *status) {
    if (snapshot == nullptr || status == nullptr) return false;
    BrewPumpDecisionScratch *owner = s_brew_pump_decision;
    uint32_t command_generation = 0U;
    uint32_t flow_revision = 0U;
    uint32_t model_revision = 0U;
    uint32_t desired_generation = 0U;
    uint8_t active_override = 0U;
    uint8_t shot_active = 0U;
    char shot_id[COFFEE_SHOT_ID_BYTES] = {};
    portENTER_CRITICAL(&s_lock);
    const bool executing = snapshot->native_request.valid &&
        snapshot->native_request.execution_start_us != 0U;
    if ((executing || snapshot->shot_live.phase == COFFEE_SHOT_LIVE_MACHINE) &&
        (!s_pump_strength.shot_active || (executing &&
         strcmp(s_pump_strength.shot_id, snapshot->native_request.shot_id) != 0))) {
        coffee_pump_strength_interface_preempt_for_shot(&s_pump_strength);
        if (executing) s_pump_auto_stop_handoff = {};
        if (executing && strcmp(s_recipes.request.shot_id, snapshot->native_request.shot_id) == 0)
            owner->profile_program = s_recipes.requested.program;
        else if (s_recipes.live.program.version != 0 && s_recipes.live_valid &&
            strcmp(snapshot->shot_live.shot_id, s_status.shot_live.shot_id) == 0)
            owner->profile_program = s_recipes.live.program;
        else owner->profile_program.version = 0;
    }
    command_generation = s_brew_pump_command_generation;
    flow_revision = s_pump_strength.flow_revision;
    model_revision = s_pump_flow_model_revision;
    desired_generation = s_pump_strength.desired_generation;
    active_override = s_pump_strength.active_override;
    shot_active = s_pump_strength.shot_active;
    memcpy(shot_id, s_pump_strength.shot_id, sizeof(shot_id));
    if (owner->completed_fit_pending &&
        (owner->pending_completed_revision != flow_revision ||
         owner->pending_completed_model_revision != model_revision)) {
        owner->completed_fit_pending = false;
        owner->pending_completed_manual_override = false;
        owner->pending_learning_promoted = false;
        owner->pending_completed_shot_id[0] = '\0';
        owner->pending_completed_revision = UINT32_MAX;
        owner->pending_completed_model_revision = UINT32_MAX;
    }
    if (owner->completed_fit_pending && s_pump_strength.shot_active &&
        strcmp(s_pump_strength.shot_id,
               owner->pending_completed_shot_id) == 0) {
        coffee_text_copy(owner->flow_learning_shot_id,
            sizeof(owner->flow_learning_shot_id),
            owner->pending_completed_shot_id);
        owner->flow_learning_revision = owner->pending_completed_revision;
        owner->flow_learning_shot_revision =
            s_pump_strength.flow_shot_revision;
        if (owner->pending_completed_manual_override ||
            s_pump_strength.active_override) {
            /* End-shot clears the override; latch its learning disqualification first. */
            owner->pending_completed_manual_override = true;
            owner->flow_learning_manual_override = 1U;
            owner->pending_learning_promoted = false;
        }
    }
    owner->candidate = s_pump_strength;
    owner->profile_candidate = owner->profile;
    if (!owner->pending_learning_promoted)
        owner->learning_prior = s_pump_flow_learning_state;
    owner->flow_model_changed =
        owner->flow_model_revision_seen != s_pump_flow_model_revision;
    if (owner->flow_model_changed) {
        owner->flow_model = s_pump_flow_model;
        owner->flow_model_revision_seen = s_pump_flow_model_revision;
    }
    portEXIT_CRITICAL(&s_lock);

    const bool debug_shot_ended = owner->flow_learning_shot_id[0] != '\0' &&
        (snapshot->shot_live.phase != COFFEE_SHOT_LIVE_MACHINE ||
         strcmp(owner->flow_learning_shot_id,
                snapshot->shot_live.shot_id) != 0) &&
        (!snapshot->pump_measurements.auto_stop_pending ||
         snapshot->pump_measurements.auto_stop_complete);
    if (debug_shot_ended)
        flow_debug_capture_finish(owner, owner->flow_learning_shot_id,
            owner->candidate.flow_revision, model_revision,
            owner->flow_learning_shot_start_us,
            snapshot->input.now_us, &owner->candidate.flow_settings,
            &owner->flow_model, &owner->flow_learner.candidate);

    BrewPumpDecisionResult result = {};
    coffee_brew_pump_decision_calculate(owner, snapshot, &result);
    if (result.completed_shot_id[0] != '\0') {
        const bool same_pending_identity = owner->completed_fit_pending &&
            owner->pending_completed_revision == result.completed_revision &&
            owner->pending_completed_model_revision == model_revision &&
            strcmp(owner->pending_completed_shot_id,
                   result.completed_shot_id) == 0;
        if (!same_pending_identity) {
            coffee_text_copy(owner->pending_completed_shot_id,
                sizeof(owner->pending_completed_shot_id),
                result.completed_shot_id);
            owner->pending_completed_revision = result.completed_revision;
            owner->pending_completed_model_revision = model_revision;
            owner->completed_fit_pending = true;
            owner->pending_completed_manual_override = false;
            owner->pending_learning_promoted = false;
        }
        if (result.completed_manual_override) {
            owner->pending_completed_manual_override = true;
            owner->pending_learning_promoted = false;
        } else if (result.learning_promoted && !owner->pending_completed_manual_override) {
            owner->pending_learning_promoted = true;
        }
    }
    /* A rejected close discarded the candidate's settings; reapply its prior
     * only when a later calculation closes that same shot. */
    if (result.shot_ended && !result.learning_promoted &&
        owner->pending_learning_promoted &&
        strcmp(owner->pending_completed_shot_id, shot_id) == 0) {
        owner->pending_learning_promoted = coffee_pump_strength_flow_learning_promote(
            &owner->candidate, owner->pending_completed_shot_id,
            owner->pending_completed_revision,
            owner->pending_completed_revision, &owner->learning_prior);
    }
    if (result.shot_started && owner->flow_debug_slot_index < 0)
        flow_debug_capture_begin(owner, &owner->candidate,
            &owner->flow_model, &owner->learning_prior,
            model_revision,
            owner->flow_learning_shot_start_us, snapshot->input.now_us);
    bool notify_worker = false;
    bool committed = false;
    bool flow_learning_completed = false;
    portENTER_CRITICAL(&s_lock);
    const bool current_command =
        s_brew_pump_command_generation == command_generation &&
        s_pump_strength.flow_revision == flow_revision &&
        s_pump_flow_model_revision == model_revision &&
        s_pump_strength.desired_generation == desired_generation &&
        s_pump_strength.active_override == active_override &&
        s_pump_strength.shot_active == shot_active &&
        strcmp(s_pump_strength.shot_id, shot_id) == 0;
    const bool shot_close_only = result.shot_ended && !result.shot_started &&
        !result.flow_candidate_valid && !result.preinfusion_changed &&
        !result.status.profile_active;
    const bool current_observation =
        (shot_close_only ?
            s_brew_observations.matches_current_shot_close_locked(
                s_status, snapshot) :
            s_brew_observations.matches_current_locked(s_status, snapshot)) &&
        s_recipes.request.valid == snapshot->native_request.valid &&
        s_recipes.request.requested_us == snapshot->native_request.requested_us;
    if (owner->completed_fit_pending && s_pump_strength.shot_active &&
        s_pump_strength.active_override &&
        strcmp(s_pump_strength.shot_id,
               owner->pending_completed_shot_id) == 0) {
        owner->pending_completed_manual_override = true;
        owner->pending_learning_promoted = false;
    }
    if (current_command && current_observation) {
        coffee_pump_strength_state_t &pump = owner->candidate;
        if (result.shot_started || result.shot_ended ||
            result.flow_candidate_valid || result.preinfusion_changed) {
            s_pump_strength.shot_active = pump.shot_active;
            s_pump_strength.active_override = pump.active_override;
            s_pump_strength.active_override_percent =
                pump.active_override_percent;
            s_pump_strength.idle_request_valid = pump.idle_request_valid;
            s_pump_strength.idle_apply_pending = pump.idle_apply_pending;
            s_pump_strength.shot_recipe_percent = pump.shot_recipe_percent;
            s_pump_strength.flow_shot_revision = pump.flow_shot_revision;
            memcpy(s_pump_strength.shot_id, pump.shot_id,
                   sizeof(s_pump_strength.shot_id));
            s_pump_strength.flow = pump.flow;
            s_pump_strength.preinfusion = pump.preinfusion;
            if (!coffee_pump_flow_settings_equal(
                    &s_pump_strength.flow_settings, &pump.flow_settings)) {
                s_pump_strength.flow_settings = pump.flow_settings;
                s_pump_strength.flow_delay_ms = pump.flow_delay_ms;
                s_pump_strength.flow_enabled = pump.flow_enabled;
            }
            if (result.shot_started || result.shot_ended ||
                result.preinfusion_changed ||
                pump.desired_percent != s_pump_strength.desired_percent) {
                s_pump_strength.desired_percent = pump.desired_percent;
                s_pump_strength.desired_valid = pump.desired_valid;
                s_pump_strength.desired_generation = pump.desired_generation;
                if (!s_pump_strength.set_ack_uncertain) {
                    s_pump_strength.readiness = s_pump_strength.worker_available ?
                        COFFEE_PUMP_STRENGTH_WAITING :
                        COFFEE_PUMP_STRENGTH_UNAVAILABLE;
                    coffee_pump_strength_set_error(&s_pump_strength, nullptr);
                }
                notify_worker = true;
            }
            s_pump_strength.idle_generation = pump.idle_generation;
            s_profile_decision = result.status;
            if (result.status.profile_active) {
                const auto &profile = owner->profile_candidate;
                if (s_stage_shot_start_us != profile.shot_start_us) {
                    s_stage_shot_start_us = profile.shot_start_us;
                    s_stage_entries = 1;
                    s_stage_start_ms[0] = 0;
                }
                if (profile.stage == s_stage_entries && profile.stage < COFFEE_RECIPE_PROFILE_STAGES) {
                    s_stage_start_ms[s_stage_entries++] =
                        (profile.stage_start_us - profile.shot_start_us) / 1000;
                }
            }
            committed = true;
        }
        /* Wait ticks can accept observations while the original pump shot remains live. */
        const bool completed_shot_departed =
            owner->completed_fit_pending &&
            (!s_pump_strength.shot_active ||
             strcmp(s_pump_strength.shot_id,
                    owner->pending_completed_shot_id) != 0);
        if (completed_shot_departed &&
            owner->pending_completed_revision == s_pump_strength.flow_revision &&
            owner->pending_completed_model_revision ==
                s_pump_flow_model_revision) {
            if (owner->pending_learning_promoted)
                s_pump_flow_learning_state = owner->learning_prior;
            coffee_text_copy(s_pump_flow_learning_completed_shot_id,
                sizeof(s_pump_flow_learning_completed_shot_id),
                owner->pending_completed_shot_id);
            s_pump_flow_learning_completed_revision =
                owner->pending_completed_revision;
            if (owner->pending_completed_manual_override)
                memset(&s_pump_flow_completed_fit, 0, sizeof(s_pump_flow_completed_fit));
            else
                s_pump_flow_completed_fit = owner->completed_fit_scratch;
            s_control_owner_wake_reasons |=
                COFFEE_CONTROL_OWNER_WAKE_FLOW_LEARNING;
            flow_learning_completed = true;
            owner->completed_fit_pending = false;
            owner->pending_learning_promoted = false;
            owner->pending_completed_manual_override = false;
            owner->pending_completed_shot_id[0] = '\0';
            owner->pending_completed_revision = UINT32_MAX;
            owner->pending_completed_model_revision = UINT32_MAX;
        }
        if (result.cancel_auto_stop_owner_id != 0U &&
            s_pump_auto_stop_handoff.pending &&
            s_pump_auto_stop_handoff.owner_id ==
                result.cancel_auto_stop_owner_id)
            s_pump_auto_stop_handoff = {};
    }
    portEXIT_CRITICAL(&s_lock);

    if (flow_learning_completed)
        coffee_data_plane_control_owner_wake();
    if (!committed && (result.shot_started || result.shot_ended ||
                       result.flow_candidate_valid)) return false;
    if (committed && result.status.profile_active) {
        owner->profile_candidate.pump_off = result.status.profile_pump == COFFEE_PROFILE_PUMP_OFF ||
            owner->candidate.desired_percent == 0U;
        owner->profile = owner->profile_candidate;
        if (result.profile_trace.reason != 0U && s_telemetry_queue != nullptr) {
            TelemetryInput input = {};
            input.kind = TELEMETRY_INPUT_BREW_PROFILE;
            input.value.brew_profile.at_us = snapshot->input.now_us;
            memcpy(input.value.brew_profile.shot_id, owner->candidate.shot_id,
                   sizeof(input.value.brew_profile.shot_id));
            input.value.brew_profile.entry = result.profile_trace;
            (void)xQueueSend(s_telemetry_queue, &input, 0);
        }
    } else if (committed && result.shot_ended && owner->profile.shot_start_us != 0) {
        owner->profile = {};
    }
    if (result.preinfusion_owner_clear)
        (void)coffee_uart_preinfusion_update(
            result.preinfusion_owner_clear_shot_id,
            result.preinfusion_owner_clear_generation, false, false);
    else if (result.preinfusion_changed && owner->candidate.shot_active &&
             owner->candidate.preinfusion.enabled) {
        const bool owner_ready = coffee_uart_preinfusion_update(
            owner->candidate.shot_id,
            owner->candidate.preinfusion.generation, true,
            result.preinfusion_owner_pump_enabled != 0U);
        if (!owner_ready && result.preinfusion_owner_pump_enabled) {
            (void)coffee_preinfusion_fail(
                &owner->candidate.preinfusion,
                COFFEE_PREINFUSION_FAILURE_CONTROL_CONFLICT);
            owner->candidate.desired_percent = 0U;
            owner->candidate.desired_valid = 1U;
            coffee_pump_strength_next_generation(
                &owner->candidate.desired_generation);
            portENTER_CRITICAL(&s_lock);
            if (s_pump_strength.shot_active &&
                strcmp(s_pump_strength.shot_id,
                       owner->candidate.shot_id) == 0) {
                s_pump_strength.preinfusion =
                    owner->candidate.preinfusion;
                s_pump_strength.desired_percent = 0U;
                s_pump_strength.desired_generation =
                    owner->candidate.desired_generation;
            }
            portEXIT_CRITICAL(&s_lock);
            notify_worker = true;
            result.status.preinfusion.failure_reason =
                COFFEE_PREINFUSION_FAILURE_CONTROL_CONFLICT;
            result.status.preinfusion.stop_request_failed =
                owner->candidate.preinfusion.stop_request_failed;
        }
    }
    if (result.cancel_auto_stop_owner_id != 0U)
        (void)coffee_uart_control_auto_stop_cancel(
            result.cancel_auto_stop_owner_id);
    if (result.debug_valid)
        flow_debug_capture_decision(owner->flow_debug_slot_index,
            &result.debug, owner->candidate.shot_id);
    if (notify_worker) pump_strength_notify_worker();
    *status = result.status;
    return true;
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
        snapshot->pump_decision = s_profile_decision;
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
