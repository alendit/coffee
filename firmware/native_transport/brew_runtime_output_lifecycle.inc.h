static void record_bridge_call(uint64_t started_us) {
    uint64_t finished_us = (uint64_t)esp_timer_get_time();
    if (finished_us < started_us) return;
    uint64_t duration = finished_us - started_us;
    if (UINT64_MAX - s_iteration_bridge_us < duration)
        s_iteration_bridge_us = UINT64_MAX;
    else
        s_iteration_bridge_us += duration;
}

static bool retry_recorder_terminal(void) {
    if (!s_recorder_terminal_pending) return true;
    if (!coffee_data_plane_brew_lifecycle(s_recorder_terminal_kind,
            s_recorder_terminal_at_us, s_recorder_terminal_status,
            s_recorder_terminal_close_reason, s_recorder_terminal_reason))
        return false;
    s_recorder_terminal_pending = 0;
    s_recorder_terminal_kind = 0;
    s_recorder_terminal_status = 0;
    s_recorder_terminal_close_reason = 0;
    s_recorder_terminal_at_us = 0;
    return true;
}

static uint8_t thermal_close_reason_for_stop(const char *reason) {
    if (reason == NULL) return COFFEE_SHOT_THERMAL_CLOSE_OWNER_REVOKED;
    if (strcmp(reason, "manual_stop") == 0 ||
        strcmp(reason, "weight_stop") == 0 ||
        strcmp(reason, "profile_finish") == 0)
        return COFFEE_SHOT_THERMAL_CLOSE_NONE;
    if (strcmp(reason, "steam_button_event") == 0 ||
        strcmp(reason, "steam_mode") == 0 ||
        strcmp(reason, "steam_input_unsafe") == 0 ||
        strcmp(reason, "steam_override_disabled") == 0)
        return COFFEE_SHOT_THERMAL_CLOSE_STEAM;
    if (strcmp(reason, "hot_water_button_event") == 0 ||
        strcmp(reason, "hot_water") == 0)
        return COFFEE_SHOT_THERMAL_CLOSE_WATER;
    if (strcmp(reason, "cleaning_cycle") == 0)
        return COFFEE_SHOT_THERMAL_CLOSE_CLEANING;
    if (strcmp(reason, "telemetry_gap") == 0 ||
        strcmp(reason, "timer_state_uncertain") == 0 ||
        strcmp(reason, "machine_power_lost") == 0 ||
        strcmp(reason, "power_change") == 0)
        return COFFEE_SHOT_THERMAL_CLOSE_POWER_OR_TELEMETRY;
    return COFFEE_SHOT_THERMAL_CLOSE_OWNER_REVOKED;
}

static void release_heater_output_only(const char *reason) {
    preheat_warmup_consume();
    if (s_claimed) {
        uint64_t bridge_start_us = (uint64_t)esp_timer_get_time();
        coffee_uart_brew_release(s_arm_session, COFFEE_BREW_OWNER_ID);
        record_bridge_call(bridge_start_us);
        s_claimed = 0;
    }
    s_last_control_sample_rx_us = 0;
    s_last_heater_on_us = 0;
    s_have_heater_program = false;
    s_last_plugin_pid_demand = 0.0f;
    if (s_module.reset != NULL && s_module.state != NULL)
        s_module.reset(s_module.state);
    coffee_brew_algorithm_output_t zero = {0};
    update_demand(&zero);
    coffee_steam_pid_reset(&s_steam_pid);
    coffee_steam_pid_reset(&s_preheat_pid);
    status_write_begin();
    s_status.engaged = 0;
    s_status.armed = s_armed;
    s_status.control_mode = 0;
    s_status.steam_pid_demand = 0.0f;
    s_status.preheat_target_temperature_c = 0.0f;
    s_status.preheat_pid_demand = 0.0f;
    status_write_end();
    set_reason(reason, s_shot_active ? BREW_PHASE_CONTROLLING :
        BREW_PHASE_WAIT_PATH);
}

