static const char *brew_phase_name(uint8_t phase) {
    switch (phase) {
        case 1: return "disarmed";
        case 2: return "waiting_for_idle";
        case 3: return "waiting_for_start";
        case 4: return "waiting_for_path";
        case 5: return "claim_pending";
        case 6: return "controlling";
        case 7: return "blocked";
        case 8: return "error";
        default: return "stock";
    }
}

/* Status boxing holds the MicroPython GIL throughout, including allocations.
 * Reuse bounded diagnostic storage here rather than enlarging every command
 * and status snapshot on the Python control worker's stack. */
static coffee_brew_revocation_t s_brew_revocation_snapshot;
static coffee_brew_status_t s_brew_query_snapshot;

static mp_obj_t brew_status_object(const coffee_brew_status_t *status) {
    mp_obj_t result = mp_obj_new_dict(0);
    dict_store(result, MP_QSTR_output_stop_shot_id,
        mp_obj_new_str(status->output_stop_shot_id, strlen(status->output_stop_shot_id)));
    dict_store(result, MP_QSTR_output_stop_state,
        mp_obj_new_int(status->output_stop_state));
    dict_store(result, MP_QSTR_output_stop_decision_us,
        mp_obj_new_int_from_ull(status->output_stop_decision_us));
    dict_store(result, MP_QSTR_output_stop_predicted_mcg,
        status->output_stop_predicted_mcg < 0 ? mp_const_none :
        mp_obj_new_int_from_ll(status->output_stop_predicted_mcg));
    dict_store(result, MP_QSTR_output_stop_output_cg,
        mp_obj_new_int(status->output_stop_output_cg));
    dict_store(result, MP_QSTR_output_stop_flow_cg_s,
        mp_obj_new_int(status->output_stop_flow_cg_s));
    dict_store(result, MP_QSTR_output_stop_scale_generation,
        mp_obj_new_int_from_uint(status->output_stop_scale_generation));
    dict_store(result, MP_QSTR_output_stop_scale_sequence,
        mp_obj_new_int_from_uint(status->output_stop_scale_sequence));
    dict_store(result, MP_QSTR_output_stop_scale_received_us,
        mp_obj_new_int_from_ull(status->output_stop_scale_received_us));
    dict_store(result, MP_QSTR_worker_stack_min_free_bytes,
        mp_obj_new_int_from_uint(coffee_brew_runtime_stack_min_free_bytes()));
    dict_store(result, MP_QSTR_loaded, mp_obj_new_bool(status->loaded));
    const char *module_source = !status->loaded ? "none" :
        status->module_source == 2 ? "sd" : "image";
    dict_store(result, MP_QSTR_algorithm_source,
        mp_obj_new_str(module_source, strlen(module_source)));
    dict_store(result, MP_QSTR_armed, mp_obj_new_bool(status->armed));
    dict_store(result, MP_QSTR_active, mp_obj_new_bool(status->engaged));
    dict_store(result, MP_QSTR_brew_override_enabled,
        mp_obj_new_bool(status->brew_override_enabled));
    dict_store(result, MP_QSTR_steam_override_enabled,
        mp_obj_new_bool(status->steam_override_enabled));
    dict_store(result, MP_QSTR_preheat_override_enabled,
        mp_obj_new_bool(status->preheat_override_enabled));
    dict_store(result, MP_QSTR_control_mode,
        mp_obj_new_int(status->control_mode));
    dict_store(result, MP_QSTR_update_reserved,
        mp_obj_new_bool(status->update_reserved));
    dict_store(result, MP_QSTR_management_busy,
        mp_obj_new_bool(status->management_busy));
    dict_store(result, MP_QSTR_algorithm_abi_version,
        mp_obj_new_int(status->algorithm_abi_version));
    dict_store(result, MP_QSTR_phase, mp_obj_new_str(brew_phase_name(status->phase),
        strlen(brew_phase_name(status->phase))));
    dict_store(result, MP_QSTR_reason, mp_obj_new_str(status->reason,
        strlen(status->reason)));
    coffee_brew_runtime_revocation(&s_brew_revocation_snapshot);
    const coffee_brew_revocation_t *revocation = &s_brew_revocation_snapshot;
    mp_obj_t last_revocation = mp_const_none;
    if (revocation->count != 0) {
        last_revocation = mp_obj_new_dict(0);
        dict_store(last_revocation, MP_QSTR_count,
            mp_obj_new_int_from_uint(revocation->count));
        dict_store(last_revocation, MP_QSTR_epoch,
            mp_obj_new_int_from_uint(revocation->epoch));
        dict_store(last_revocation, MP_QSTR_monotonic_us,
            mp_obj_new_int_from_ull(revocation->monotonic_us));
        dict_store(last_revocation, MP_QSTR_session_id,
            mp_obj_new_str(revocation->session_id, strlen(revocation->session_id)));
        dict_store(last_revocation, MP_QSTR_reason,
            mp_obj_new_str(revocation->reason, strlen(revocation->reason)));
        dict_store(last_revocation, MP_QSTR_source,
            mp_obj_new_str(revocation->source, strlen(revocation->source)));
    }
    dict_store(result, MP_QSTR_last_revocation, last_revocation);
    mp_obj_t last_stop = mp_const_none;
    if (status->last_stop.monotonic_us != 0 &&
        status->last_stop.reason[0] != '\0') {
        last_stop = mp_obj_new_dict(0);
        dict_store(last_stop, MP_QSTR_reason,
            mp_obj_new_str(status->last_stop.reason,
                strlen(status->last_stop.reason)));
        dict_store(last_stop, MP_QSTR_monotonic_us,
            mp_obj_new_int_from_ull(status->last_stop.monotonic_us));
        dict_store(last_stop, MP_QSTR_requested_monotonic_us,
            mp_obj_new_int_from_ull(
                status->last_stop.requested_monotonic_us));
        dict_store(last_stop, MP_QSTR_recorder_started,
            mp_obj_new_bool(status->last_stop.recorder_started));
        dict_store(last_stop, MP_QSTR_first_pump_on_us,
            mp_obj_new_int_from_ull(status->last_stop.first_pump_on_us));
    }
    dict_store(result, MP_QSTR_last_stop, last_stop);
    dict_store(result, MP_QSTR_identity, status->identity[0] == '\0' ?
        mp_const_none : mp_obj_new_str(status->identity, strlen(status->identity)));
    dict_store(result, MP_QSTR_command_id, mp_obj_new_int_from_uint(status->command_id));
    dict_store(result, MP_QSTR_update_token,
        mp_obj_new_int_from_uint(status->update_token));
    dict_store(result, MP_QSTR_command_result, mp_obj_new_int(status->command_result));
    dict_store(result, MP_QSTR_steps, mp_obj_new_int_from_uint(status->steps));
    dict_store(result, MP_QSTR_step_interval_count,
        mp_obj_new_int_from_uint(status->step_interval_count));
    dict_store(result, MP_QSTR_step_overruns,
        mp_obj_new_int_from_uint(status->step_overruns));
    dict_store(result, MP_QSTR_last_step_us,
        mp_obj_new_int_from_ull(status->last_step_us));
    dict_store(result, MP_QSTR_max_step_us,
        mp_obj_new_int_from_ull(status->max_step_us));
    dict_store(result, MP_QSTR_last_cycle_us,
        mp_obj_new_int_from_ull(status->last_cycle_us));
    dict_store(result, MP_QSTR_max_cycle_us,
        mp_obj_new_int_from_ull(status->max_cycle_us));
    dict_store(result, MP_QSTR_last_bridge_us,
        mp_obj_new_int_from_ull(status->last_bridge_us));
    dict_store(result, MP_QSTR_max_bridge_us,
        mp_obj_new_int_from_ull(status->max_bridge_us));
    dict_store(result, MP_QSTR_average_interval_us,
        mp_obj_new_int_from_ull(status->average_interval_us));
    dict_store(result, MP_QSTR_sensor_age_ms,
        status->sensor_age_ms == UINT32_MAX ? mp_const_none :
        mp_obj_new_int_from_uint(status->sensor_age_ms));
    dict_store(result, MP_QSTR_telemetry_gap_generation,
        mp_obj_new_int_from_uint(status->telemetry_gap_generation));
    dict_store(result, MP_QSTR_machine_event_sequence,
        mp_obj_new_int_from_uint(status->machine_event_sequence));
    dict_store(result, MP_QSTR_machine_event_lost,
        mp_obj_new_int_from_uint(status->machine_event_lost));
    dict_store(result, MP_QSTR_pid_demand, mp_obj_new_float(status->pid_demand));
    dict_store(result, MP_QSTR_feedforward_demand,
        mp_obj_new_float(status->feedforward_demand));
    dict_store(result, MP_QSTR_heater_demand, mp_obj_new_float(status->total_demand));
    dict_store(result, MP_QSTR_estimated_flow_ml_s,
        mp_obj_new_float(status->estimated_flow_ml_s));
    dict_store(result, MP_QSTR_sensor_temperature_c,
        status->sensor_age_ms == UINT32_MAX ? mp_const_none :
        mp_obj_new_float(status->sensor_temperature_c));
    dict_store(result, MP_QSTR_steam_target_temperature_c,
        mp_obj_new_float(status->steam_target_temperature_c));
    dict_store(result, MP_QSTR_steam_pid_demand,
        mp_obj_new_float(status->steam_pid_demand));
    dict_store(result, MP_QSTR_preheat_target_temperature_c,
        mp_obj_new_float(status->preheat_target_temperature_c));
    dict_store(result, MP_QSTR_preheat_pid_demand,
        mp_obj_new_float(status->preheat_pid_demand));
    const coffee_temperature_learning_runtime_status_t *learning =
        &status->temperature_learning;
    mp_obj_t temperature_learning = mp_obj_new_dict(0);
    dict_store(temperature_learning, MP_QSTR_loaded,
        mp_obj_new_bool(learning->loaded));
    dict_store(temperature_learning, MP_QSTR_pending,
        mp_obj_new_bool(learning->pending));
    dict_store(temperature_learning, MP_QSTR_reset_pending,
        mp_obj_new_bool(learning->reset_pending));
    dict_store(temperature_learning, MP_QSTR_reset_epoch,
        mp_obj_new_int_from_uint(learning->reset_epoch));
    dict_store(temperature_learning, MP_QSTR_revision,
        mp_obj_new_int_from_uint(learning->revision));
    dict_store(temperature_learning, MP_QSTR_profile_key,
        learning->profile_key[0] == '\0' ? mp_const_none :
        mp_obj_new_str(learning->profile_key, strlen(learning->profile_key)));
    dict_store(temperature_learning, MP_QSTR_error,
        learning->error[0] == '\0' ? mp_const_none :
        mp_obj_new_str(learning->error, strlen(learning->error)));
    mp_obj_t fitted = mp_obj_new_dict(0);
    dict_store(fitted, MP_QSTR_available,
        mp_obj_new_bool(learning->thermal_model_available));
    dict_store(fitted, MP_QSTR_heater_gain_c_s,
        mp_obj_new_float((mp_float_t)learning->heater_gain_micro_c_s /
                         1000000.0f));
    dict_store(fitted, MP_QSTR_heater_delay_ms,
        mp_obj_new_int_from_uint(learning->heater_delay_ms));
    dict_store(fitted, MP_QSTR_fit_reason,
        mp_obj_new_str(coffee_thermal_fit_reason_name(
            learning->thermal_fit_reason), strlen(
            coffee_thermal_fit_reason_name(learning->thermal_fit_reason))));
    dict_store(fitted, MP_QSTR_fit_rmse_c,
        learning->thermal_fit_shot_id[0] == '\0' ? mp_const_none :
        mp_obj_new_float((mp_float_t)learning->thermal_fit_rmse_milli_c /
                         1000.0f));
    dict_store(fitted, MP_QSTR_fit_support_count,
        mp_obj_new_int_from_uint(learning->thermal_fit_support_count));
    dict_store(fitted, MP_QSTR_fit_sample_count,
        mp_obj_new_int_from_uint(learning->thermal_fit_sample_count));
    dict_store(fitted, MP_QSTR_fit_delay_grid_index,
        mp_obj_new_int_from_uint(learning->thermal_fit_delay_grid_index));
    dict_store(fitted, MP_QSTR_fit_shot_id,
        learning->thermal_fit_shot_id[0] == '\0' ? mp_const_none :
        mp_obj_new_str(learning->thermal_fit_shot_id,
            strlen(learning->thermal_fit_shot_id)));
    dict_store(fitted, MP_QSTR_fit_recipe_id,
        learning->thermal_fit_recipe_id[0] == '\0' ? mp_const_none :
        mp_obj_new_str(learning->thermal_fit_recipe_id,
            strlen(learning->thermal_fit_recipe_id)));
    dict_store(fitted, MP_QSTR_fit_recipe_revision,
        mp_obj_new_int_from_uint(learning->thermal_fit_recipe_revision));
    dict_store(temperature_learning, MP_QSTR_thermal_model, fitted);
    dict_store(result, MP_QSTR_temperature_learning, temperature_learning);
    mp_obj_t active_model = mp_obj_new_dict(0);
    dict_store(active_model, MP_QSTR_source,
        mp_obj_new_str(status->active_model_source == 2U ? "learned" :
            status->active_model_source == 1U ? "seed" : "unavailable",
            status->active_model_source == 2U ? 7U :
            status->active_model_source == 1U ? 4U : 11U));
    dict_store(active_model, MP_QSTR_heater_gain_c_s,
        mp_obj_new_float((mp_float_t)status->active_heater_gain_micro_c_s /
                         1000000.0f));
    dict_store(active_model, MP_QSTR_heater_delay_ms,
        mp_obj_new_int_from_uint(status->active_heater_delay_ms));
    dict_store(active_model, MP_QSTR_loading,
        mp_obj_new_bool(status->loading_active));
    dict_store(active_model, MP_QSTR_horizon_latched,
        mp_obj_new_bool(status->horizon_latched));
    dict_store(active_model, MP_QSTR_horizon_us,
        mp_obj_new_int_from_ull(status->latched_horizon_us));
    dict_store(result, MP_QSTR_active_thermal_model, active_model);
    return result;
}

