static bool run_steam_temperature_control(const coffee_brew_input_t *input,
                                         uint32_t epoch) {
    if (input == NULL || !coffee_brew_steam_input_safe(input)) {
        release_output("steam_input_unsafe", BREW_PHASE_BLOCKED);
        s_idle_ready = 0;
        return false;
    }
    if (s_status.control_mode != 2U) {
        if (s_claimed || s_shot_active)
            release_output("steam_mode", BREW_PHASE_WAIT_START);
        coffee_steam_pid_reset(&s_steam_pid);
        s_last_control_sample_rx_us = 0;
        s_window_start_us = input->now_us;
    }
    if (!s_claimed) {
        set_reason("steam_claim_pending", BREW_PHASE_CLAIM_PENDING);
        if (!coffee_brew_epoch_current(epoch,
                __atomic_load_n(&s_epoch, __ATOMIC_ACQUIRE))) {
            stop_runtime("session_revoked", BREW_PHASE_DISARMED, false);
            return false;
        }
        uint64_t bridge_start_us = (uint64_t)esp_timer_get_time();
        bool claimed = coffee_uart_brew_claim(
            s_arm_session, COFFEE_BREW_OWNER_ID, epoch);
        record_bridge_call(bridge_start_us);
        if (!claimed) {
            heater_output_failed("heater_claim_failed", epoch);
            return false;
        }
        s_claimed = 1;
        s_window_start_us = input->now_us;
        s_last_renew_us = input->now_us;
    }
    if (!coffee_brew_epoch_current(epoch,
            __atomic_load_n(&s_epoch, __ATOMIC_ACQUIRE))) {
        stop_runtime("session_revoked", BREW_PHASE_DISARMED, false);
        return false;
    }
    if (input->sensor_rx_us == s_last_control_sample_rx_us)
        return renew_heater_owner_if_due(input->now_us, epoch);
    if (s_last_control_sample_rx_us != 0 &&
        input->sensor_rx_us < s_last_control_sample_rx_us)
        return renew_heater_owner_if_due(input->now_us, epoch);
    if (s_last_control_sample_rx_us != 0 &&
        input->sensor_rx_us - s_last_control_sample_rx_us >
            BREW_CONTROL_MAX_GAP_US)
        coffee_steam_pid_reset(&s_steam_pid);
    const uint64_t step_start = (uint64_t)esp_timer_get_time();
    float demand = 0.0f;
    int result = coffee_steam_pid_step(&s_steam_pid, &s_steam_config,
        input->sensor_rx_us, input->sensor_temperature_c, &demand);
    const uint64_t step_end = (uint64_t)esp_timer_get_time();
    const uint64_t duration = step_end >= step_start ? step_end - step_start : 0;
    s_last_control_sample_rx_us = input->sensor_rx_us;
    status_write_begin();
    s_status.last_step_us = duration;
    if (duration > s_status.max_step_us) s_status.max_step_us = duration;
    s_status.steps++;
    if (duration > 100000ULL) s_status.step_overruns++;
    status_write_end();
    if (result != 0 || !isfinite(demand) || demand < 0.0f || demand > 1.0f) {
        coffee_steam_pid_reset(&s_steam_pid);
        coffee_brew_algorithm_output_t safe_output = {0};
        update_demand(&safe_output);
        if (!s_have_heater_program ||
            s_last_heater_on_us != 0U) {
            uint64_t bridge_start_us = (uint64_t)esp_timer_get_time();
            bool programmed = coffee_uart_brew_program(
                s_arm_session, COFFEE_BREW_OWNER_ID, epoch,
                s_window_start_us, (uint32_t)BREW_WINDOW_US, 0U);
            record_bridge_call(bridge_start_us);
            if (!programmed) {
                heater_output_failed("heater_program_failed", epoch);
                return false;
            }
        }
        s_have_heater_program = true;
        s_last_heater_on_us = 0U;
        s_thermal_model.previous_total_demand = THERMAL_IDLE_DUTY;
        s_thermal_model.previous_applied_duty = 0.0f;
        s_thermal_model.previous_applied_valid = 1U;
        status_write_begin();
        s_status.armed = s_armed;
        s_status.engaged = s_claimed;
        s_status.control_mode = 2U;
        s_status.steam_pid_demand = 0.0f;
        status_write_end();
        set_reason("steam_pid_recovered", BREW_PHASE_CONTROLLING);
        return renew_heater_owner_if_due(input->now_us, epoch);
    }
    coffee_brew_algorithm_output_t output = {0};
    output.pid_demand = demand;
    output.total_demand = demand;
    update_demand(&output);
    const uint32_t on_us = duty_on_duration_us(demand);
    if (!s_have_heater_program || on_us != s_last_heater_on_us) {
        uint64_t bridge_start_us = (uint64_t)esp_timer_get_time();
        bool programmed = coffee_uart_brew_program(
            s_arm_session, COFFEE_BREW_OWNER_ID, epoch, s_window_start_us,
            (uint32_t)BREW_WINDOW_US, on_us);
        record_bridge_call(bridge_start_us);
        if (!programmed) {
            heater_output_failed("heater_program_failed", epoch);
            return false;
        }
        s_last_heater_on_us = on_us;
        s_have_heater_program = true;
    }
    if (!renew_heater_owner_if_due(input->now_us, epoch)) return false;
    status_write_begin();
    s_status.armed = s_armed;
    s_status.engaged = 1;
    s_status.phase = BREW_PHASE_CONTROLLING;
    s_status.control_mode = 2U;
    s_status.steam_pid_demand = demand;
    coffee_text_copy(s_status.reason, sizeof(s_status.reason), "steam_controlling");
    status_write_end();
    return true;
}

