static bool preheat_timer_allowed(uint8_t timer_state) {
    return timer_state != COFFEE_MACHINE_TIMER_OFF && coffee_brew_timer_is_idle(timer_state);
}

static void preheat_observe_power_epoch(
        const coffee_brew_input_t *input,
        const coffee_brew_runtime_snapshot_t *snapshot) {
    if (input == NULL || snapshot == NULL ||
        snapshot->machine_powered_at_us == 0) {
        s_preheat_maintenance_until_us = 0;
        s_preheat_power_epoch_seen = 0;
        s_preheat_cold_sample_pending = 0;
        s_preheat_cold_epoch_eligible = 0;
        s_preheat_warmup_stage = PREHEAT_WARMUP_HOLD;
        return;
    }
    if (!s_preheat_power_epoch_seen || s_preheat_power_epoch_us !=
            snapshot->machine_powered_at_us) {
        s_preheat_maintenance_until_us = 0;
        s_preheat_power_epoch_us = snapshot->machine_powered_at_us;
        s_preheat_power_epoch_seen = 1U;
        s_preheat_cold_sample_pending = 1U;
        s_preheat_cold_epoch_eligible = 0U;
        s_preheat_warmup_stage = PREHEAT_WARMUP_UNDECIDED;
    }
    if (!s_configured || !s_preheat_cold_sample_pending ||
        input->sensor_rx_us == 0 ||
        input->sensor_rx_us < snapshot->machine_powered_at_us ||
        input->sensor_rx_us > input->now_us ||
        input->now_us - input->sensor_rx_us > THERMAL_MAX_INPUT_AGE_US ||
        !isfinite(input->sensor_temperature_c)) return;
    s_preheat_cold_sample_pending = 0U;
    s_preheat_cold_epoch_eligible =
        input->sensor_temperature_c - s_config.e_c < 60.0f ? 1U : 0U;
    if (!s_preheat_cold_epoch_eligible)
        s_preheat_warmup_stage = PREHEAT_WARMUP_HOLD;
}

static int preheat_pid_step(const coffee_steam_pid_config_t *config,
        const coffee_brew_input_t *input, float derivative_filter_s,
        float *demand) {
    const uint64_t started_us = (uint64_t)esp_timer_get_time();
    const int result = coffee_steam_pid_step_filtered(&s_preheat_pid, config,
        input->sensor_rx_us, input->sensor_temperature_c,
        derivative_filter_s, demand);
    const uint64_t ended_us = (uint64_t)esp_timer_get_time();
    const uint64_t duration = ended_us >= started_us ?
        ended_us - started_us : 0;
    status_write_begin();
    s_status.last_step_us = duration;
    if (duration > s_status.max_step_us) s_status.max_step_us = duration;
    s_status.steps++;
    if (duration > 100000ULL) s_status.step_overruns++;
    status_write_end();
    return result;
}