static bool program_brew_path_off(void) {
    const uint64_t start_us = (uint64_t)esp_timer_get_time();
    const bool accepted = coffee_uart_brew_output_program(
        s_arm_session, s_arm_epoch, false, false);
    record_bridge_call(start_us);
    if (accepted) s_path_on = 0;
    return accepted;
}

static void release_output(const char *reason, brew_phase_t phase) {
    s_pending_shot_stop_reason = NULL;
    preheat_warmup_consume();
    const uint64_t stop_us = (uint64_t)esp_timer_get_time();
    if (!s_flush_active) record_last_stop(reason, stop_us);
    if (s_status.output_stop_state == 1) {
        status_write_begin();
        s_status.output_stop_state = 4;
        status_write_end();
        coffee_data_plane_control_owner_wake();
    }
    if (s_recorder_started) {
        (void)retry_recorder_terminal();
        s_recorder_terminal_kind = reason != NULL && strcmp(reason, "weight_stop") == 0 ?
            COFFEE_BREW_LIFECYCLE_WEIGHT_STOP : COFFEE_BREW_LIFECYCLE_STOP;
        s_recorder_terminal_status = reason != NULL &&
            (strcmp(reason, "manual_stop") == 0 || strcmp(reason, "weight_stop") == 0 ||
             strcmp(reason, "profile_finish") == 0) ? COFFEE_SHOT_COMPLETE : COFFEE_SHOT_INTERRUPTED;
        s_recorder_terminal_close_reason = thermal_close_reason_for_stop(reason);
        coffee_text_copy(s_recorder_terminal_reason, sizeof(s_recorder_terminal_reason),
            reason == NULL ? "unknown" : reason);
        s_recorder_terminal_at_us = stop_us;
        s_recorder_terminal_pending = 1;
        (void)retry_recorder_terminal();
    } else if (s_request_us != 0 ||
               (s_shot_active && !s_recorder_started)) {
        (void)coffee_data_plane_brew_lifecycle(
            COFFEE_BREW_LIFECYCLE_CANCEL,
            stop_us, 0U,
            COFFEE_SHOT_THERMAL_CLOSE_NONE, NULL);
    }
    if (s_output_claimed && s_path_on) (void)program_brew_path_off();
    if (s_output_claimed) {
        uint64_t bridge_start_us = (uint64_t)esp_timer_get_time();
        coffee_uart_brew_output_release(s_arm_session);
        record_bridge_call(bridge_start_us);
        s_output_claimed = 0;
        s_path_on = 0;
    }
    if (s_flush_active) {
        (void)coffee_data_plane_brew_flush_override(false);
        s_flush_active = 0;
    }
    if (s_claimed) {
        uint64_t bridge_start_us = (uint64_t)esp_timer_get_time();
        coffee_uart_brew_release(s_arm_session, COFFEE_BREW_OWNER_ID);
        record_bridge_call(bridge_start_us);
        s_claimed = 0;
    }
    s_shot_active = 0;
    s_thermal_model.request_active = 0;
    s_thermal_model.loading_active = 0;
    s_thermal_model.request_us = 0;
    s_thermal_model.admission_us = 0;
    s_thermal_model.normal_brew_start_us = 0;
    s_thermal_model.planned_end_us = 0;
    s_thermal_model.horizon_latched = 0;
    s_thermal_model.request_recipe_id[0] = '\0';
    s_recorder_started = 0;
    s_request_us = 0;
    s_shot_start_us = 0;
    s_first_pump_on_us = 0;
    s_window_start_us = 0;
    s_last_renew_us = 0;
    s_last_output_renew_us = 0;
    s_last_control_sample_rx_us = 0;
    s_last_heater_on_us = 0;
    s_have_heater_program = false;
    s_last_plugin_pid_demand = 0.0f;
    if (s_module.reset != NULL && s_module.state != NULL) {
        s_module.reset(s_module.state);
    }
    coffee_steam_pid_reset(&s_steam_pid);
    coffee_steam_pid_reset(&s_preheat_pid);
    coffee_brew_algorithm_output_t zero = {0};
    update_demand(&zero);
    status_write_begin();
    s_status.engaged = 0;
    s_status.armed = s_armed;
    s_status.control_mode = 0;
    s_status.steam_pid_demand = 0.0f;
    s_status.preheat_target_temperature_c = 0.0f;
    s_status.preheat_pid_demand = 0.0f;
    status_write_end();
    publish_path_output(false);
    set_reason(reason, phase);
}