/* Keep control locals out of the module-loader call chain. */
static bool output_stop_step(void) {
    if (s_status.output_stop_state != 1) return false;
    static coffee_stop_input_snapshot_t snapshot;
    coffee_ble_output_stop_snapshot_t scale;
    uint64_t now = 0;
    /* Preserve the Python policy's fresh reread at the stop boundary. */
    for (unsigned pass = 0; !s_output_stop.threshold_reached && pass < 2; ++pass) {
        if (!s_shot_active ||
            !coffee_data_plane_stop_input_snapshot(s_output_stop.run_generation,
                &snapshot) || !coffee_ble_output_stop_snapshot(&scale))
            return false;
        now = (uint64_t)esp_timer_get_time();
        if ((snapshot.ready && snapshot.lifecycle_epoch != s_output_stop.lifecycle_epoch) ||
            (scale.selected && (scale.address_type != s_output_stop.scale.address_type ||
             memcmp(scale.address, s_output_stop.scale.address, 6) != 0))) {
            status_write_begin();
            s_status.output_stop_state = 4;
            status_write_end();
            coffee_data_plane_control_owner_wake();
            return false;
        }
        bool valid = snapshot.ready &&
            snapshot.lifecycle_epoch == s_output_stop.lifecycle_epoch &&
            strcmp(snapshot.shot_live.shot_id, s_status.output_stop_shot_id) == 0 &&
            snapshot.shot_live.phase == COFFEE_SHOT_LIVE_MACHINE;
        coffee_brew_input_t *input = &snapshot.brew_input;
        input->now_us = now;
        valid = valid && input->gicar_known && input->lcc_known &&
            input->timer_known && input->timer_state == COFFEE_MACHINE_TIMER_SHOT &&
            coffee_brew_rx_fresh(input, input->last_gicar_rx_us) &&
            coffee_brew_rx_fresh(input, input->last_lcc_rx_us) &&
            coffee_brew_rx_fresh(input, input->brew_button_rx_us) &&
            !input->brew_button &&
            scale.selected && scale.connected && scale.sample_valid &&
            scale.sample_received_us != 0 && scale.sample_received_us <= now &&
            now - scale.sample_received_us <= COFFEE_BREW_MAX_INPUT_AGE_US &&
            scale.address_type == s_output_stop.scale.address_type &&
            memcmp(scale.address, s_output_stop.scale.address, 6) == 0;
        const bool consumed_matches = valid && snapshot.scale_sample_valid &&
            snapshot.scale_generation == scale.sample_generation &&
            snapshot.scale_address_type == scale.address_type &&
            memcmp(snapshot.scale_address, scale.address, 6) == 0 &&
            snapshot.scale_received_us != 0 && snapshot.scale_received_us <= now &&
            now - snapshot.scale_received_us <= COFFEE_BREW_MAX_INPUT_AGE_US;
        coffee_brew_output_stop_decision_t decision;
        coffee_brew_output_stop_calculate(snapshot.target_valid,
            snapshot.target_output_g, snapshot.shot_live.has_last_weight_delta,
            snapshot.shot_live.last_weight_delta_cg, snapshot.shot_reported_flow_cg_s,
            consumed_matches, s_output_stop.runout_cg, s_output_stop.delay_ms,
            s_output_stop.learned_correction_cg, &decision);
        valid = valid && decision.target_valid &&
            decision.target_cg == s_output_stop.target_cg &&
            (!snapshot.shot_live.has_last_weight_delta || consumed_matches);
        if (!valid) return false;
        const bool output_changed =
            s_status.output_stop_output_cg != decision.output_cg ||
            s_status.output_stop_predicted_mcg !=
                (decision.prediction_valid ? decision.predicted_mcg : -1) ||
            s_status.output_stop_flow_cg_s != decision.flow_cg_s;
        status_write_begin();
        s_status.output_stop_output_cg = decision.output_cg;
        s_status.output_stop_predicted_mcg = decision.prediction_valid ?
            decision.predicted_mcg : -1;
        s_status.output_stop_flow_cg_s = decision.flow_cg_s;
        status_write_end();
        if (output_changed) coffee_data_plane_control_owner_wake();
        if (!snapshot.shot_live.scale_eligible || !decision.threshold_crossed) return false;
    }
    if (!s_output_stop.threshold_reached) {
        s_output_stop.threshold_reached = true;
        status_write_begin();
        s_status.output_stop_decision_us = now;
        s_status.output_stop_scale_generation = snapshot.scale_generation;
        s_status.output_stop_scale_sequence = snapshot.scale_sequence;
        s_status.output_stop_scale_received_us = snapshot.scale_received_us;
        status_write_end();
    }
    /* The decision stands until this shot ends, even if the next weight dips. */
    const int result = weight_stop(s_status.output_stop_shot_id,
        s_output_stop.run_generation, s_output_stop.lifecycle_epoch);
    if (result != 0) return result == BREW_WEIGHT_STOP_PATH_REFUSED;
    status_write_begin();
    s_status.output_stop_state = 2;
    status_write_end();
    coffee_data_plane_control_owner_wake();
    return true;
}