static bool brew_config_valid(const coffee_brew_algorithm_config_t *config) {
    if (config == NULL ||
        config->abi_version != COFFEE_BREW_ALGORITHM_ABI_VERSION ||
        config->struct_bytes != sizeof(*config)) return false;
    const float values[] = { config->target_temperature_c, config->kp,
        config->ki, config->kd, config->e_c, config->flow_ml_s };
    for (size_t i = 0; i < sizeof(values) / sizeof(values[0]); ++i) {
        if (!isfinite(values[i])) return false;
    }
    return config->target_temperature_c >= 0.0f &&
        config->target_temperature_c <= 150.0f &&
        config->target_temperature_c + config->e_c <= 150.0f &&
        config->kp >= 0.0f && config->kp <= 5.0f &&
        config->ki >= 0.0f && config->ki <= 2.0f &&
        config->kd >= 0.0f && config->kd <= 120.0f &&
        config->e_c >= 0.0f && config->e_c <= 30.0f &&
        config->flow_ml_s >= 0.1f && config->flow_ml_s <= 20.0f;
}

static void brew_config_from_arg(mp_obj_t object,
                                 coffee_brew_algorithm_config_t *config) {
    if (!mp_obj_is_type(object, &mp_type_bytes))
        mp_raise_TypeError(MP_ERROR_TEXT("brew config must be bytes"));
    mp_buffer_info_t buffer;
    mp_get_buffer_raise(object, &buffer, MP_BUFFER_READ);
    if (buffer.len != sizeof(*config))
        mp_raise_ValueError(MP_ERROR_TEXT("brew config ABI size is invalid"));
    memcpy(config, buffer.buf, sizeof(*config));
    if (!brew_config_valid(config))
        mp_raise_ValueError(MP_ERROR_TEXT("brew config values are invalid"));
}

