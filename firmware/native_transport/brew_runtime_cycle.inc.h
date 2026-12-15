static void cycle(void *scratch) {
    if (!maintain_armed_session()) return;
    (void)retry_recorder_terminal();
    /* Single-task scratch; the reader clears and refreshes it on every read. */
    static coffee_brew_runtime_snapshot_t temperature_snapshot;
    if (!coffee_data_plane_brew_runtime_snapshot(&temperature_snapshot)) {
        if (s_armed)
            release_output("native_input_unavailable", BREW_PHASE_BLOCKED);
        return;
    }
    coffee_brew_input_t *input = &temperature_snapshot.input;
    /* The decoder snapshot may be cached; freshness must use current monotonic
     * time even when no telemetry packet has arrived since the previous pass. */
    input->now_us = (uint64_t)esp_timer_get_time();
    // The pump calculation also runs while heating is disarmed. Never resume
    // an interrupted profile from a cached shot or a new VM's configuration.
    if (s_reset_after_us) {
        if (!s_status.configured || !input->timer_known ||
            !coffee_brew_timer_is_idle(input->timer_state) ||
            temperature_snapshot.shot_live.phase == COFFEE_SHOT_LIVE_MACHINE ||
            input->last_gicar_rx_us <= s_reset_after_us ||
            input->last_lcc_rx_us <= s_reset_after_us ||
            !coffee_brew_rx_fresh(input, input->last_gicar_rx_us) ||
            !coffee_brew_rx_fresh(input, input->last_lcc_rx_us)) return;
        s_reset_after_us = 0;
    }
    const bool armed = s_armed;
    uint32_t epoch = s_arm_epoch;
    if (armed && !coffee_brew_epoch_current(epoch,
            __atomic_load_n(&s_epoch, __ATOMIC_ACQUIRE))) {
        stop_runtime("session_revoked", BREW_PHASE_DISARMED);
        return;
    }
    bool event_backlog = false;
    uint64_t event_brew_rise_us = 0;
    const char *event_reason = armed ? consume_machine_events(input, &event_backlog,
        &event_brew_rise_us) : NULL;
    uint64_t brew_rise_us = input->brew_rise_rx_us > event_brew_rise_us ?
        input->brew_rise_rx_us : event_brew_rise_us;
    if (brew_rise_us <= s_last_brew_rise_us) brew_rise_us = 0;
    if (brew_rise_us != 0 && (s_shot_active || s_thermal_model.loading_active))
        s_last_resolved_brew_press_us = brew_rise_us;
    const bool changing_mode = s_shot_active && (input->steam_mode || input->steam_button ||
        input->hot_water_button || input->timer_state == COFFEE_MACHINE_TIMER_CLEANING ||
        (event_reason != NULL && (strcmp(event_reason, "steam_button_event") == 0 ||
                                  strcmp(event_reason, "hot_water_button_event") == 0)));
    const bool held_after_gap = event_reason != NULL && strcmp(event_reason, "telemetry_gap") == 0 &&
        input->brew_button && coffee_brew_rx_fresh(input, input->brew_button_rx_us) &&
        input->brew_button_rx_us > s_shot_start_us;
    if (s_shot_active && !changing_mode && (brew_rise_us != 0 || held_after_gap)) {
        s_pending_shot_stop_reason = "manual_stop";
        s_pending_shot_stop_phase = BREW_PHASE_WAIT_START;
        if (brew_rise_us != 0) s_last_brew_rise_us = brew_rise_us;
    }
    if (!changing_mode && s_pending_shot_stop_reason != NULL) {
        if (request_shot_stop(s_pending_shot_stop_reason, s_pending_shot_stop_phase))
            s_idle_ready = coffee_brew_timer_is_idle(input->timer_state) ? 1U : 0U;
        return;
    }
    if (armed && brew_rise_us != 0) s_last_brew_rise_us = brew_rise_us;
    bool staged = temperature_snapshot.pump_recipe.profile_kind == COFFEE_RECIPE_STAGES;
    if (!changing_mode && staged && output_stop_step()) return;
    coffee_brew_pump_decision_status_t pump_decision = {0};
    if (!changing_mode && coffee_data_plane_brew_pump_decision_step(scratch,
            &temperature_snapshot, &pump_decision)) {
        temperature_snapshot.pump_decision = pump_decision;
        temperature_snapshot.shot_live.preinfusion =
            pump_decision.preinfusion;
        temperature_snapshot.native_request.flow_ramp_complete =
            pump_decision.flow_ramp_complete;
        temperature_snapshot.native_request.flow_ramp_complete_us =
            pump_decision.flow_ramp_complete_us;
    }
    if (!changing_mode && !staged && output_stop_step()) return;
    if (pump_decision.profile_active &&
        pump_decision.profile_temperature_c > 0.0f) {
        temperature_snapshot.native_request.target_temperature_c =
            pump_decision.profile_temperature_c;
    } else if (staged && !s_shot_active &&
        temperature_snapshot.native_request.profile_entry_temperature_c > 0.0f) {
        temperature_snapshot.native_request.target_temperature_c =
            temperature_snapshot.native_request.profile_entry_temperature_c;
    }
    if (pump_decision.profile_active && s_shot_active && s_output_claimed &&
        (pump_decision.profile_path_unavailable ||
         pump_decision.profile_exit == COFFEE_PROFILE_FINISH ||
         pump_decision.profile_exit == COFFEE_PROFILE_ABORT)) {
        const char *reason = pump_decision.profile_path_unavailable ?
            "profile_brew_path_unavailable" :
            pump_decision.profile_exit == COFFEE_PROFILE_FINISH ? "profile_finish" :
            "profile_abort";
        if (pump_decision.profile_path_unavailable)
            release_output(reason, BREW_PHASE_BLOCKED);
        else
            (void)request_shot_stop(reason, BREW_PHASE_WAIT_START);
        return;
    }
    const coffee_shot_live_summary_t *live = &temperature_snapshot.shot_live;
    const bool preinfusion_enabled =
        temperature_snapshot.native_request.valid ?
            temperature_snapshot.native_request.preinfusion_enabled != 0U :
            temperature_snapshot.preinfusion_enabled != 0U;
    const float bloom_duration_s = temperature_snapshot.native_request.valid ?
        temperature_snapshot.native_request.bloom_duration_s :
        s_thermal_model.preinfusion_bloom_s;
    const uint64_t bloom_end_us = thermal_bloom_end_us(live,
        bloom_duration_s);
    const bool staged_pump_off = staged && s_shot_active && (pump_decision.profile_active ?
        !pump_decision.profile_pump_on : s_bloom_active != 0);
    if (s_shot_active && s_output_claimed && pump_decision.profile_active &&
        (!s_path_on || s_bloom_active != (staged_pump_off ? 1U : 0U))) {
        const uint64_t start_us = (uint64_t)esp_timer_get_time();
        const bool accepted = coffee_uart_brew_output_program(s_arm_session,
            epoch, !staged_pump_off, true);
        record_bridge_call(start_us);
        if (!accepted) {
            release_output("profile_brew_path_unavailable", BREW_PHASE_BLOCKED);
            return;
        }
        s_path_on = 1;
    }
    const bool bloom_active = staged_pump_off || (preinfusion_enabled &&
        live->preinfusion.has_bloom_start_us &&
        live->preinfusion.bloom_start_us != 0 &&
        input->now_us >= live->preinfusion.bloom_start_us &&
        (bloom_end_us == 0 || input->now_us < bloom_end_us));
    if (s_bloom_active != (bloom_active ? 1U : 0U))
        s_thermal_model.projection_valid = 0;
    s_bloom_active = bloom_active ? 1U : 0U;
    thermal_model_update(&s_thermal_model, input, &temperature_snapshot,
        bloom_active);
    preheat_observe_power_epoch(input, &temperature_snapshot);
    status_write_begin();
    s_status.temperature_learning = temperature_snapshot.temperature_learning;
    s_status.active_heater_gain_micro_c_s =
        (uint32_t)(s_thermal_model.gain_c_s * 1000000.0f + 0.5f);
    s_status.active_heater_delay_ms = s_thermal_model.heater_delay_us / 1000U;
    s_status.active_model_source = s_thermal_model.params_learned ? 2U : 1U;
    s_status.loading_active = s_thermal_model.loading_active;
    s_status.horizon_latched = s_thermal_model.horizon_latched;
    s_status.latched_horizon_us = s_thermal_model.planned_end_us;
    status_write_end();
    status_write_begin();
    s_status.telemetry_gap_generation = input->telemetry_gap_generation;
    s_status.machine_event_sequence = input->machine_event_sequence;
    s_status.machine_event_lost = input->machine_event_lost;
    s_status.sensor_temperature_c = input->sensor_temperature_c;
    s_status.sensor_age_ms = input->sensor_rx_us != 0 &&
        input->now_us >= input->sensor_rx_us ?
        (uint32_t)((input->now_us - input->sensor_rx_us) / 1000ULL) : UINT32_MAX;
    status_write_end();
    if (!armed) return;
    if (input->machine_event_sequence == UINT32_MAX) {
        bool saturated_loss = input->machine_event_lost == UINT32_MAX ||
            (s_machine_event_lost_seen_valid &&
             input->machine_event_lost != s_machine_event_lost_seen);
        s_machine_event_lost_seen = input->machine_event_lost;
        s_machine_event_lost_seen_valid = true;
        if (saturated_loss) {
            release_output("telemetry_gap", BREW_PHASE_BLOCKED);
            s_idle_ready = 0;
            return;
        }
    } else {
        s_machine_event_lost_seen = input->machine_event_lost;
        s_machine_event_lost_seen_valid = true;
    }
    const bool steam_mode_active = input->steam_mode_known && input->steam_mode;
    if (s_shot_active && event_reason != NULL && strcmp(event_reason, "telemetry_gap") == 0) {
        s_gap_generation = input->telemetry_gap_generation;
        event_reason = NULL;
    }
    if (steam_mode_active && s_steam_enabled && event_reason != NULL &&
        (strcmp(event_reason, "steam_button_event") == 0 ||
         strcmp(event_reason, "hot_water_button_event") == 0)) {
        /* The mode event enters steam; a held water button is an allowed
         * steam action and is handled by the independent pump owner. */
        event_reason = NULL;
    }
    if (input->timer_state == COFFEE_MACHINE_TIMER_CLEANING) {
        preheat_warmup_cancel_epoch();
        const bool gap_changed = coffee_brew_telemetry_gap_changed(
            input, s_gap_generation);
        if ((event_reason != NULL &&
             strcmp(event_reason, "telemetry_gap") == 0) || gap_changed) {
            s_gap_generation = input->telemetry_gap_generation;
            release_output("cleaning_cycle", BREW_PHASE_WAIT_START);
            s_idle_ready = 0;
            return;
        }
        release_output("cleaning_cycle", BREW_PHASE_WAIT_START);
        if (s_button_intercept_claimed && !s_cleaning_handoff_done) {
            uint64_t bridge_start_us = (uint64_t)esp_timer_get_time();
            const bool handed_off = coffee_uart_brew_cleaning_handoff(
                s_arm_session, epoch);
            record_bridge_call(bridge_start_us);
            if (!handed_off) {
                set_reason("cleaning_handoff_failed", BREW_PHASE_BLOCKED);
                s_idle_ready = 0;
                return;
            }
            s_path_on = 0;
            s_cleaning_handoff_done = 1;
            publish_path_output(false);
        }
        s_idle_ready = 0;
        return;
    }
    // Idle mode comes from the qualified snapshot, including cleaning.
    if (event_reason != NULL && !s_shot_active &&
        !s_thermal_model.loading_active && !s_flush_active &&
        strcmp(event_reason, "hot_water_button_event") == 0)
        event_reason = NULL;
    if (event_reason != NULL) {
        if (strcmp(event_reason, "telemetry_gap") != 0)
            preheat_warmup_cancel_epoch();
        if (strcmp(event_reason, "telemetry_gap") == 0)
            s_gap_generation = input->telemetry_gap_generation;
        const bool steam_event = strcmp(event_reason, "steam_button_event") == 0;
        const bool mode_event = steam_event ||
            strcmp(event_reason, "hot_water_button_event") == 0;
        release_output(event_reason, mode_event ? BREW_PHASE_WAIT_START :
                                                  BREW_PHASE_BLOCKED);
        if (steam_event && s_button_intercept_claimed) {
            uint64_t bridge_start_us = (uint64_t)esp_timer_get_time();
            coffee_uart_brew_button_release(s_arm_session);
            record_bridge_call(bridge_start_us);
            s_button_intercept_claimed = 0;
            s_path_on = 0;
            s_last_button_renew_us = 0;
            publish_path_output(false);
        }
        s_idle_ready = 0;
        return;
    }
    if (s_flush_active) {
        const coffee_brew_input_safety_t safety = coffee_brew_input_safety(input);
        const bool flush_inputs_fresh = safety == COFFEE_BREW_INPUT_SAFE &&
            input->timer_known;
        if (!flush_inputs_fresh || !coffee_brew_timer_is_idle(input->timer_state) ||
            input->brew_gesture != COFFEE_BREW_GESTURE_FLUSH ||
            input->brew_rise_rx_us != s_last_resolved_brew_press_us) {
            release_output(flush_inputs_fresh ? "ready_flush_released" :
                (safety == COFFEE_BREW_INPUT_SAFE ? "timer_state_uncertain" :
                 coffee_brew_input_safety_name(safety)),
                flush_inputs_fresh ? BREW_PHASE_WAIT_START : BREW_PHASE_BLOCKED);
            s_idle_ready = flush_inputs_fresh &&
                coffee_brew_timer_is_idle(input->timer_state) ? 1U : 0U;
            return;
        }
        set_reason("ready_flush", BREW_PHASE_CONTROLLING);
        return;
    }
    if (event_backlog) {
        if (brew_rise_us > s_request_us && s_thermal_model.loading_active)
            release_output("brew_request_cancelled", BREW_PHASE_WAIT_START);
        set_reason("machine_event_backlog",
            s_claimed ? BREW_PHASE_CONTROLLING : BREW_PHASE_WAIT_PATH);
        return;
    }
    if (coffee_brew_telemetry_gap_changed(input, s_gap_generation)) {
        s_gap_generation = input->telemetry_gap_generation;
        if (!s_shot_active) {
            release_output("telemetry_gap", BREW_PHASE_BLOCKED);
            s_idle_ready = 0;
            return;
        }
    }
    if (steam_mode_active) {
        preheat_warmup_cancel_epoch();
        if (s_thermal_model.loading_active ||
            s_shot_active || s_output_claimed)
            release_output("steam_mode", BREW_PHASE_WAIT_START);
        if (s_button_intercept_claimed) {
            uint64_t bridge_start_us = (uint64_t)esp_timer_get_time();
            coffee_uart_brew_button_release(s_arm_session);
            record_bridge_call(bridge_start_us);
            s_button_intercept_claimed = 0;
            s_path_on = 0;
            s_last_button_renew_us = 0;
            publish_path_output(false);
        }
        s_shot_active = 0;
        if (!s_steam_enabled) {
            release_output("steam_override_disabled", BREW_PHASE_BLOCKED);
            s_idle_ready = 0;
            return;
        }
        (void)run_steam_temperature_control(input, epoch);
        return;
    }
    const coffee_brew_input_safety_t inputs = coffee_brew_input_safety(input);
    const bool temperature_fresh = inputs != COFFEE_BREW_INPUT_SENSOR_STALE;
    if ((inputs != COFFEE_BREW_INPUT_SAFE && temperature_fresh) ||
        !input->timer_known) {
        release_output(!input->timer_known ? "timer_state_uncertain" :
            coffee_brew_input_safety_name(inputs), BREW_PHASE_BLOCKED);
        s_idle_ready = 0;
        return;
    }
    s_idle_ready = coffee_brew_timer_is_idle(input->timer_state) ? 1U : 0U;
    if (!s_button_intercept_claimed && s_idle_ready) {
        uint64_t bridge_start_us = (uint64_t)esp_timer_get_time();
        bool claimed = coffee_uart_brew_button_claim(s_arm_session, epoch);
        record_bridge_call(bridge_start_us);
        if (!claimed) {
            stop_runtime("brew_button_claim_failed", BREW_PHASE_BLOCKED);
            return;
        }
        s_button_intercept_claimed = 1;
        s_last_button_renew_us = input->now_us;
    }
    if (s_idle_ready && s_button_intercept_claimed &&
        s_cleaning_handoff_done) {
        uint64_t bridge_start_us = (uint64_t)esp_timer_get_time();
        bool programmed = coffee_uart_brew_button_suppress(
            s_arm_session, epoch);
        record_bridge_call(bridge_start_us);
        if (!programmed) {
            stop_runtime("brew_button_suppress_failed", BREW_PHASE_BLOCKED);
            return;
        }
        s_cleaning_handoff_done = 0;
    }
    if (input->timer_state == COFFEE_MACHINE_TIMER_SHOT && !s_shot_active) {
        preheat_warmup_cancel_epoch();
        if (s_status.control_mode == 3U)
            release_heater_output_only("preheat_stock_extraction");
        s_idle_ready = 0;
        set_reason("waiting_for_stock_extraction_to_end", BREW_PHASE_WAIT_START);
        return;
    }
    if (brew_rise_us != 0 && s_thermal_model.loading_active) {
        release_output("brew_request_cancelled", BREW_PHASE_WAIT_START);
        return;
    }
    const bool tap = input->brew_gesture == COFFEE_BREW_GESTURE_TAP;
    const bool flush = input->brew_gesture == COFFEE_BREW_GESTURE_FLUSH;
    if (s_idle_ready && s_button_intercept_claimed && !s_shot_active &&
        !s_thermal_model.loading_active && (tap || flush) &&
        input->brew_rise_rx_us > s_last_resolved_brew_press_us &&
        coffee_brew_rx_fresh(input, input->brew_gesture_rx_us)) {
        s_last_resolved_brew_press_us = input->brew_rise_rx_us;
        preheat_warmup_cancel_epoch();
        if (s_status.control_mode == 3U)
            release_heater_output_only(flush ? "ready_flush" : "thermal_loading");
        if (!s_output_claimed) {
            const uint64_t bridge_start_us = (uint64_t)esp_timer_get_time();
            const bool claimed = coffee_uart_brew_output_claim(s_arm_session, epoch);
            record_bridge_call(bridge_start_us);
            if (!claimed) {
                release_output(flush ? "ready_flush_output_claim_failed" :
                    "brew_output_claim_failed", BREW_PHASE_BLOCKED);
                return;
            }
            s_output_claimed = 1;
            s_path_on = 0;
            s_last_output_renew_us = input->now_us;
            publish_path_output(false);
        }
        if (flush) {
            if (!coffee_data_plane_brew_flush_override(true)) {
                release_output("ready_flush_pump_target_failed",
                               BREW_PHASE_BLOCKED);
                return;
            }
            s_flush_active = 1;
            uint64_t bridge_start_us = (uint64_t)esp_timer_get_time();
            const bool path_started = coffee_uart_brew_output_program(
                s_arm_session, epoch, true, true);
            record_bridge_call(bridge_start_us);
            if (!path_started) {
                release_output("ready_flush_path_failed", BREW_PHASE_BLOCKED);
                return;
            }
            s_path_on = 1;
            s_idle_ready = 0;
            publish_path_output(false);
            set_reason("ready_flush", BREW_PHASE_CONTROLLING);
            return;
        }

        if (!coffee_data_plane_brew_lifecycle(
                COFFEE_BREW_LIFECYCLE_REQUEST, input->brew_rise_rx_us, 0U,
                COFFEE_SHOT_THERMAL_CLOSE_NONE, NULL)) {
            release_output("recipe_request_unavailable", BREW_PHASE_BLOCKED);
            return;
        }
        s_request_us = input->brew_rise_rx_us;
        if (!coffee_data_plane_brew_lifecycle(
                COFFEE_BREW_LIFECYCLE_ADMISSION, input->now_us, 0U,
                COFFEE_SHOT_THERMAL_CLOSE_NONE, NULL)) {
            release_output("recipe_request_unavailable", BREW_PHASE_BLOCKED);
            return;
        }
        coffee_brew_request_snapshot_t *request = &temperature_snapshot.native_request;
        coffee_data_plane_brew_request_snapshot(request);
        staged = request->profile_kind == COFFEE_RECIPE_STAGES;
        if (staged && request->profile_entry_temperature_c > 0.0f)
            request->target_temperature_c = request->profile_entry_temperature_c;
        thermal_model_request(&s_thermal_model, request,
            &temperature_snapshot.temperature_learning, s_config.e_c,
            s_config.flow_ml_s, false);
        s_thermal_model.loading_active = 1;
    }
    if (s_thermal_model.loading_active) {
        if (!s_thermal_model.request_active ||
            s_thermal_model.request_us != s_request_us) {
            set_reason("thermal_loading", BREW_PHASE_WAIT_PATH);
            return;
        }
        const float projected = thermal_project_at_heater_delay(
            &s_thermal_model, input->now_us,
            live->preinfusion.bloom_start_us,
            bloom_end_us);
        const bool thermal_ready = !s_brew_enabled ||
            (temperature_fresh && isfinite(projected) &&
             projected >= s_thermal_model.target_raw_c);
        // Publish the gate's existing projection. Keep the first fresh sample
        // for this request even when the display joins partway through loading.
        status_write_begin();
        if (s_status.loading.requested_us != s_request_us) {
            s_status.loading.requested_us = s_request_us;
            s_status.loading.initial_c = NAN;
        }
        s_status.loading.target_c = s_thermal_model.target_raw_c - s_config.e_c;
        s_status.loading.projected_c = temperature_fresh ? projected - s_config.e_c : NAN;
        if (!isfinite(s_status.loading.initial_c))
            s_status.loading.initial_c = s_status.loading.projected_c;
        status_write_end();
        if (!thermal_ready) {
            set_reason("thermal_loading", BREW_PHASE_WAIT_PATH);
        } else {
            s_thermal_model.loading_active = 0;
            s_shot_active = 1;
            s_shot_start_us = input->now_us;
            s_first_pump_on_us = 0;
            s_idle_ready = 0;
            if (staged) {
                s_recorder_started = coffee_data_plane_brew_lifecycle(
                    COFFEE_BREW_LIFECYCLE_START, s_shot_start_us, 0U,
                    COFFEE_SHOT_THERMAL_CLOSE_NONE, NULL);
                set_reason("profile_start", BREW_PHASE_CONTROLLING);
                return;
            }
            const uint64_t bridge_start_us =
                (uint64_t)esp_timer_get_time();
            const bool path_started = coffee_uart_brew_output_program(
                s_arm_session, epoch, true, true);
            record_bridge_call(bridge_start_us);
            if (!path_started) {
                (void)coffee_data_plane_brew_lifecycle(
                    COFFEE_BREW_LIFECYCLE_CANCEL, input->now_us, 0U,
                    COFFEE_SHOT_THERMAL_CLOSE_NONE, NULL);
                stop_runtime("brew_path_program_failed", BREW_PHASE_BLOCKED);
                return;
            }
            s_path_on = 1;
            publish_path_output(false);
        }
    }
    if (!s_shot_active && !s_thermal_model.loading_active) {
        if (temperature_fresh && s_idle_ready && s_preheat_enabled &&
            preheat_timer_allowed(input->timer_state)) {
            (void)run_preheat_temperature_control(input,
                &temperature_snapshot, epoch);
            return;
        }
        if (s_status.control_mode == 3U)
            release_heater_output_only("preheat_idle_exit");
        set_reason(temperature_fresh ? "waiting_for_start" : "stale_temperature", BREW_PHASE_WAIT_START);
        return;
    }
    /* Keep the existing safety/learning path keyed to the logical native
     * request, never to an LCC-generated brew-button timer transition. */
    if (s_shot_active) {
        input->timer_state = COFFEE_MACHINE_TIMER_SHOT;
        input->timer_known = 1U;
    }
    if (input->timer_state != COFFEE_MACHINE_TIMER_SHOT &&
        !s_thermal_model.loading_active) {
        if (s_claimed || s_shot_active) {
            release_output("extraction_stopped", BREW_PHASE_WAIT_START);
        }
        s_idle_ready = coffee_brew_timer_is_idle(input->timer_state) ? 1U : 0U;
        if (s_idle_ready) {
            set_reason("waiting_for_start", BREW_PHASE_WAIT_START);
        }
        return;
    }
    bool path_active = coffee_brew_path_active(input, s_shot_start_us);
    if (path_active && !s_first_pump_on_us && s_shot_active) {
        uint64_t actual_start_us = input->pump_rx_us > input->valve_rx_us ?
            input->pump_rx_us : input->valve_rx_us;
        s_first_pump_on_us = actual_start_us;
        if (staged) {
            (void)coffee_data_plane_brew_lifecycle(COFFEE_BREW_LIFECYCLE_PUMP_ON,
                actual_start_us, 0U, COFFEE_SHOT_THERMAL_CLOSE_NONE, NULL);
        } else {
            s_recorder_started = coffee_data_plane_brew_lifecycle(COFFEE_BREW_LIFECYCLE_START,
                actual_start_us, 0U, COFFEE_SHOT_THERMAL_CLOSE_NONE, NULL);
        }
    }
    if (s_shot_active &&
        temperature_snapshot.preinfusion_failure_reason != 0U &&
        temperature_snapshot.preinfusion_generation != 0U &&
        strcmp(temperature_snapshot.native_request.valid ?
               temperature_snapshot.native_request.shot_id : live->shot_id,
               temperature_snapshot.preinfusion_shot_id) == 0) {
        (void)request_shot_stop("preinfusion_failure", BREW_PHASE_BLOCKED);
        s_idle_ready = 0;
        return;
    }
    publish_path_output(bloom_active);
    if (!temperature_fresh && s_brew_enabled) {
        if (s_claimed) release_heater_output_only("stale_temperature");
        else set_reason("stale_temperature", s_shot_active ?
            BREW_PHASE_CONTROLLING : BREW_PHASE_WAIT_PATH);
        return;
    }
    if (!s_brew_enabled) {
        if (!path_active && !staged_pump_off) {
            set_reason("waiting_for_native_brew_path", BREW_PHASE_WAIT_PATH);
            return;
        }
        status_write_begin();
        s_status.engaged = 1;
        s_status.phase = BREW_PHASE_CONTROLLING;
        s_status.control_mode = 0;
        coffee_text_copy(s_status.reason, sizeof(s_status.reason),
                         "native_brewing_temperature_override_off");
        status_write_end();
        return;
    }
    coffee_brew_pid_config_t effective_config = s_config;
    if (!s_claimed && !path_active && !staged_pump_off && !s_thermal_model.loading_active) {
        set_reason("waiting_for_pump_and_valve", BREW_PHASE_WAIT_PATH);
        return;
    }
    if (!s_claimed) {
        set_reason("claim_pending", BREW_PHASE_CLAIM_PENDING);
        if (!coffee_brew_epoch_current(epoch,
                __atomic_load_n(&s_epoch, __ATOMIC_ACQUIRE))) {
            stop_runtime("session_revoked", BREW_PHASE_DISARMED);
            return;
        }
        uint64_t bridge_start_us = (uint64_t)esp_timer_get_time();
        bool claimed = coffee_uart_brew_claim(
            s_arm_session, COFFEE_BREW_OWNER_ID, epoch);
        record_bridge_call(bridge_start_us);
        if (!claimed) {
            heater_output_failed("heater_claim_failed", epoch);
            return;
        }
        s_claimed = 1;
        s_window_start_us = input->now_us;
        s_last_renew_us = input->now_us;
    }
    if (!coffee_brew_epoch_current(epoch,
            __atomic_load_n(&s_epoch, __ATOMIC_ACQUIRE))) {
        stop_runtime("session_revoked", BREW_PHASE_DISARMED);
        return;
    }
    if (input->sensor_rx_us == s_last_control_sample_rx_us) {
        coffee_brew_pid_output_t scheduled_output = {0};
        scheduled_output.pid_demand = s_last_pid_demand;
        scheduled_output.feedforward_demand = coffee_thermal_feedforward(
            &s_thermal_model, input->now_us,
            live->preinfusion.bloom_start_us, bloom_end_us);
        scheduled_output.total_demand = thermal_clamp(
            THERMAL_IDLE_DUTY + scheduled_output.pid_demand +
                scheduled_output.feedforward_demand, 0.0f, 1.0f);
        scheduled_output.estimated_flow_ml_s = 0.0f;
        update_demand(&scheduled_output);
        const uint32_t on_us = duty_on_duration_us(
            scheduled_output.total_demand);
        if (!s_have_heater_program || on_us != s_last_heater_on_us) {
            uint64_t bridge_start_us = (uint64_t)esp_timer_get_time();
            bool programmed = coffee_uart_brew_program(
                s_arm_session, COFFEE_BREW_OWNER_ID, epoch,
                s_window_start_us, (uint32_t)BREW_WINDOW_US, on_us);
            record_bridge_call(bridge_start_us);
            if (!programmed) {
                heater_output_failed("heater_program_failed", epoch);
                return;
            }
            s_last_heater_on_us = on_us;
            s_have_heater_program = true;
        }
        s_thermal_model.previous_total_demand = THERMAL_IDLE_DUTY +
            scheduled_output.pid_demand + scheduled_output.feedforward_demand;
        s_thermal_model.previous_applied_duty =
            (float)s_last_heater_on_us / (float)BREW_WINDOW_US;
        s_thermal_model.previous_applied_valid = s_have_heater_program;
        (void)renew_heater_owner_if_due(input->now_us, epoch);
        return;
    }
    if (s_last_control_sample_rx_us != 0 &&
        input->sensor_rx_us < s_last_control_sample_rx_us) {
        (void)renew_heater_owner_if_due(input->now_us, epoch);
        return;
    }
    if (s_last_control_sample_rx_us != 0 &&
        input->sensor_rx_us - s_last_control_sample_rx_us >
            BREW_CONTROL_MAX_GAP_US) {
        coffee_brew_pid_reset(&s_pid);
        s_last_pid_demand = 0.0f;
    }
    coffee_brew_pid_input_t pid_input = {0};
    pid_input.sample_rx_us = input->sensor_rx_us;
    const float predicted_temperature = thermal_project_at_heater_delay(
        &s_thermal_model, input->now_us,
        live->preinfusion.bloom_start_us, bloom_end_us);
    pid_input.sensor_temperature_c = isfinite(predicted_temperature) ?
        predicted_temperature : input->sensor_temperature_c;
    if (s_thermal_model.request_active &&
        isfinite(s_thermal_model.target_raw_c) && (staged || s_config.e_c != 0.0f))
        effective_config.target_temperature_c =
            s_thermal_model.target_raw_c - s_config.e_c;
    pid_input.external_feedforward_demand =
        coffee_thermal_feedforward(&s_thermal_model, input->now_us,
            live->preinfusion.bloom_start_us, bloom_end_us);
    pid_input.idle_duty = THERMAL_IDLE_DUTY;
    pid_input.previous_total_demand =
        s_thermal_model.previous_total_demand;
    pid_input.previous_applied_duty = s_have_heater_program ?
        (float)s_last_heater_on_us / (float)BREW_WINDOW_US : 0.0f;
    pid_input.previous_applied_valid = s_have_heater_program ? 1U : 0U;
    pid_input.extraction_active = path_active ? 1U : 0U;
    coffee_brew_pid_output_t output = {0};
    uint64_t step_start = esp_timer_get_time();
    bool success = coffee_brew_pid_step(&s_pid, &effective_config,
        &pid_input, &output) == 0;
    uint64_t step_end = esp_timer_get_time();
    uint64_t duration = step_end >= step_start ? step_end - step_start : 0;
    if (success) s_last_pid_demand = output.pid_demand;
    s_last_control_sample_rx_us = input->sensor_rx_us;
    status_write_begin();
    s_status.last_step_us = duration;
    if (duration > s_status.max_step_us) s_status.max_step_us = duration;
    s_status.steps++;
    if (duration > 100000ULL) s_status.step_overruns++;
    if (s_previous_step_end_us != 0 && step_end >= s_previous_step_end_us) {
        uint64_t interval = step_end - s_previous_step_end_us;
        if (s_interval_count == 0) s_interval_total_us = interval;
        else if (s_interval_count != UINT32_MAX) {
            uint64_t average = s_interval_total_us;
            uint64_t divisor = (uint64_t)s_interval_count + 1U;
            if (interval >= average)
                s_interval_total_us += (interval - average) / divisor;
            else
                s_interval_total_us -= (average - interval) / divisor;
        }
        s_status.average_interval_us = s_interval_total_us;
        if (s_interval_count != UINT32_MAX) s_interval_count++;
    }
    s_previous_step_end_us = step_end;
    s_status.step_interval_count = s_interval_count;
    status_write_end();
    if (!coffee_brew_epoch_current(epoch,
            __atomic_load_n(&s_epoch, __ATOMIC_ACQUIRE))) {
        stop_runtime("session_revoked", BREW_PHASE_DISARMED);
        return;
    }
    if (!success || !isfinite(output.pid_demand) ||
        !isfinite(output.feedforward_demand) || !isfinite(output.total_demand) ||
        !isfinite(output.estimated_flow_ml_s) || output.total_demand < 0.0f ||
        output.total_demand > 1.0f) {
        reset_brew_demand();
        if (!s_have_heater_program || s_last_heater_on_us != 0U) {
            uint64_t bridge_start_us = (uint64_t)esp_timer_get_time();
            bool programmed = coffee_uart_brew_program(
                s_arm_session, COFFEE_BREW_OWNER_ID, epoch, s_window_start_us,
                (uint32_t)BREW_WINDOW_US, 0U);
            record_bridge_call(bridge_start_us);
            if (!programmed) {
                heater_output_failed("heater_program_failed", epoch);
                return;
            }
            s_last_heater_on_us = 0U;
            s_have_heater_program = true;
        }
        s_thermal_model.previous_total_demand = THERMAL_IDLE_DUTY;
        s_thermal_model.previous_applied_duty = 0.0f;
        s_thermal_model.previous_applied_valid = 1U;
        status_write_begin();
        s_status.armed = s_armed;
        s_status.engaged = s_claimed;
        s_status.control_mode = 1U;
        s_status.steam_pid_demand = 0.0f;
        status_write_end();
        set_reason("algorithm_step_recovered",
            s_thermal_model.loading_active ? BREW_PHASE_WAIT_PATH :
                BREW_PHASE_CONTROLLING);
        if (!renew_heater_owner_if_due(input->now_us, epoch)) return;
        return;
    }
    update_demand(&output);
    if (!coffee_brew_epoch_current(epoch,
            __atomic_load_n(&s_epoch, __ATOMIC_ACQUIRE))) {
        stop_runtime("session_revoked", BREW_PHASE_DISARMED);
        return;
    }
    uint32_t on_us = duty_on_duration_us(output.total_demand);
    if (!s_have_heater_program || on_us != s_last_heater_on_us) {
        uint64_t bridge_start_us = (uint64_t)esp_timer_get_time();
        bool programmed = coffee_uart_brew_program(
            s_arm_session, COFFEE_BREW_OWNER_ID, epoch, s_window_start_us,
            (uint32_t)BREW_WINDOW_US, on_us);
        record_bridge_call(bridge_start_us);
        if (!programmed) {
            heater_output_failed("heater_program_failed", epoch);
            return;
        }
        s_last_heater_on_us = on_us;
        s_have_heater_program = true;
    }
    s_thermal_model.previous_total_demand = THERMAL_IDLE_DUTY +
        output.pid_demand + output.feedforward_demand;
    s_thermal_model.previous_applied_duty =
        (float)s_last_heater_on_us / (float)BREW_WINDOW_US;
    s_thermal_model.previous_applied_valid = s_have_heater_program;
    if (!renew_heater_owner_if_due(input->now_us, epoch)) return;
    status_write_begin();
    s_status.armed = s_armed;
    s_status.engaged = 1;
    s_status.phase = BREW_PHASE_CONTROLLING;
    s_status.control_mode = 1U;
    s_status.steam_pid_demand = 0.0f;
    coffee_text_copy(s_status.reason, sizeof(s_status.reason), "controlling");
    status_write_end();
}