static bool request_shot_stop(const char *reason, brew_phase_t phase) {
    if (s_output_claimed && !program_brew_path_off()) {
        s_pending_shot_stop_reason = reason;
        s_pending_shot_stop_phase = phase;
        return false;
    }
    release_output(reason, phase);
    return true;
}

static void stop_runtime(const char *reason, brew_phase_t phase, bool unload) {
    portENTER_CRITICAL(&s_identity_mux);
    s_armed = 0;
    portEXIT_CRITICAL(&s_identity_mux);
    s_configured = unload ? 0U : s_configured;
    release_output(reason, phase);
    if (s_button_intercept_claimed) {
        uint64_t bridge_start_us = (uint64_t)esp_timer_get_time();
        coffee_uart_brew_button_release(s_arm_session);
        record_bridge_call(bridge_start_us);
        s_button_intercept_claimed = 0;
        s_path_on = 0;
        s_last_button_renew_us = 0;
        publish_path_output(false);
    }
    if (unload) {
        (void)coffee_brew_module_unload(&s_module);
            status_write_begin();
        s_status.loaded = 0;
        s_status.module_source = 0;
        s_status.identity[0] = '\0';
        s_status.algorithm_abi_version = 0;
        status_write_end();
        }
    portENTER_CRITICAL(&s_identity_mux);
    s_arm_session[0] = '\0';
    portEXIT_CRITICAL(&s_identity_mux);
}

static void heater_output_failed(const char *reason, uint32_t epoch) {
    if (!coffee_brew_epoch_current(epoch,
            __atomic_load_n(&s_epoch, __ATOMIC_ACQUIRE)) ||
        !coffee_uart_brew_session_valid(s_arm_session)) {
        stop_runtime("session_revoked", BREW_PHASE_DISARMED, false);
    } else {
        release_heater_output_only(reason);
    }
}

enum { BREW_WEIGHT_STOP_PATH_REFUSED = -14 };

static int weight_stop(const char *shot_id, uint32_t run, uint32_t lifecycle) {
    if (!s_shot_active || !s_output_claimed) return -10;
    if (!coffee_brew_epoch_current(s_arm_epoch,
            __atomic_load_n(&s_epoch, __ATOMIC_ACQUIRE)) ||
        !coffee_uart_brew_session_valid(s_arm_session)) return -12;
    const uint64_t admitted_us = (uint64_t)esp_timer_get_time();
    if (!coffee_data_plane_pump_strength_auto_stop_admit(shot_id,
            COFFEE_BREW_OWNER_ID, run, lifecycle, admitted_us)) return -13;
    if (!program_brew_path_off()) {
        (void)coffee_data_plane_pump_strength_auto_stop_cancel(
            shot_id, COFFEE_BREW_OWNER_ID, run, lifecycle);
        return BREW_WEIGHT_STOP_PATH_REFUSED;
    }
    release_output("weight_stop", BREW_PHASE_WAIT_START);
    return 0;
}