static bool run_preheat_temperature_control(
        const coffee_brew_input_t *input,
        const coffee_brew_runtime_snapshot_t *snapshot, uint32_t epoch) {
    if (input == NULL || snapshot == NULL || !input->timer_known ||
        !preheat_timer_allowed(input->timer_state)) {
        release_output("preheat_input_unsafe", BREW_PHASE_BLOCKED);
        s_idle_ready = 0;
        return false;
    }

    float reference_c = s_config.target_temperature_c;
    if (snapshot->selected_recipe_valid &&
        isfinite(snapshot->selected_recipe_target_temperature_c) &&
        snapshot->selected_recipe_target_temperature_c > 0.0f)
        reference_c = snapshot->selected_recipe_target_temperature_c;
    const float target_c = reference_c - 1.0f + s_config.e_c;
    const float warmup_target_c = 120.0f + s_config.e_c;
    if (!isfinite(target_c) || target_c < 0.0f || target_c > 150.0f ||
        !isfinite(warmup_target_c) || warmup_target_c > 150.0f) {
        if (s_claimed && s_status.control_mode == 3U)
            release_heater_output_only("preheat_target_out_of_range");
        status_write_begin();
        s_status.preheat_target_temperature_c = 0.0f;
        s_status.preheat_pid_demand = 0.0f;
        status_write_end();
        set_reason("preheat_target_out_of_range", BREW_PHASE_BLOCKED);
        return false;
    }

    coffee_steam_pid_config_t config = s_preheat_config;
    config.target_c = target_c;
    if (s_preheat_warmup_stage == PREHEAT_WARMUP_HOLD &&
        s_status.control_mode == 3U &&
        fabsf(s_status.preheat_target_temperature_c - target_c) > 0.01f) {
        coffee_steam_pid_reset(&s_preheat_pid);
        s_last_control_sample_rx_us = 0;
    }
    if (s_status.control_mode != 3U) {
        if (s_claimed || s_shot_active)
            release_output("preheat_mode", BREW_PHASE_WAIT_START);
        coffee_steam_pid_reset(&s_preheat_pid);
        s_last_control_sample_rx_us = 0;
        s_window_start_us = input->now_us;
    }
    if (s_preheat_warmup_stage == PREHEAT_WARMUP_UNDECIDED &&
        s_preheat_cold_sample_pending) {
        if (s_claimed || s_status.control_mode == 3U)
            release_heater_output_only("preheat_waiting_power_epoch_sample");
        else
            set_reason("preheat_waiting_power_epoch_sample",
                       BREW_PHASE_WAIT_START);
        return true;
    }
    if (s_preheat_warmup_stage == PREHEAT_WARMUP_UNDECIDED) {
        if (!s_preheat_power_epoch_seen || !s_preheat_cold_epoch_eligible ||
            input->sensor_temperature_c - s_config.e_c >= 60.0f) {
            s_preheat_warmup_stage = PREHEAT_WARMUP_HOLD;
        } else {
            thermal_model_select_parameters(&s_thermal_model,
                &snapshot->temperature_learning);
            s_preheat_warmup_stage = PREHEAT_WARMUP_HEATING;
            coffee_steam_pid_reset(&s_preheat_pid);
        }
    }
    if (!s_claimed) {
        set_reason("preheat_claim_pending", BREW_PHASE_CLAIM_PENDING);
        if (!coffee_brew_epoch_current(epoch,
                __atomic_load_n(&s_epoch, __ATOMIC_ACQUIRE))) {
            stop_runtime("session_revoked", BREW_PHASE_DISARMED, false);
            return false;
        }
        uint64_t bridge_start_us = (uint64_t)esp_timer_get_time();
        const bool claimed = coffee_uart_brew_claim(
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
    float demand = 0.0f;
    float effective_target_c = target_c;
    const char *effective_reason = "preheat_controlling";
    bool hold_primed = false;
    bool warmup_control =
        s_preheat_warmup_stage == PREHEAT_WARMUP_HEATING ||
        s_preheat_warmup_stage == PREHEAT_WARMUP_COASTING;
    if (warmup_control) {
        effective_target_c = warmup_target_c;
        effective_reason = s_preheat_warmup_stage == PREHEAT_WARMUP_HEATING ?
            "preheat_warmup_heating" : "preheat_warmup_coasting";
        if (input->sensor_rx_us == s_last_control_sample_rx_us ||
            (s_last_control_sample_rx_us != 0 &&
             input->sensor_rx_us < s_last_control_sample_rx_us)) {
            demand = s_have_heater_program ?
                (float)s_last_heater_on_us / (float)BREW_WINDOW_US : 0.0f;
        } else {
            float coast_peak_c = NAN;
            const bool forecast_valid = thermal_off_now_coast_peak(
                &s_thermal_model, input->now_us, &coast_peak_c, NULL);
            if (s_preheat_warmup_stage == PREHEAT_WARMUP_HEATING) {
                if (input->sensor_temperature_c >= warmup_target_c ||
                    (forecast_valid && coast_peak_c >= warmup_target_c)) {
                    s_preheat_warmup_stage = PREHEAT_WARMUP_COASTING;
                    effective_reason = "preheat_warmup_coasting";
                } else if (forecast_valid) {
                    demand = 1.0f;
                }
            }
            if (s_preheat_warmup_stage == PREHEAT_WARMUP_COASTING) {
                demand = 0.0f;
                /* Track the existing PID's filtered temperature slope with
                 * output held off. Resume before the remaining cooling over
                 * the heater's dead time and lag carries us below target. */
                float tracked_demand = 0.0f;
                /* Average the quantized sensor over the heater lag for the
                 * heat-loss estimate, rather than react to individual steps. */
                const float cooling_filter_s = forecast_valid ?
                    (float)s_thermal_model.heater_tau_us / 1000000.0f : 2.0f;
                const int tracked = preheat_pid_step(&config, input,
                    cooling_filter_s, &tracked_demand);
                const float cooling_c_s = tracked == 0 ?
                    fmaxf(s_preheat_pid.filtered_derivative, 0.0f) : 0.0f;
                const float heater_response_s =
                    ((float)s_thermal_model.heater_delay_us +
                     (float)s_thermal_model.heater_tau_us) / 1000000.0f;
                if (tracked == 0 && forecast_valid &&
                    coast_peak_c - cooling_c_s * heater_response_s <=
                        target_c) {
                    /* Replace the observed heat loss for one heater response
                     * time before correcting the remaining temperature error. */
                    demand = thermal_clamp(
                        s_thermal_model.heater_lag + cooling_c_s /
                            s_thermal_model.gain_c_s, 0.0f, 1.0f);
                    s_preheat_maintenance_until_us = input->sensor_rx_us +
                        s_thermal_model.heater_delay_us +
                        s_thermal_model.heater_tau_us;
                    if (config.ki > 0.0f)
                        s_preheat_pid.integral = demand / config.ki;
                    s_preheat_warmup_stage = PREHEAT_WARMUP_HOLD;
                    s_last_control_sample_rx_us = input->sensor_rx_us;
                    hold_primed = true;
                    warmup_control = false;
                    effective_target_c = target_c;
                    effective_reason = "preheat_controlling";
                } else if (tracked != 0)
                    coffee_steam_pid_reset(&s_preheat_pid);
            }
            if (warmup_control)
                s_last_control_sample_rx_us = input->sensor_rx_us;
        }
    }
    if (!warmup_control && !hold_primed) {
        if (input->sensor_rx_us == s_last_control_sample_rx_us) {
            demand = s_have_heater_program ?
                (float)s_last_heater_on_us / (float)BREW_WINDOW_US : 0.0f;
        } else if (s_last_control_sample_rx_us != 0 &&
                   input->sensor_rx_us < s_last_control_sample_rx_us) {
            demand = s_have_heater_program ?
                (float)s_last_heater_on_us / (float)BREW_WINDOW_US : 0.0f;
        } else {
            if (s_last_control_sample_rx_us != 0 &&
                input->sensor_rx_us - s_last_control_sample_rx_us >
                    BREW_CONTROL_MAX_GAP_US)
                coffee_steam_pid_reset(&s_preheat_pid);
            if (!s_preheat_pid.initialized) s_preheat_maintenance_until_us = 0;
            const bool maintaining =
                input->sensor_rx_us < s_preheat_maintenance_until_us;
            /* Track the sensor without integrating error during the delay. */
            if (maintaining) config.target_c = input->sensor_temperature_c;
            const int result = preheat_pid_step(&config, input, 2.0f, &demand);
            if (maintaining)
                demand = (float)s_last_heater_on_us / (float)BREW_WINDOW_US;
            s_last_control_sample_rx_us = input->sensor_rx_us;
            if (result != 0 || !isfinite(demand) || demand < 0.0f ||
                demand > 1.0f) {
                coffee_steam_pid_reset(&s_preheat_pid);
                coffee_brew_algorithm_output_t safe_output = {0};
                update_demand(&safe_output);
                if (!s_have_heater_program || s_last_heater_on_us != 0U) {
                    uint64_t bridge_start_us =
                        (uint64_t)esp_timer_get_time();
                    const bool programmed = coffee_uart_brew_program(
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
                s_status.control_mode = 3U;
                s_status.preheat_target_temperature_c = target_c;
                s_status.preheat_pid_demand = 0.0f;
                status_write_end();
                set_reason("preheat_pid_recovered", BREW_PHASE_CONTROLLING);
                return renew_heater_owner_if_due(input->now_us, epoch);
            }
        }
    }

    coffee_brew_algorithm_output_t output = {0};
    output.pid_demand = demand;
    output.total_demand = demand;
    update_demand(&output);
    const uint32_t on_us = duty_on_duration_us(demand);
    if (!s_have_heater_program || on_us != s_last_heater_on_us) {
        uint64_t bridge_start_us = (uint64_t)esp_timer_get_time();
        const bool programmed = coffee_uart_brew_program(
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
    s_thermal_model.previous_total_demand = demand;
    s_thermal_model.previous_applied_duty = demand;
    s_thermal_model.previous_applied_valid = 1U;
    if (!renew_heater_owner_if_due(input->now_us, epoch)) return false;
    status_write_begin();
    s_status.armed = s_armed;
    s_status.engaged = 1;
    s_status.phase = BREW_PHASE_CONTROLLING;
    s_status.control_mode = 3U;
    s_status.preheat_target_temperature_c = effective_target_c;
    s_status.preheat_pid_demand = demand;
    s_status.steam_pid_demand = 0.0f;
    coffee_text_copy(s_status.reason, sizeof(s_status.reason), effective_reason);
    status_write_end();
    return true;
}