static mp_obj_t brew_issue_command(coffee_brew_command_t *command,
                                    uint32_t timeout_ms) {
    /* Commands release the GIL: each caller needs its own detached response.
     * Keep the expanded diagnostic snapshot off the control worker stack. */
    coffee_brew_status_t *status = m_new0(coffee_brew_status_t, 1);
    MP_THREAD_GIL_EXIT();
    coffee_brew_command_result_t result = coffee_brew_runtime_command(
        command, timeout_ms, status);
    MP_THREAD_GIL_ENTER();
    if (result == COFFEE_BREW_RESULT_BUSY) {
        m_del(coffee_brew_status_t, status, 1);
        mp_raise_msg(&mp_type_RuntimeError,
                     MP_ERROR_TEXT("native brew management is busy"));
    }
    if (result == COFFEE_BREW_RESULT_TIMEOUT) {
        m_del(coffee_brew_status_t, status, 1);
        mp_raise_msg(&mp_type_RuntimeError,
                     MP_ERROR_TEXT("native brew management timed out"));
    }
    if (result == COFFEE_BREW_RESULT_UNAVAILABLE) {
        m_del(coffee_brew_status_t, status, 1);
        mp_raise_msg(&mp_type_RuntimeError,
                     MP_ERROR_TEXT("native brew task is unavailable"));
    }
    mp_obj_t response = brew_status_object(status);
    m_del(coffee_brew_status_t, status, 1);
    return response;
}