static int execute_command(const coffee_brew_command_t *command) {
    if (!coffee_brew_update_command_allowed(s_update_reserved != 0,
            command->kind, COFFEE_BREW_CMD_UPDATE_END))
        return -7;
    if (command->kind == COFFEE_BREW_CMD_REPLACE) {
        stop_runtime("replacing", BREW_PHASE_DISARMED, true);
        if (!coffee_brew_module_replace(&s_module,
                command->module_from_sd ?
                    COFFEE_NATIVE_MODULE_SD_ROOT "/brew/algorithm.so" :
                    "controller/brew/algorithm.so",
                s_candidate_identity, &command->config)) {
            status_write_begin();
            s_status.loaded = 0;
            coffee_text_copy(s_status.reason, sizeof(s_status.reason),
                s_module.error[0] != '\0' ? s_module.error : "module_load_failed");
            s_status.phase = BREW_PHASE_ERROR;
            status_write_end();
            return -1;
        }
        s_config = command->config;
            s_configured = 1;
        /* Preserve the old host/runtime contract until the Python settings
         * owner immediately publishes its explicit mode preferences. */
        s_brew_enabled = 1;
        s_steam_enabled = 0;
        s_preheat_enabled = 0;
        coffee_steam_pid_reset(&s_steam_pid);
        coffee_steam_pid_reset(&s_preheat_pid);
            status_write_begin();
        s_status.loaded = 1;
        s_status.module_source = s_candidate_from_sd ? 2 : 1;
        s_status.algorithm_abi_version = COFFEE_BREW_ALGORITHM_ABI_VERSION;
        coffee_text_copy(s_status.identity, sizeof(s_status.identity),
            s_module.identity);
        s_status.armed = 0;
        s_status.engaged = 0;
        s_status.brew_override_enabled = 1;
        s_status.steam_override_enabled = 0;
        s_status.preheat_override_enabled = 0;
        s_status.control_mode = 0;
        s_status.steam_target_temperature_c = s_steam_config.target_c;
        s_status.steam_pid_demand = 0.0f;
        s_status.preheat_target_temperature_c = 0.0f;
        s_status.preheat_pid_demand = 0.0f;
        s_status.phase = BREW_PHASE_DISARMED;
        coffee_text_copy(s_status.reason, sizeof(s_status.reason), "loaded_disarmed");
        status_write_end();
        publish_path_output(false);
        return 0;
    }
    if (command->kind == COFFEE_BREW_CMD_CONFIGURE) {
        if (!coffee_brew_module_loaded(&s_module)) return -2;
        if (s_module.configure(s_module.state, &command->config) != 0) {
            return -3;
        }
        s_config = command->config;
        s_configured = 1;
        s_last_plugin_pid_demand = 0.0f;
            coffee_brew_algorithm_output_t zero = {0};
        update_demand(&zero);
        return 0;
    }
    if (command->kind == COFFEE_BREW_CMD_STEAM_CONFIGURE) {
        if (!coffee_brew_module_loaded(&s_module) || !s_configured) return -2;
        coffee_steam_pid_config_t candidate = {
            command->config.target_temperature_c,
            command->config.kp, command->config.ki, command->config.kd
        };
        if (!coffee_steam_pid_config_valid(&candidate) ||
            command->brew_enabled > 1U || command->steam_enabled > 1U)
            return -3;
        const bool disable_active_mode = s_claimed &&
            ((s_status.control_mode == 2U && !command->steam_enabled) ||
             (s_status.control_mode == 1U && !command->brew_enabled));
        const bool disable_brew_heat = disable_active_mode &&
            s_status.control_mode == 1U && !command->brew_enabled;
        s_steam_config = candidate;
        s_brew_enabled = command->brew_enabled;
        s_steam_enabled = command->steam_enabled;
        coffee_steam_pid_reset(&s_steam_pid);
        if (disable_brew_heat)
            release_heater_output_only("native_brew_temperature_override_off");
        else if (disable_active_mode)
            release_output("temperature_override_disabled",
                           BREW_PHASE_DISARMED);
        status_write_begin();
        s_status.brew_override_enabled = s_brew_enabled;
        s_status.steam_override_enabled = s_steam_enabled;
        s_status.steam_target_temperature_c = s_steam_config.target_c;
        s_status.steam_pid_demand = 0.0f;
        status_write_end();
        return 0;
    }
    if (command->kind == COFFEE_BREW_CMD_PREHEAT_CONFIGURE) {
        if (!coffee_brew_module_loaded(&s_module) || !s_configured) return -2;
        coffee_steam_pid_config_t candidate = {
            0.0f, command->config.kp, command->config.ki, command->config.kd
        };
        if (!coffee_steam_pid_config_valid(&candidate) ||
            command->preheat_enabled > 1U) return -3;
        if (s_preheat_enabled && !command->preheat_enabled)
            preheat_warmup_cancel_epoch();
        const bool disable_active_mode = s_claimed &&
            s_status.control_mode == 3U && !command->preheat_enabled;
        s_preheat_config = candidate;
        s_preheat_enabled = command->preheat_enabled;
        coffee_steam_pid_reset(&s_preheat_pid);
        if (disable_active_mode)
            release_heater_output_only("native_preheat_override_off");
        status_write_begin();
        s_status.preheat_override_enabled = s_preheat_enabled;
        s_status.preheat_target_temperature_c = 0.0f;
        s_status.preheat_pid_demand = 0.0f;
        status_write_end();
        return 0;
    }
    if (command->kind == COFFEE_BREW_CMD_OUTPUT_STOP) {
        if (!command->stop_enabled) {
            status_write_begin();
            s_status.output_stop_state = 0;
            status_write_end();
            return 0;
        }
        static coffee_stop_input_snapshot_t snapshot;
        if (!s_shot_active ||
            !coffee_data_plane_stop_input_snapshot(command->stop_run_generation,
                &snapshot) || !snapshot.ready ||
            snapshot.lifecycle_epoch != command->stop_lifecycle_epoch ||
            strcmp(snapshot.shot_live.shot_id, command->stop_shot_id) != 0)
            return -11;
        /* A repeated admission for the currently monitored shot is idempotent. */
        if (strcmp(s_status.output_stop_shot_id, command->stop_shot_id) == 0)
            return s_status.output_stop_state == 1 ? 0 : -10;
        if (!coffee_ble_output_stop_snapshot(&s_output_stop.scale)) return -11;
        if (s_output_stop.scale.sample_generation != command->stop_scale_generation ||
            s_output_stop.scale.connection_generation != command->stop_connection_generation)
            return -11;
        s_output_stop.runout_cg = command->stop_runout_cg;
        s_output_stop.learned_correction_cg = command->stop_learned_correction_cg;
        s_output_stop.delay_ms = command->stop_delay_ms;
        s_output_stop.run_generation = command->stop_run_generation;
        s_output_stop.lifecycle_epoch = command->stop_lifecycle_epoch;
        coffee_brew_output_stop_decision_t decision;
        coffee_brew_output_stop_calculate(snapshot.target_valid,
            snapshot.target_output_g, false, 0, 0, false, 0, 0, 0, &decision);
        if (!decision.target_valid)
            return -11;
        s_output_stop.target_cg = decision.target_cg;
        s_output_stop.threshold_reached = false;
        status_write_begin();
        coffee_text_copy(s_status.output_stop_shot_id,
            sizeof(s_status.output_stop_shot_id), command->stop_shot_id);
        s_status.output_stop_state = 1;
        s_status.output_stop_decision_us = 0;
        s_status.output_stop_predicted_mcg = -1;
        s_status.output_stop_output_cg = 0;
        s_status.output_stop_flow_cg_s = 0;
        status_write_end();
        return 0;
    }
    if (command->kind == COFFEE_BREW_CMD_WEIGHT_STOP) {
        if (command->owner_id != COFFEE_BREW_OWNER_ID ||
            command->stop_shot_id[0] == '\0' ||
            command->stop_run_generation == 0 ||
            command->stop_lifecycle_epoch == 0 || !s_shot_active ||
            !s_output_claimed) return -10;
        if (!coffee_brew_epoch_current(command->epoch,
                __atomic_load_n(&s_epoch, __ATOMIC_ACQUIRE)) ||
            strcmp(command->session_id, s_arm_session) != 0 ||
            !coffee_uart_brew_session_valid(command->session_id)) return -12;
        return weight_stop(command->stop_shot_id, command->stop_run_generation,
                           command->stop_lifecycle_epoch);
    }
    if (command->kind == COFFEE_BREW_CMD_ARM) {
        if (!coffee_brew_module_loaded(&s_module) || !s_configured) return -2;
        if (command->owner_id != COFFEE_BREW_OWNER_ID) return -6;
        if (!coffee_brew_epoch_current(command->epoch,
                __atomic_load_n(&s_epoch, __ATOMIC_ACQUIRE)))
            return -4;
        if (!coffee_uart_brew_session_valid(command->session_id)) return -5;
        uint64_t bridge_start_us = (uint64_t)esp_timer_get_time();
        bool button_claimed = coffee_uart_brew_button_claim(
            command->session_id, command->epoch);
        record_bridge_call(bridge_start_us);
        if (!button_claimed) return -9;
        coffee_brew_input_t event_baseline = {0};
        bool have_event_baseline = coffee_data_plane_brew_input(&event_baseline);
        portENTER_CRITICAL(&s_identity_mux);
        if (!coffee_brew_epoch_current(command->epoch,
                __atomic_load_n(&s_epoch, __ATOMIC_ACQUIRE))) {
            portEXIT_CRITICAL(&s_identity_mux);
            coffee_uart_brew_button_release(command->session_id);
            return -4;
        }
        memcpy(s_arm_session, command->session_id, sizeof(s_arm_session));
        s_arm_epoch = command->epoch;
        s_machine_event_cursor = have_event_baseline ?
            event_baseline.machine_event_sequence : 0U;
        s_last_brew_rise_us = have_event_baseline ?
            event_baseline.brew_rise_rx_us : 0U;
        s_last_resolved_brew_press_us = s_last_brew_rise_us;
        s_machine_event_cursor_valid = true;
        s_machine_event_lost_seen = have_event_baseline ?
            event_baseline.machine_event_lost : 0U;
        s_machine_event_lost_seen_valid = have_event_baseline;
        reset_machine_event_baseline();
        s_armed = 1;
        portEXIT_CRITICAL(&s_identity_mux);
        s_button_intercept_claimed = 1;
        s_output_claimed = 0;
        s_path_on = 0;
        s_idle_ready = 0;
        s_shot_active = 0;
        s_flush_active = 0;
        s_request_us = 0;
        s_last_session_renew_us = (uint64_t)esp_timer_get_time();
        s_last_button_renew_us = s_last_session_renew_us;
        s_last_output_renew_us = 0;
        status_write_begin();
        s_status.armed = 1;
        s_status.engaged = 0;
        s_status.phase = BREW_PHASE_WAIT_IDLE;
        coffee_text_copy(s_status.reason, sizeof(s_status.reason), "waiting_for_idle");
        status_write_end();
        publish_path_output(false);
        return 0;
    }
    if (command->kind == COFFEE_BREW_CMD_DISARM) {
        stop_runtime("disarmed", BREW_PHASE_DISARMED, false);
        return 0;
    }
    if (command->kind == COFFEE_BREW_CMD_UNLOAD) {
        stop_runtime("unloaded", BREW_PHASE_STOCK, true);
        return 0;
    }
    if (command->kind == COFFEE_BREW_CMD_UPDATE_BEGIN) {
        if (s_update_reserved) return -7;
        stop_runtime("update_reserved", BREW_PHASE_DISARMED, true);
        s_update_reserved = 1;
        status_write_begin();
        s_status.update_reserved = 1;
        s_status.update_token = command->request_id;
        status_write_end();
        return 0;
    }
    if (command->kind == COFFEE_BREW_CMD_UPDATE_END) {
        if (!s_update_reserved || s_status.update_token == 0 ||
            coffee_data_plane_brew_asset_writer_state(
                s_status.update_token) != 0) return -8;
        s_update_reserved = 0;
        status_write_begin();
        s_status.update_reserved = 0;
        s_status.update_token = 0;
        status_write_end();
        return 0;
    }
    return -6;
}

