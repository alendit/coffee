extern "C" bool coffee_data_plane_brew_lifecycle(
    uint8_t kind, uint64_t at_us, uint8_t terminal_status,
    uint8_t thermal_close_reason) {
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
    char request_shot_id[COFFEE_SHOT_ID_BYTES] = {};
    if (kind == COFFEE_BREW_LIFECYCLE_REQUEST) {
        uint8_t random_id[16] = {};
        static const char hex[] = "0123456789abcdef";
        esp_fill_random(random_id, sizeof(random_id));
        for (size_t i = 0; i < sizeof(random_id); ++i) {
            request_shot_id[i * 2U] = hex[random_id[i] >> 4];
            request_shot_id[i * 2U + 1U] = hex[random_id[i] & 0x0fU];
        }
    }
    TelemetryInput input = {};
    input.kind = TELEMETRY_INPUT_BREW_LIFECYCLE;
    input.value.brew_lifecycle.kind = kind;
    input.value.brew_lifecycle.terminal_status = terminal_status;
    input.value.brew_lifecycle.thermal_close_reason = thermal_close_reason;
    input.value.brew_lifecycle.at_us = at_us;
    if (kind == COFFEE_BREW_LIFECYCLE_REQUEST)
        memcpy(input.value.brew_lifecycle.provisional_shot_id,
               request_shot_id, sizeof(request_shot_id));

    bool track_terminal = terminal;
    if (terminal) {
        portENTER_CRITICAL(&s_lock);
        if (s_native_request_snapshot.requested_us <= at_us) {
            memcpy(input.value.brew_lifecycle.provisional_shot_id, s_native_request_snapshot.shot_id,
                   sizeof(input.value.brew_lifecycle.provisional_shot_id));
            s_native_request_snapshot.valid = 0U;
        }
        if (s_pending_brew_terminal_state != kPendingBrewTerminalEmpty) {
            const bool duplicate =
                s_pending_brew_terminal.kind == kind &&
                s_pending_brew_terminal.at_us == at_us &&
                s_pending_brew_terminal.terminal_status == terminal_status &&
                s_pending_brew_terminal.thermal_close_reason ==
                    thermal_close_reason;
            if (duplicate) {
                portEXIT_CRITICAL(&s_lock);
                return true;
            }
            track_terminal = false;
        } else {
            s_pending_brew_terminal = input.value.brew_lifecycle;
            s_pending_brew_terminal_state = kPendingBrewTerminalQueued;
        }
        portEXIT_CRITICAL(&s_lock);
    } else {
        portENTER_CRITICAL(&s_lock);
        if (kind == COFFEE_BREW_LIFECYCLE_REQUEST) {
            if (s_native_request_snapshot.valid) {
                portEXIT_CRITICAL(&s_lock);
                return false;
            }
            s_native_request_recipe = s_selected_recipe;
            s_request_profile_yield_g = s_selected_profile_yield_g;
            if (s_selected_recipe_program.version != 0)
                s_native_request_recipe_program = s_selected_recipe_program;
            else s_native_request_recipe_program.version = 0;
            s_native_request_us = at_us;
            memcpy(s_native_request_shot_id, request_shot_id,
                   sizeof(s_native_request_shot_id));
            s_native_admission_us = 0;
            memset(&s_native_request_snapshot, 0,
                   sizeof(s_native_request_snapshot));
            s_native_request_snapshot.valid = 1U;
            s_native_request_snapshot.profile_kind = s_selected_recipe.profile_kind;
            s_native_request_snapshot.preinfusion_enabled =
                s_selected_recipe.preinfusion_enabled;
            s_native_request_snapshot.preinfusion_start_percent =
                s_selected_recipe.preinfusion_start_percent;
            s_native_request_snapshot.pump_strength_percent =
                s_selected_recipe.pump_strength_percent;
            s_native_request_snapshot.preinfusion_target_pressure_mbar =
                s_selected_recipe.preinfusion_target_pressure_mbar;
            s_native_request_snapshot.recipe_revision =
                s_selected_recipe.revision;
            s_native_request_snapshot.requested_us = at_us;
            s_native_request_snapshot.target_temperature_c =
                s_selected_recipe.target_temperature_c;
            if (s_native_request_recipe_program.version != 0)
                s_native_request_snapshot.profile_entry_temperature_c =
                    s_native_request_recipe_program.stages[0].temperature_c;
            s_native_request_snapshot.target_time_s =
                s_selected_recipe.target_time_s;
            s_native_request_snapshot.target_output_g =
                s_selected_recipe.target_output_g;
            s_native_request_snapshot.bloom_duration_s =
                s_selected_recipe.bloom_duration_s;
            s_native_request_snapshot.pressurized_bloom_duration_s =
                s_selected_recipe.pressurized_bloom_duration_s;
            s_native_request_snapshot.target_flow_g_s =
                isfinite(s_selected_recipe.target_output_g) &&
                isfinite(s_selected_recipe.target_time_s) &&
                s_selected_recipe.target_time_s > 0.0f ?
                    s_selected_recipe.target_output_g /
                        s_selected_recipe.target_time_s : 0.0f;
            memcpy(s_native_request_snapshot.shot_id, request_shot_id,
                   sizeof(s_native_request_snapshot.shot_id));
            memcpy(s_native_request_snapshot.recipe_id,
                   s_selected_recipe.id,
                   sizeof(s_native_request_snapshot.recipe_id));
            s_native_request_recipe_valid = true;
        } else if (kind == COFFEE_BREW_LIFECYCLE_ADMISSION) {
            if (!s_native_request_snapshot.valid || at_us < s_native_request_snapshot.requested_us) {
                portEXIT_CRITICAL(&s_lock);
                return false;
            }
            s_native_admission_us = at_us;
            s_native_request_snapshot.admission_us = at_us;
        } else if (kind == COFFEE_BREW_LIFECYCLE_START) {
            if (!s_native_request_snapshot.valid || at_us < s_native_request_snapshot.requested_us) {
                portEXIT_CRITICAL(&s_lock);
                return false;
            }
            s_native_request_snapshot.execution_start_us = at_us;
        } else if (kind == COFFEE_BREW_LIFECYCLE_PUMP_ON) {
            auto &trace = input.value.brew_lifecycle.pump_on;
            trace.stage = s_profile_decision.profile_stage;
            trace.pump = s_profile_decision.profile_pump;
            trace.target = s_profile_decision.profile_target;
            trace.water_ml = s_profile_decision.profile_water_ml;
            trace.reason = COFFEE_PROFILE_TRACE_PUMP_ON;
        }
        memcpy(input.value.brew_lifecycle.provisional_shot_id,
               s_native_request_snapshot.shot_id, sizeof(input.value.brew_lifecycle.provisional_shot_id));
        portEXIT_CRITICAL(&s_lock);
    }
    if (s_telemetry_queue == nullptr ||
        xQueueSend(s_telemetry_queue, &input, 0) != pdTRUE) {
        if (terminal && !track_terminal) return false;
        if (terminal) {
            portENTER_CRITICAL(&s_lock);
            if (s_pending_brew_terminal_state ==
                    kPendingBrewTerminalQueued &&
                s_pending_brew_terminal.kind == kind &&
                s_pending_brew_terminal.at_us == at_us &&
                s_pending_brew_terminal.terminal_status == terminal_status &&
                s_pending_brew_terminal.thermal_close_reason ==
                    thermal_close_reason)
                s_pending_brew_terminal_state = kPendingBrewTerminalDeferred;
            const bool retained =
                s_pending_brew_terminal_state ==
                    kPendingBrewTerminalDeferred &&
                s_pending_brew_terminal.kind == kind &&
                s_pending_brew_terminal.at_us == at_us &&
                s_pending_brew_terminal.terminal_status == terminal_status &&
                s_pending_brew_terminal.thermal_close_reason ==
                    thermal_close_reason;
            portEXIT_CRITICAL(&s_lock);
            return retained;
        }
        if (kind == COFFEE_BREW_LIFECYCLE_CANCEL) {
            portENTER_CRITICAL(&s_lock);
            const bool matches = s_native_request_snapshot.valid &&
                at_us >= s_native_request_snapshot.requested_us;
            if (matches) {
                s_native_request_recipe_valid = false;
                s_native_request_us = 0;
                s_native_admission_us = 0;
                memset(&s_native_request_snapshot, 0,
                       sizeof(s_native_request_snapshot));
                memset(s_native_request_shot_id, 0,
                       sizeof(s_native_request_shot_id));
            }
            portEXIT_CRITICAL(&s_lock);
        }
        portENTER_CRITICAL(&s_lock);
        if (s_native_request_snapshot.valid && (kind == COFFEE_BREW_LIFECYCLE_REQUEST ||
            kind == COFFEE_BREW_LIFECYCLE_ADMISSION || kind == COFFEE_BREW_LIFECYCLE_START))
            s_native_request_snapshot.recording_update_pending = 1U;
        if (s_shot_admission_dropped != UINT32_MAX) ++s_shot_admission_dropped;
        portEXIT_CRITICAL(&s_lock);
        coffee_data_plane_control_owner_wake();
        return true;
    }
    if (kind == COFFEE_BREW_LIFECYCLE_CANCEL) {
        portENTER_CRITICAL(&s_lock);
        if (s_native_request_snapshot.valid &&
            at_us >= s_native_request_snapshot.requested_us) {
            s_native_request_recipe_valid = false;
            s_native_request_us = 0;
            s_native_admission_us = 0;
            memset(&s_native_request_snapshot, 0,
                   sizeof(s_native_request_snapshot));
            memset(s_native_request_shot_id, 0,
                   sizeof(s_native_request_shot_id));
        }
        portEXIT_CRITICAL(&s_lock);
    }
    const uint32_t depth = uxQueueMessagesWaiting(s_telemetry_queue);
    portENTER_CRITICAL(&s_lock);
    if (depth > s_telemetry_high_water) s_telemetry_high_water = depth;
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
    bool clear_completed_fit_for_override = false;
    char shot_id[COFFEE_SHOT_ID_BYTES] = {};
    portENTER_CRITICAL(&s_lock);
    const bool executing = snapshot->native_request.valid &&
        snapshot->native_request.execution_start_us != 0U;
    if ((executing || snapshot->shot_live.phase == COFFEE_SHOT_LIVE_MACHINE) &&
        (!s_pump_strength.shot_active || (executing &&
         strcmp(s_pump_strength.shot_id, snapshot->native_request.shot_id) != 0))) {
        coffee_pump_strength_interface_preempt_for_shot(&s_pump_strength);
        if (executing) s_pump_auto_stop_handoff = {};
        if (executing && strcmp(s_native_request_snapshot.shot_id, snapshot->native_request.shot_id) == 0)
            owner->profile_program = s_native_request_recipe_program;
        else if (s_live_recipe_program.version != 0 && s_live_recipe_valid &&
            strcmp(snapshot->shot_live.shot_id, s_status.shot_live.shot_id) == 0)
            owner->profile_program = s_live_recipe_program;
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
            clear_completed_fit_for_override = true;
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
    if (clear_completed_fit_for_override) {
        memset(&owner->completed_fit_scratch, 0,
               sizeof(owner->completed_fit_scratch));
        clear_completed_fit_for_override = false;
    }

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
    if (result.learning_promoted && !owner->pending_completed_manual_override)
        owner->pending_learning_promoted = true;
    if (result.completed_manual_override) {
        owner->pending_completed_manual_override = true;
        owner->completed_fit_pending = true;
        owner->pending_learning_promoted = false;
    }
    if (result.completed_shot_id[0] != '\0') {
        const bool same_pending_identity = owner->completed_fit_pending &&
            owner->pending_completed_revision == result.completed_revision &&
            owner->pending_completed_model_revision == model_revision &&
            strcmp(owner->pending_completed_shot_id,
                   result.completed_shot_id) == 0;
        const bool pending_manual_override =
            result.completed_manual_override ||
            (same_pending_identity &&
             owner->pending_completed_manual_override);
        if (!same_pending_identity || pending_manual_override) {
            coffee_text_copy(owner->pending_completed_shot_id,
                sizeof(owner->pending_completed_shot_id),
                result.completed_shot_id);
            owner->pending_completed_revision = result.completed_revision;
            owner->pending_completed_model_revision = model_revision;
            owner->completed_fit_pending = true;
            owner->pending_completed_manual_override =
                pending_manual_override;
        }
    }
    /* A rejected close discarded the candidate's settings; reapply its prior
     * only when a later calculation closes that same shot. */
    if (owner->pending_learning_promoted &&
        !owner->pending_completed_manual_override &&
        !owner->candidate.shot_active &&
        owner->candidate.flow_revision == owner->pending_completed_revision &&
        owner->candidate.flow_shot_revision ==
            owner->pending_completed_revision &&
        result.completed_shot_id[0] != '\0' &&
        owner->pending_completed_revision == result.completed_revision &&
        strcmp(owner->pending_completed_shot_id,
               result.completed_shot_id) == 0 &&
        !coffee_pump_strength_flow_learning_promote(
            &owner->candidate, owner->pending_completed_shot_id,
            owner->pending_completed_revision,
            owner->pending_completed_revision, &owner->learning_prior)) {
        owner->pending_learning_promoted = false;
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
        s_native_request_snapshot.valid == snapshot->native_request.valid &&
        s_native_request_snapshot.requested_us == snapshot->native_request.requested_us;
    if (owner->completed_fit_pending && s_pump_strength.shot_active &&
        s_pump_strength.active_override &&
        strcmp(s_pump_strength.shot_id,
               owner->pending_completed_shot_id) == 0) {
        owner->pending_completed_manual_override = true;
        owner->pending_learning_promoted = false;
        clear_completed_fit_for_override = true;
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
            committed = true;
        }
        /* Wait ticks can accept observations while the original pump shot remains live. */
        const bool completed_shot_departed =
            owner->completed_fit_pending &&
            (!s_pump_strength.shot_active ||
             strcmp(s_pump_strength.shot_id,
                    owner->pending_completed_shot_id) != 0);
        if (owner->pending_learning_promoted &&
            !owner->pending_completed_manual_override &&
            completed_shot_departed &&
            owner->pending_completed_revision ==
                s_pump_strength.flow_revision &&
            owner->pending_completed_model_revision ==
                s_pump_flow_model_revision) {
            s_pump_flow_learning_state = owner->learning_prior;
            owner->pending_learning_promoted = false;
        }
        if (owner->completed_fit_pending && completed_shot_departed &&
            owner->pending_completed_revision == s_pump_strength.flow_revision &&
            owner->pending_completed_model_revision ==
                s_pump_flow_model_revision) {
            coffee_text_copy(s_pump_flow_learning_completed_shot_id,
                sizeof(s_pump_flow_learning_completed_shot_id),
                owner->pending_completed_shot_id);
            s_pump_flow_learning_completed_revision =
                owner->pending_completed_revision;
            s_pump_flow_completed_fit = owner->completed_fit_scratch;
            s_control_owner_wake_reasons |=
                COFFEE_CONTROL_OWNER_WAKE_FLOW_LEARNING;
            flow_learning_completed = true;
            owner->completed_fit_pending = false;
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
    if (clear_completed_fit_for_override)
        memset(&owner->completed_fit_scratch, 0,
               sizeof(owner->completed_fit_scratch));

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
    *request = s_native_request_snapshot;
    portEXIT_CRITICAL(&s_lock);
}

extern "C" bool coffee_data_plane_brew_runtime_snapshot(
    coffee_brew_runtime_snapshot_t *snapshot) {
    if (snapshot == nullptr) return false;
    memset(snapshot, 0, sizeof(*snapshot));
    portENTER_CRITICAL(&s_lock);
    s_brew_observations.copy_runtime_projection_locked(s_status, snapshot);
    snapshot->machine_powered_at_us = s_machine_powered_at_us;
    snapshot->selected_recipe_valid = s_selected_recipe.id[0] != '\0';
    snapshot->selected_recipe_target_temperature_c =
        s_selected_recipe.target_temperature_c;
    snapshot->temperature_learning.loaded =
        s_temperature_learning_status.loaded;
    snapshot->temperature_learning.pending =
        s_temperature_learning_status.pending;
    snapshot->temperature_learning.reset_pending =
        s_temperature_learning_status.reset_pending;
    snapshot->temperature_learning.revision =
        s_temperature_learning_status.revision;
    snapshot->temperature_learning.reset_epoch =
        s_temperature_learning_status.reset_epoch;
    snapshot->temperature_learning.thermal_model_available =
        s_temperature_learning_status.thermal_model_available;
    snapshot->temperature_learning.thermal_fit_reason =
        s_temperature_learning_status.thermal_fit_reason;
    snapshot->temperature_learning.thermal_fit_support_count =
        s_temperature_learning_status.thermal_fit_support_count;
    snapshot->temperature_learning.heater_gain_micro_c_s =
        s_temperature_learning_status.heater_gain_micro_c_s;
    snapshot->temperature_learning.heater_delay_ms =
        s_temperature_learning_status.heater_delay_ms;
    snapshot->temperature_learning.thermal_fit_rmse_milli_c =
        s_temperature_learning_status.thermal_fit_rmse_milli_c;
    snapshot->temperature_learning.thermal_fit_sample_count =
        s_temperature_learning_status.thermal_fit_sample_count;
    snapshot->temperature_learning.thermal_fit_delay_grid_index =
        s_temperature_learning_status.thermal_fit_delay_grid_index;
    snapshot->temperature_learning.thermal_fit_recipe_revision =
        s_temperature_learning_status.thermal_fit_recipe_revision;
    memcpy(snapshot->temperature_learning.thermal_fit_shot_id,
        s_temperature_learning_status.thermal_fit_shot_id,
        sizeof(snapshot->temperature_learning.thermal_fit_shot_id));
    memcpy(snapshot->temperature_learning.thermal_fit_recipe_id,
        s_temperature_learning_status.thermal_fit_recipe_id,
        sizeof(snapshot->temperature_learning.thermal_fit_recipe_id));
    memcpy(snapshot->temperature_learning.profile_key,
        s_temperature_learning_status.profile_key,
        sizeof(snapshot->temperature_learning.profile_key));
    memcpy(snapshot->temperature_learning.error,
        s_temperature_learning_status.error,
        sizeof(snapshot->temperature_learning.error));
    memcpy(snapshot->runtime_id, s_runtime_id,
           sizeof(snapshot->runtime_id) - 1U);
    snapshot->temperature_learning_reset_epoch =
        s_temperature_learning_reset_epoch;
    snapshot->preinfusion_enabled = s_live_recipe_valid ?
        s_live_recipe.preinfusion_enabled : 0U;
    snapshot->native_request = s_native_request_snapshot;
    snapshot->pump_decision.preinfusion.has_bloom_start_us =
        s_pump_strength.preinfusion.bloom_start_us != 0U;
    snapshot->pump_decision.preinfusion.has_bloom_end_us =
        s_pump_strength.preinfusion.bloom_end_us != 0U;
    snapshot->pump_decision.preinfusion.has_normal_brew_start_us =
        s_pump_strength.preinfusion.normal_brew_start_us != 0U;
    snapshot->pump_decision.preinfusion.failure_reason =
        s_pump_strength.preinfusion.failure_reason;
    snapshot->pump_decision.preinfusion.stop_request_failed =
        s_pump_strength.preinfusion.stop_request_failed;
    snapshot->pump_decision.preinfusion.bloom_start_us =
        s_pump_strength.preinfusion.bloom_start_us;
    snapshot->pump_decision.preinfusion.bloom_end_us =
        s_pump_strength.preinfusion.bloom_end_us;
    snapshot->pump_decision.preinfusion.normal_brew_start_us =
        s_pump_strength.preinfusion.normal_brew_start_us;
    snapshot->pump_decision.flow_ramp_complete =
        s_pump_strength.flow.ramp_complete;
    snapshot->pump_decision.flow_ramp_complete_us =
        s_pump_strength.flow.ramp_complete_us;
    if (s_live_recipe_valid && s_live_recipe.profile_kind == COFFEE_RECIPE_STAGES)
        snapshot->pump_decision = s_profile_decision;
    if (s_live_recipe_valid && !s_native_request_snapshot.valid) {
        snapshot->pump_recipe.valid = 1U;
        snapshot->pump_recipe.profile_kind = s_live_recipe.profile_kind;
        snapshot->pump_recipe.preinfusion_enabled =
            s_live_recipe.preinfusion_enabled;
        snapshot->pump_recipe.preinfusion_start_percent =
            s_live_recipe.preinfusion_start_percent;
        snapshot->pump_recipe.pump_strength_percent =
            s_live_recipe.pump_strength_percent;
        snapshot->pump_recipe.preinfusion_target_pressure_mbar =
            s_live_recipe.preinfusion_target_pressure_mbar;
        snapshot->pump_recipe.recipe_revision = s_live_recipe.revision;
        snapshot->pump_recipe.target_output_g =
            s_live_recipe.target_output_g;
        snapshot->pump_recipe.target_time_s = s_live_recipe.target_time_s;
        snapshot->pump_recipe.bloom_duration_s =
            s_live_recipe.bloom_duration_s;
        snapshot->pump_recipe.pressurized_bloom_duration_s =
            s_live_recipe.pressurized_bloom_duration_s;
        memcpy(snapshot->pump_recipe.recipe_id, s_live_recipe.id,
               sizeof(snapshot->pump_recipe.recipe_id));
        memcpy(snapshot->pump_recipe.shot_id, snapshot->shot_live.shot_id,
               sizeof(snapshot->pump_recipe.shot_id));
    } else if (s_native_request_snapshot.valid) {
        snapshot->pump_recipe.valid = 1U;
        snapshot->pump_recipe.profile_kind = s_native_request_snapshot.profile_kind;
        snapshot->pump_recipe.preinfusion_enabled =
            s_native_request_snapshot.preinfusion_enabled;
        snapshot->pump_recipe.preinfusion_start_percent =
            s_native_request_snapshot.preinfusion_start_percent;
        snapshot->pump_recipe.pump_strength_percent =
            s_native_request_snapshot.pump_strength_percent;
        snapshot->pump_recipe.preinfusion_target_pressure_mbar =
            s_native_request_snapshot.preinfusion_target_pressure_mbar;
        snapshot->pump_recipe.recipe_revision =
            s_native_request_snapshot.recipe_revision;
        snapshot->pump_recipe.target_output_g =
            s_native_request_snapshot.target_output_g;
        snapshot->pump_recipe.target_time_s =
            s_native_request_snapshot.target_time_s;
        snapshot->pump_recipe.bloom_duration_s =
            s_native_request_snapshot.bloom_duration_s;
        snapshot->pump_recipe.pressurized_bloom_duration_s =
            s_native_request_snapshot.pressurized_bloom_duration_s;
        memcpy(snapshot->pump_recipe.recipe_id,
               s_native_request_snapshot.recipe_id,
               sizeof(snapshot->pump_recipe.recipe_id));
        memcpy(snapshot->pump_recipe.shot_id,
               s_native_request_snapshot.shot_id,
               sizeof(snapshot->pump_recipe.shot_id));
    }
    if (snapshot->native_request.valid) {
        snapshot->native_request.flow_ramp_complete =
            s_pump_strength.flow.ramp_complete;
        snapshot->native_request.flow_ramp_complete_us =
            s_pump_strength.flow.ramp_complete_us;
        snapshot->native_request.output_so_far_g =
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