static mp_obj_t coffee_uart_brew_replace(size_t n_args, const mp_obj_t *args) {
    if (n_args < 2 || n_args > 3)
        mp_raise_TypeError(MP_ERROR_TEXT("brew_replace expects config bytes, timeout_ms, and optional from_sd"));
    coffee_brew_command_t command = {0};
    command.kind = COFFEE_BREW_CMD_REPLACE;
    if (n_args >= 3) {
        if (!mp_obj_is_bool(args[2]))
            mp_raise_TypeError(MP_ERROR_TEXT("from_sd must be bool"));
        command.module_from_sd = args[2] == mp_const_true;
    }
    brew_config_from_arg(args[0], &command.config);
    uint32_t timeout = control_integer(args[1], 1, 30000,
        "brew command timeout is out of range");
    return brew_issue_command(&command, timeout);
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(coffee_uart_brew_replace_obj, 2, 3,
                                           coffee_uart_brew_replace);

static mp_obj_t coffee_uart_brew_configure(size_t n_args, const mp_obj_t *args) {
    if (n_args != 2)
        mp_raise_TypeError(MP_ERROR_TEXT("brew_configure expects config bytes and timeout_ms"));
    coffee_brew_command_t command = {0};
    command.kind = COFFEE_BREW_CMD_CONFIGURE;
    brew_config_from_arg(args[0], &command.config);
    uint32_t timeout = control_integer(args[1], 1, 30000,
        "brew command timeout is out of range");
    return brew_issue_command(&command, timeout);
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(coffee_uart_brew_configure_obj, 2, 2,
                                           coffee_uart_brew_configure);

static mp_obj_t coffee_uart_brew_steam_configure(size_t n_args,
                                                 const mp_obj_t *args) {
    if (n_args != 4)
        mp_raise_TypeError(MP_ERROR_TEXT(
            "brew_steam_configure expects config bytes, brew enabled, steam enabled, and timeout_ms"));
    if ((args[1] != mp_const_true && args[1] != mp_const_false) ||
        (args[2] != mp_const_true && args[2] != mp_const_false))
        mp_raise_ValueError(MP_ERROR_TEXT("override enable flags must be boolean"));
    coffee_brew_command_t command = {0};
    command.kind = COFFEE_BREW_CMD_STEAM_CONFIGURE;
    brew_config_from_arg(args[0], &command.config);
    command.brew_enabled = args[1] == mp_const_true ? 1U : 0U;
    command.steam_enabled = args[2] == mp_const_true ? 1U : 0U;
    uint32_t timeout = control_integer(args[3], 1, 30000,
        "brew command timeout is out of range");
    return brew_issue_command(&command, timeout);
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(
    coffee_uart_brew_steam_configure_obj, 4, 4,
    coffee_uart_brew_steam_configure);

static mp_obj_t coffee_uart_brew_preheat_configure(size_t n_args,
                                                    const mp_obj_t *args) {
    if (n_args != 3)
        mp_raise_TypeError(MP_ERROR_TEXT(
            "brew_preheat_configure expects config bytes, preheat enabled, and timeout_ms"));
    if (args[1] != mp_const_true && args[1] != mp_const_false)
        mp_raise_ValueError(MP_ERROR_TEXT("preheat enabled must be boolean"));
    coffee_brew_command_t command = {0};
    command.kind = COFFEE_BREW_CMD_PREHEAT_CONFIGURE;
    brew_config_from_arg(args[0], &command.config);
    command.preheat_enabled = args[1] == mp_const_true ? 1U : 0U;
    uint32_t timeout = control_integer(args[2], 1, 30000,
        "brew command timeout is out of range");
    return brew_issue_command(&command, timeout);
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(
    coffee_uart_brew_preheat_configure_obj, 3, 3,
    coffee_uart_brew_preheat_configure);

static mp_obj_t coffee_uart_brew_arm(size_t n_args, const mp_obj_t *args) {
    if (n_args != 3)
        mp_raise_TypeError(MP_ERROR_TEXT("brew_arm expects session_id, owner_id, and timeout_ms"));
    coffee_brew_command_t command = {0};
    command.kind = COFFEE_BREW_CMD_ARM;
    copy_text_arg(command.session_id, sizeof(command.session_id), args[0], false);
    if (args[1] == mp_const_true || args[1] == mp_const_false) {
        mp_raise_ValueError(MP_ERROR_TEXT("control values must be integers"));
    }
    mp_int_t owner_id = mp_obj_get_int(args[1]);
    if (owner_id != (mp_int_t)COFFEE_BREW_OWNER_ID)
        mp_raise_ValueError(MP_ERROR_TEXT("brew owner id is invalid"));
    command.owner_id = COFFEE_BREW_OWNER_ID;
    uint32_t timeout = control_integer(args[2], 1, 30000,
        "brew command timeout is out of range");
    return brew_issue_command(&command, timeout);
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(coffee_uart_brew_arm_obj, 3, 3,
                                           coffee_uart_brew_arm);

static mp_obj_t coffee_uart_brew_output_stop(size_t n_args, const mp_obj_t *args) {
    (void)n_args;
    coffee_brew_command_t command = {0};
    command.kind = COFFEE_BREW_CMD_OUTPUT_STOP;
    command.stop_enabled = mp_obj_is_true(args[0]);
    if (command.stop_enabled)
        copy_text_arg(command.stop_shot_id, sizeof(command.stop_shot_id), args[1], false);
    command.stop_run_generation = control_integer(args[2], 0, UINT32_MAX,
        "run_generation is out of range");
    command.stop_lifecycle_epoch = control_integer(args[3], 0, UINT32_MAX,
        "lifecycle_epoch is out of range");
    command.stop_runout_cg = control_integer(args[4], 0, 1000,
        "runout is out of range");
    command.stop_delay_ms = control_integer(args[5], 0, 5000,
        "delay is out of range");
    if (args[6] == mp_const_true || args[6] == mp_const_false)
        mp_raise_ValueError(MP_ERROR_TEXT("learned correction must be an integer"));
    mp_int_t correction = mp_obj_get_int(args[6]);
    if (correction < -1000 || correction > 1000)
        mp_raise_ValueError(MP_ERROR_TEXT("learned correction is out of range"));
    command.stop_learned_correction_cg = correction;
    command.stop_scale_generation = control_integer(args[7], 0, UINT32_MAX,
        "scale generation is out of range");
    command.stop_connection_generation = control_integer(args[8], 0, UINT32_MAX,
        "connection generation is out of range");
    command.stop_target_cg = control_integer(args[9], 0, INT32_MAX,
        "target is out of range");
    const uint32_t timeout = control_integer(args[10], 1, 30000,
        "brew command timeout is out of range");
    return brew_issue_command(&command, timeout);
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(coffee_uart_brew_output_stop_obj,
                                           11, 11, coffee_uart_brew_output_stop);

static mp_obj_t coffee_uart_brew_weight_stop(size_t n_args,
                                              const mp_obj_t *args) {
    if (n_args != 5)
        mp_raise_TypeError(MP_ERROR_TEXT(
            "brew_weight_stop expects session_id, shot_id, run_generation, lifecycle_epoch, timeout_ms"));
    coffee_brew_command_t command = {0};
    command.kind = COFFEE_BREW_CMD_WEIGHT_STOP;
    command.owner_id = COFFEE_BREW_OWNER_ID;
    copy_text_arg(command.session_id, sizeof(command.session_id), args[0], false);
    copy_text_arg(command.stop_shot_id, sizeof(command.stop_shot_id),
                  args[1], false);
    command.stop_run_generation = control_integer(args[2], 1, UINT32_MAX,
        "run_generation is out of range");
    command.stop_lifecycle_epoch = control_integer(args[3], 1, UINT32_MAX,
        "lifecycle_epoch is out of range");
    uint32_t timeout = control_integer(args[4], 1, 30000,
        "brew command timeout is out of range");
    return brew_issue_command(&command, timeout);
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(coffee_uart_brew_weight_stop_obj,
                                           5, 5,
                                           coffee_uart_brew_weight_stop);

static mp_obj_t coffee_uart_brew_disarm(mp_obj_t timeout_object) {
    coffee_brew_command_t command = {0};
    command.kind = COFFEE_BREW_CMD_DISARM;
    uint32_t timeout = control_integer(timeout_object, 1, 30000,
        "brew command timeout is out of range");
    return brew_issue_command(&command, timeout);
}
static MP_DEFINE_CONST_FUN_OBJ_1(coffee_uart_brew_disarm_obj,
                                 coffee_uart_brew_disarm);

static mp_obj_t coffee_uart_brew_unload(mp_obj_t timeout_object) {
    coffee_brew_command_t command = {0};
    command.kind = COFFEE_BREW_CMD_UNLOAD;
    uint32_t timeout = control_integer(timeout_object, 1, 30000,
        "brew command timeout is out of range");
    return brew_issue_command(&command, timeout);
}
static MP_DEFINE_CONST_FUN_OBJ_1(coffee_uart_brew_unload_obj,
                                 coffee_uart_brew_unload);

static mp_obj_t coffee_uart_brew_update_begin(mp_obj_t timeout_object) {
    coffee_brew_command_t command = {0};
    command.kind = COFFEE_BREW_CMD_UPDATE_BEGIN;
    uint32_t timeout = control_integer(timeout_object, 1, 30000,
        "brew command timeout is out of range");
    return brew_issue_command(&command, timeout);
}
static MP_DEFINE_CONST_FUN_OBJ_1(coffee_uart_brew_update_begin_obj,
                                 coffee_uart_brew_update_begin);

static bool brew_update_token_valid(uint32_t token) {
    coffee_brew_status_t status = {0};
    coffee_brew_runtime_status(&status);
    return token != 0 && status.update_token == token &&
        status.update_reserved &&
        !status.loaded && !status.armed && !status.engaged;
}

static mp_obj_t coffee_uart_brew_update_end(mp_obj_t token_object) {
    uint32_t token = control_integer(token_object, 1, INT32_MAX,
        "brew update token is invalid");
    if (!brew_update_token_valid(token))
        mp_raise_ValueError(MP_ERROR_TEXT("brew update reservation is stale"));
    coffee_brew_command_t command = {0};
    command.kind = COFFEE_BREW_CMD_UPDATE_END;
    return brew_issue_command(&command, COFFEE_BREW_COMMAND_WAIT_MS);
}
static MP_DEFINE_CONST_FUN_OBJ_1(coffee_uart_brew_update_end_obj,
                                 coffee_uart_brew_update_end);

static mp_obj_t coffee_uart_brew_asset_prepare(void) {
    int result = coffee_data_plane_brew_asset_prepare();
    mp_obj_t output = mp_obj_new_dict(0);
    const char *state = result == 1 ? "present" : result == 0 ? "missing" :
        result == -2 ? "not_ready" : result == -3 ? "busy" : "error";
    dict_store(output, MP_QSTR_state, mp_obj_new_str(state, strlen(state)));
    return output;
}
static MP_DEFINE_CONST_FUN_OBJ_0(coffee_uart_brew_asset_prepare_obj,
                                 coffee_uart_brew_asset_prepare);

static mp_obj_t coffee_uart_brew_asset_begin(size_t n_args,
                                              const mp_obj_t *args) {
    if (n_args != 3)
        mp_raise_TypeError(MP_ERROR_TEXT("brew_asset_begin expects token, size, and SHA-256"));
    uint32_t token = control_integer(args[0], 1, INT32_MAX,
        "brew update token is invalid");
    uint32_t size = control_integer(args[1], 1, 256U * 1024U,
        "brew asset size is out of range");
    char digest[65];
    copy_text_arg(digest, sizeof(digest), args[2], false);
    if (!brew_update_token_valid(token) ||
        !coffee_data_plane_brew_asset_begin(token, size, digest))
        mp_raise_msg(&mp_type_RuntimeError,
                     MP_ERROR_TEXT("brew asset write could not begin"));
    return mp_const_true;
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(coffee_uart_brew_asset_begin_obj, 3, 3,
                                           coffee_uart_brew_asset_begin);

static mp_obj_t coffee_uart_brew_asset_write(size_t n_args,
                                              const mp_obj_t *args) {
    if (n_args != 3)
        mp_raise_TypeError(MP_ERROR_TEXT("brew_asset_write expects token, offset, and bytes"));
    uint32_t token = control_integer(args[0], 1, INT32_MAX,
        "brew update token is invalid");
    uint32_t offset = control_integer(args[1], 0, 256U * 1024U,
        "brew asset offset is out of range");
    if (!mp_obj_is_type(args[2], &mp_type_bytes))
        mp_raise_TypeError(MP_ERROR_TEXT("brew asset chunk must be bytes"));
    mp_buffer_info_t buffer;
    mp_get_buffer_raise(args[2], &buffer, MP_BUFFER_READ);
    if (!brew_update_token_valid(token) ||
        !coffee_data_plane_brew_asset_write(token, offset,
            (const uint8_t *)buffer.buf, buffer.len))
        mp_raise_msg(&mp_type_RuntimeError,
                     MP_ERROR_TEXT("brew asset chunk was rejected"));
    return mp_obj_new_int_from_uint(offset + buffer.len);
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(coffee_uart_brew_asset_write_obj, 3, 3,
                                           coffee_uart_brew_asset_write);

static mp_obj_t coffee_uart_brew_asset_commit(mp_obj_t token_object) {
    uint32_t token = control_integer(token_object, 1, INT32_MAX,
        "brew update token is invalid");
    if (!brew_update_token_valid(token) ||
        !coffee_data_plane_brew_asset_commit(token))
        mp_raise_msg(&mp_type_RuntimeError,
                     MP_ERROR_TEXT("brew asset verification or install failed"));
    return mp_const_true;
}
static MP_DEFINE_CONST_FUN_OBJ_1(coffee_uart_brew_asset_commit_obj,
                                 coffee_uart_brew_asset_commit);

static mp_obj_t coffee_uart_brew_asset_abort(mp_obj_t token_object) {
    uint32_t token = control_integer(token_object, 1, INT32_MAX,
        "brew update token is invalid");
    if (!brew_update_token_valid(token))
        mp_raise_ValueError(MP_ERROR_TEXT("brew update reservation is stale"));
    coffee_data_plane_brew_asset_abort(token);
    return mp_const_true;
}
static MP_DEFINE_CONST_FUN_OBJ_1(coffee_uart_brew_asset_abort_obj,
                                 coffee_uart_brew_asset_abort);

static mp_obj_t coffee_uart_brew_revoke(size_t n_args, const mp_obj_t *args) {
    char session_id[COFFEE_CONTROL_SESSION_ID_BYTES];
    char reason[48] = "explicit_revoke";
    char source[64] = "coffee_uart.brew_revoke";
    copy_text_arg(session_id, sizeof(session_id), args[0], false);
    if (n_args > 1) copy_text_arg(reason, sizeof(reason), args[1], false);
    if (n_args > 2) copy_text_arg(source, sizeof(source), args[2], false);
    MP_THREAD_GIL_EXIT();
    coffee_brew_runtime_revoke(session_id, reason, source);
    MP_THREAD_GIL_ENTER();
    return mp_const_true;
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(coffee_uart_brew_revoke_obj, 1, 3,
                                 coffee_uart_brew_revoke);

static mp_obj_t coffee_uart_brew_status(void) {
    /* This read and its boxing retain the GIL, so polling can reuse storage. */
    coffee_brew_runtime_status(&s_brew_query_snapshot);
    return brew_status_object(&s_brew_query_snapshot);
}