/* Management locals must not enlarge the recurring task/cycle frame either. */
static void service_command(void) __attribute__((noinline));
static void service_command(void) {
    if (!BREW_SLOT_TAKE()) return;
    coffee_brew_command_t command = s_command;
    int result = execute_command(&command);
    status_write_begin();
    s_status.command_id = command.request_id;
    s_status.command_result = result;
    status_write_end();
    coffee_brew_command_slot_complete(&s_command_state);
}

static bool maintain_armed_session(void) {
    if (!s_armed) return true;
    uint32_t epoch = s_arm_epoch;
    if (!coffee_brew_epoch_current(epoch,
            __atomic_load_n(&s_epoch, __ATOMIC_ACQUIRE))) {
        stop_runtime("session_revoked", BREW_PHASE_DISARMED, false);
        return false;
    }
    uint64_t now_us = (uint64_t)esp_timer_get_time();
    if (now_us - s_last_session_renew_us >=
        (uint64_t)BREW_SESSION_RENEW_MS * 1000ULL) {
        uint64_t bridge_start_us = (uint64_t)esp_timer_get_time();
        bool renewed = coffee_uart_brew_session_renew(s_arm_session, epoch);
        record_bridge_call(bridge_start_us);
        if (!renewed) {
            const char *reason = coffee_brew_epoch_current(epoch,
                __atomic_load_n(&s_epoch, __ATOMIC_ACQUIRE)) ?
                "session_expired" : "session_revoked";
            stop_runtime(reason, BREW_PHASE_DISARMED, false);
            return false;
        }
        if (!coffee_brew_epoch_current(epoch,
                __atomic_load_n(&s_epoch, __ATOMIC_ACQUIRE))) {
            stop_runtime("session_revoked", BREW_PHASE_DISARMED, false);
            return false;
        }
        s_last_session_renew_us = now_us;
    }
    if (s_button_intercept_claimed && now_us >= s_last_button_renew_us &&
        now_us - s_last_button_renew_us >= BREW_PATH_RENEW_US) {
        uint64_t bridge_start_us = (uint64_t)esp_timer_get_time();
        bool renewed = coffee_uart_brew_button_renew(s_arm_session, epoch);
        record_bridge_call(bridge_start_us);
        if (!renewed) {
            stop_runtime("brew_button_lease_renew_failed", BREW_PHASE_BLOCKED,
                         false);
            return false;
        }
        s_last_button_renew_us = now_us;
    }
    if (s_output_claimed && now_us >= s_last_output_renew_us &&
        now_us - s_last_output_renew_us >= BREW_PATH_RENEW_US) {
        uint64_t bridge_start_us = (uint64_t)esp_timer_get_time();
        bool renewed = coffee_uart_brew_output_renew(s_arm_session, epoch);
        record_bridge_call(bridge_start_us);
        if (!renewed) {
            stop_runtime("brew_output_lease_renew_failed", BREW_PHASE_BLOCKED,
                         false);
            return false;
        }
        s_last_output_renew_us = now_us;
    }
    return true;
}

static bool renew_heater_owner_if_due(uint64_t now_us, uint32_t epoch) {
    if (!s_claimed || now_us - s_last_renew_us <
        (uint64_t)BREW_RENEW_MS * 1000ULL) return true;
    uint64_t bridge_start_us = (uint64_t)esp_timer_get_time();
    bool renewed = coffee_uart_brew_renew(
        s_arm_session, COFFEE_BREW_OWNER_ID, epoch);
    record_bridge_call(bridge_start_us);
    if (!renewed) {
        heater_output_failed("heater_lease_renew_failed", epoch);
        return false;
    }
    s_last_renew_us = now_us;
    return true;
}
