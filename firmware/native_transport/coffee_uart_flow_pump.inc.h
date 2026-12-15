static const char *pump_strength_readiness_name(uint8_t readiness) {
    switch (readiness) {
        case COFFEE_PUMP_STRENGTH_WAITING: return "waiting";
        case COFFEE_PUMP_STRENGTH_READY: return "ready";
        case COFFEE_PUMP_STRENGTH_ERROR: return "error";
        default: return "unavailable";
    }
}

static const char *pump_startup_calibration_state_name(uint8_t state) {
    switch (state) {
        case COFFEE_PUMP_STARTUP_CALIBRATION_DEFERRED: return "deferred";
        case COFFEE_PUMP_STARTUP_CALIBRATION_PRIMING: return "priming";
        case COFFEE_PUMP_STARTUP_CALIBRATION_RESETTING: return "resetting";
        case COFFEE_PUMP_STARTUP_CALIBRATION_VERIFYING: return "verifying";
        case COFFEE_PUMP_STARTUP_CALIBRATION_RETRY_WAIT: return "retry_wait";
        case COFFEE_PUMP_STARTUP_CALIBRATION_READY: return "ready";
        default: return "waiting";
    }
}

static const char *pump_strength_interface_name(uint8_t mode) {
    switch (mode) {
        case COFFEE_PUMP_INTERFACE_I2C: return "i2c";
        case COFFEE_PUMP_INTERFACE_UART: return "uart";
        case COFFEE_PUMP_INTERFACE_MIGRATION_UNKNOWN:
            return "migration_unknown";
        default: return "unknown";
    }
}

static const char *pump_flow_state_name(uint8_t state) {
    switch (state) {
        case COFFEE_PUMP_FLOW_WAITING_FOR_SHOT: return "waiting_for_shot";
        case COFFEE_PUMP_FLOW_WAITING_FOR_ONSET: return "waiting_for_first_drop";
        case COFFEE_PUMP_FLOW_WAITING_FOR_DELAY: return "waiting_for_delay";
        case COFFEE_PUMP_FLOW_WAITING_FOR_FLOW: return "waiting_for_flow";
        case COFFEE_PUMP_FLOW_TRACKING: return "tracking";
        case COFFEE_PUMP_FLOW_MANUAL_OVERRIDE: return "manual_override";
        case COFFEE_PUMP_FLOW_SCALE_CHANGED: return "scale_changed";
        case COFFEE_PUMP_FLOW_STALE: return "stale_flow";
        case COFFEE_PUMP_FLOW_AT_LIMIT: return "at_limit";
        case COFFEE_PUMP_FLOW_INVALID_TARGET: return "invalid_target";
        case COFFEE_PUMP_FLOW_CALIBRATION_MISSING:
            return "calibration_missing";
        case COFFEE_PUMP_FLOW_NEXT_SHOT: return "next_shot";
        case COFFEE_PUMP_FLOW_RAMPING: return "ramp_up";
        default: return "off";
    }
}

static const char *pump_flow_reason_name(uint8_t reason) {
    switch (reason) {
        case COFFEE_PUMP_FLOW_REASON_WAITING_FOR_SHOT:
            return "waiting_for_shot";
        case COFFEE_PUMP_FLOW_REASON_WAITING_FOR_ONSET:
            return "waiting_for_first_drop";
        case COFFEE_PUMP_FLOW_REASON_DELAY: return "delay";
        case COFFEE_PUMP_FLOW_REASON_SCALE_FLOW_UNAVAILABLE:
            return "scale_flow_unavailable";
        case COFFEE_PUMP_FLOW_REASON_STALE_FLOW: return "stale_flow";
        case COFFEE_PUMP_FLOW_REASON_INVALID_FLOW: return "invalid_flow";
        case COFFEE_PUMP_FLOW_REASON_SCALE_EPOCH_CHANGED:
            return "scale_epoch_changed";
        case COFFEE_PUMP_FLOW_REASON_MANUAL_OVERRIDE:
            return "manual_override";
        case COFFEE_PUMP_FLOW_REASON_INVALID_TARGET: return "invalid_target";
        case COFFEE_PUMP_FLOW_REASON_POWER_BOUND: return "power_bound";
        case COFFEE_PUMP_FLOW_REASON_NEXT_SHOT: return "next_shot";
        case COFFEE_PUMP_FLOW_REASON_PRESSURE_CEILING:
            return "pressure_ceiling";
        case COFFEE_PUMP_FLOW_REASON_CALIBRATION_MISSING:
            return "calibration_missing";
        case COFFEE_PUMP_FLOW_REASON_PRESSURE_STALE:
            return "pressure_stale";
        case COFFEE_PUMP_FLOW_REASON_DISABLED: return "disabled";
        default: return "none";
    }
}

static mp_obj_t coffee_uart_flow_settings_dict(
    const coffee_pump_flow_settings_t *settings) {
    mp_obj_t result = mp_obj_new_dict(0);
    dict_store(result, MP_QSTR_enabled,
        mp_obj_new_bool(settings->enabled != 0));
    dict_store(result, MP_QSTR_delay_ms,
        mp_obj_new_int_from_uint(settings->delay_ms));
    dict_store(result, MP_QSTR_drive_exponent,
        mp_obj_new_float(settings->drive_exponent));
    dict_store(result, MP_QSTR_pressure_coefficient_per_bar,
        mp_obj_new_float(settings->pressure_coefficient_per_bar));
    dict_store(result, MP_QSTR_delay_learning_rate,
        mp_obj_new_float(settings->delay_learning_rate));
    dict_store(result, MP_QSTR_log_flow_observation_noise_sd,
        mp_obj_new_float(settings->log_flow_observation_noise_sd));
    dict_store(result, MP_QSTR_learning_window_shots,
        mp_obj_new_int_from_uint(settings->learning_window_shots));
    dict_store(result, MP_QSTR_max_pressure_mbar,
        mp_obj_new_int_from_uint(settings->max_pressure_mbar));
    dict_store(result, MP_QSTR_handoff_pressure_mbar,
        mp_obj_new_int_from_uint(settings->handoff_pressure_mbar));
    return result;
}

static mp_obj_t coffee_uart_flow_learning_dict(
    const coffee_pump_flow_learning_state_t *learning) {
    mp_obj_t result = mp_obj_new_dict(0);
    mp_obj_t evidence_items[COFFEE_PUMP_FLOW_DELAY_CANDIDATES] = {};
    float total_weight = 0.0f;
    float best_weight = 0.0f;
    uint8_t best_index = 0U;
    for (uint8_t index = 0; index < COFFEE_PUMP_FLOW_DELAY_CANDIDATES;
         ++index) {
        const float weight = expf(learning->delay_log_evidence[index]);
        total_weight += weight;
        if (weight > best_weight) {
            best_weight = weight;
            best_index = index;
        }
        evidence_items[index] = mp_obj_new_float(
            learning->delay_log_evidence[index]);
    }
    dict_store(result, MP_QSTR_valid, mp_obj_new_bool(learning->valid != 0));
    dict_store(result, MP_QSTR_independent_observations,
        mp_obj_new_int_from_uint(learning->independent_observations));
    dict_store(result, MP_QSTR_delay_observations,
        mp_obj_new_int_from_uint(learning->delay_observations));
    dict_store(result, MP_QSTR_completed_shots,
        mp_obj_new_int_from_uint(learning->completed_shots));
    dict_store(result, MP_QSTR_mean_drive_exponent,
        mp_obj_new_float(learning->mean_drive_exponent));
    dict_store(result, MP_QSTR_mean_pressure_coefficient_per_bar,
        mp_obj_new_float(learning->mean_pressure_coefficient_per_bar));
    dict_store(result, MP_QSTR_delay_ms,
        mp_obj_new_int_from_uint(learning->delay_ms));
    dict_store(result, MP_QSTR_covariance_nn,
        mp_obj_new_float(learning->covariance_nn));
    dict_store(result, MP_QSTR_covariance_nk,
        mp_obj_new_float(learning->covariance_nk));
    dict_store(result, MP_QSTR_covariance_kk,
        mp_obj_new_float(learning->covariance_kk));
    dict_store(result, MP_QSTR_delay_candidate_confidence,
        mp_obj_new_float(total_weight > 0.0f ? best_weight / total_weight : 0.0f));
    dict_store(result, MP_QSTR_delay_candidate_ms,
        mp_obj_new_int_from_uint((uint32_t)best_index * 250U));
    dict_store(result, MP_QSTR_delay_log_evidence,
        mp_obj_new_tuple(COFFEE_PUMP_FLOW_DELAY_CANDIDATES, evidence_items));
    return result;
}

static const char *preinfusion_phase_name(uint8_t phase) {
    switch (phase) {
        case COFFEE_PREINFUSION_ACQUIRING_PRESSURE:
            return "acquiring_pressure";
        case COFFEE_PREINFUSION_BLOOM: return "bloom";
        case COFFEE_PREINFUSION_PRESSURIZED_BLOOM:
            return "pressurized_bloom";
        case COFFEE_PREINFUSION_BREWING: return "brewing";
        case COFFEE_PREINFUSION_FAILED: return "failed";
        default: return "off";
    }
}

static const char *preinfusion_failure_name(uint8_t reason) {
    switch (reason) {
        case COFFEE_PREINFUSION_FAILURE_PRESSURE_UNAVAILABLE:
            return "pressure_unavailable";
        case COFFEE_PREINFUSION_FAILURE_PRESSURE_TIMEOUT:
            return "pressure_timeout";
        case COFFEE_PREINFUSION_FAILURE_STOP_REQUEST:
            return "stop_request_failed";
        case COFFEE_PREINFUSION_FAILURE_CONTROL_CONFLICT:
            return "control_owner_conflict";
        default: return NULL;
    }
}

static mp_obj_t coffee_uart_pump_strength_status(void) {
    coffee_pump_strength_status_t pump_status = {};
    if (!coffee_data_plane_pump_strength_status(&pump_status))
        return mp_const_none;
    const coffee_pump_strength_status_t *pump = &pump_status;
    mp_obj_t result = mp_obj_new_dict(92);
    dict_store(result, MP_QSTR_idle_generation,
        mp_obj_new_int_from_uint(pump->idle_generation));
    dict_store(result, MP_QSTR_desired_generation,
        mp_obj_new_int_from_uint(pump->desired_generation));
    dict_store(result, MP_QSTR_worker_available,
        mp_obj_new_bool(pump->worker_available != 0));
    dict_store(result, MP_QSTR_shot_active,
        mp_obj_new_bool(pump->shot_active != 0));
    dict_store(result, MP_QSTR_shot_id, pump->shot_id[0] == '\0' ?
        mp_const_none : mp_obj_new_str(pump->shot_id, strlen(pump->shot_id)));
    dict_store(result, MP_QSTR_selected_recipe_id,
        pump->selected_recipe_id[0] == '\0' ? mp_const_none :
        mp_obj_new_str(pump->selected_recipe_id,
                       strlen(pump->selected_recipe_id)));
    dict_store(result, MP_QSTR_selected_recipe_revision,
        mp_obj_new_int_from_uint(pump->selected_recipe_revision));
    dict_store(result, MP_QSTR_selected_percent,
        mp_obj_new_int_from_uint(pump->selected_percent));
    dict_store(result, MP_QSTR_shot_recipe_percent,
        mp_obj_new_int_from_uint(pump->shot_recipe_percent));
    dict_store(result, MP_QSTR_override_pending,
        mp_obj_new_bool(pump->pending_override != 0));
    dict_store(result, MP_QSTR_pending_percent,
        pump->pending_override ? mp_obj_new_int_from_uint(pump->pending_percent) :
                                mp_const_none);
    dict_store(result, MP_QSTR_pending_recipe_id,
        pump->pending_override ? mp_obj_new_str(pump->pending_recipe_id,
            strlen(pump->pending_recipe_id)) : mp_const_none);
    dict_store(result, MP_QSTR_pending_recipe_revision,
        pump->pending_override ?
            mp_obj_new_int_from_uint(pump->pending_recipe_revision) :
            mp_const_none);
    dict_store(result, MP_QSTR_idle_request_valid,
        mp_obj_new_bool(pump->idle_request_valid != 0));
    dict_store(result, MP_QSTR_idle_apply_pending,
        mp_obj_new_bool(pump->idle_apply_pending != 0));
    dict_store(result, MP_QSTR_override_active,
        mp_obj_new_bool(pump->active_override != 0));
    dict_store(result, MP_QSTR_set_ack_uncertain,
        mp_obj_new_bool(pump->set_ack_uncertain != 0));
    dict_store(result, MP_QSTR_recovery_pending,
        mp_obj_new_bool(pump->recovery_pending != 0));
    dict_store(result, MP_QSTR_active_override_percent,
        pump->active_override ?
            mp_obj_new_int_from_uint(pump->active_override_percent) :
            mp_const_none);
    dict_store(result, MP_QSTR_desired_valid,
        mp_obj_new_bool(pump->desired_valid != 0));
    dict_store(result, MP_QSTR_desired_percent,
        pump->desired_valid ? mp_obj_new_int_from_uint(pump->desired_percent) :
                             mp_const_none);
    dict_store(result, MP_QSTR_acknowledged_valid,
        mp_obj_new_bool(pump->acknowledged_valid != 0));
    dict_store(result, MP_QSTR_acknowledged_percent,
        pump->acknowledged_valid ?
            mp_obj_new_int_from_uint(pump->acknowledged_percent) :
            mp_const_none);
    dict_store(result, MP_QSTR_readiness,
        mp_obj_new_str(pump_strength_readiness_name(pump->readiness),
            strlen(pump_strength_readiness_name(pump->readiness))));
    dict_store(result, MP_QSTR_frequency_valid,
        mp_obj_new_bool(pump->frequency_valid != 0));
    dict_store(result, MP_QSTR_frequency_hz,
        pump->frequency_valid ? mp_obj_new_int_from_uint(pump->frequency_hz) :
                               mp_const_none);
    dict_store(result, MP_QSTR_calibration_ready,
        mp_obj_new_bool(pump->calibration_ready != 0));
    dict_store(result, MP_QSTR_startup_calibration_state,
        mp_obj_new_str(pump_startup_calibration_state_name(
            pump->startup_calibration_state),
            strlen(pump_startup_calibration_state_name(
                pump->startup_calibration_state))));
    dict_store(result, MP_QSTR_startup_calibration_valid,
        mp_obj_new_bool(pump->startup_calibration_valid != 0));
    dict_store(result, MP_QSTR_startup_calibration_frequency_valid,
        mp_obj_new_bool(pump->startup_calibration_frequency_valid != 0));
    dict_store(result, MP_QSTR_startup_calibration_frequency_hz,
        pump->startup_calibration_frequency_valid ?
            mp_obj_new_int_from_uint(
                pump->startup_calibration_frequency_hz) : mp_const_none);
    dict_store(result, MP_QSTR_startup_calibration_get_valid,
        mp_obj_new_bool(pump->startup_calibration_get_valid != 0));
    dict_store(result, MP_QSTR_startup_calibration_get_percent,
        pump->startup_calibration_get_valid ?
            mp_obj_new_int_from_uint(pump->startup_calibration_get_percent) :
            mp_const_none);
    dict_store(result, MP_QSTR_startup_calibration_error,
        pump->startup_calibration_error[0] == '\0' ? mp_const_none :
        mp_obj_new_str(pump->startup_calibration_error,
            strlen(pump->startup_calibration_error)));
    dict_store(result, MP_QSTR_reset_once,
        mp_obj_new_bool(pump->reset_once != 0));
    dict_store(result, MP_QSTR_error, pump->error[0] == '\0' ?
        mp_const_none : mp_obj_new_str(pump->error, strlen(pump->error)));
    const coffee_pump_link_status_t *link = &pump->link;
    dict_store(result, MP_QSTR_interface_mode,
        mp_obj_new_str(pump_strength_interface_name(link->interface_mode),
            strlen(pump_strength_interface_name(link->interface_mode))));
    dict_store(result, MP_QSTR_selected_interface_mode,
        mp_obj_new_str(pump_strength_interface_name(
            link->selected_interface_mode),
            strlen(pump_strength_interface_name(
                link->selected_interface_mode))));
    dict_store(result, MP_QSTR_interface_selection_persisted,
        mp_obj_new_bool(link->interface_selection_persisted != 0));
    dict_store(result, MP_QSTR_interface_transition_pending,
        mp_obj_new_bool(link->interface_transition_pending != 0));
    dict_store(result, MP_QSTR_interface_connected,
        mp_obj_new_bool(link->interface_connected != 0));
    dict_store(result, MP_QSTR_interface_migration_ack_uncertain,
        mp_obj_new_bool(link->interface_migration_ack_uncertain != 0));
    dict_store(result, MP_QSTR_interface_error,
        link->interface_error[0] == '\0' ? mp_const_none :
        mp_obj_new_str(link->interface_error, strlen(link->interface_error)));
    dict_store(result, MP_QSTR_i2c_version_transfer_result_valid,
        mp_obj_new_bool(link->i2c_version_transfer_result_valid != 0));
    dict_store(result, MP_QSTR_i2c_version_transfer_result,
        link->i2c_version_transfer_result_valid ?
            mp_obj_new_int(link->i2c_version_transfer_result) : mp_const_none);
    dict_store(result, MP_QSTR_i2c_address_probe_result_valid,
        mp_obj_new_bool(link->i2c_address_probe_result_valid != 0));
    dict_store(result, MP_QSTR_i2c_address_probe_result,
        link->i2c_address_probe_result_valid ?
            mp_obj_new_int(link->i2c_address_probe_result) : mp_const_none);
    dict_store(result, MP_QSTR_i2c_status_discarded_valid,
        mp_obj_new_bool(link->i2c_status_discarded_valid != 0));
    dict_store(result, MP_QSTR_i2c_status_discarded,
        link->i2c_status_discarded_valid ?
            mp_obj_new_int_from_uint(link->i2c_status_discarded) : mp_const_none);
    dict_store(result, MP_QSTR_i2c_status_authoritative_valid,
        mp_obj_new_bool(link->i2c_status_authoritative_valid != 0));
    dict_store(result, MP_QSTR_i2c_status_authoritative,
        link->i2c_status_authoritative_valid ?
            mp_obj_new_int_from_uint(link->i2c_status_authoritative) : mp_const_none);
    dict_store(result, MP_QSTR_i2c_status_rejected_valid,
        mp_obj_new_bool(link->i2c_status_rejected_valid != 0));
    dict_store(result, MP_QSTR_i2c_status_rejected,
        link->i2c_status_rejected_valid ?
            mp_obj_new_int_from_uint(link->i2c_status_rejected) : mp_const_none);
    dict_store(result, MP_QSTR_dimmer_status_valid,
        mp_obj_new_bool(link->dimmer_status_valid != 0));
    dict_store(result, MP_QSTR_dimmer_status,
        link->dimmer_status_valid ? mp_obj_new_int_from_uint(link->dimmer_status) :
                                    mp_const_none);
    dict_store(result, MP_QSTR_dimmer_error_valid,
        mp_obj_new_bool(link->dimmer_error_valid != 0));
    dict_store(result, MP_QSTR_dimmer_error_code,
        link->dimmer_error_valid ?
            mp_obj_new_int_from_uint(link->dimmer_error_code) : mp_const_none);
    dict_store(result, MP_QSTR_dimmer_version_valid,
        mp_obj_new_bool(link->dimmer_version_valid != 0));
    dict_store(result, MP_QSTR_dimmer_version,
        link->dimmer_version_valid ?
            mp_obj_new_int_from_uint(link->dimmer_version) : mp_const_none);
    dict_store(result, MP_QSTR_dimmer_calibration_valid,
        mp_obj_new_bool(link->dimmer_calibration_valid != 0));
    dict_store(result, MP_QSTR_dimmer_calibration_ready,
        link->dimmer_calibration_valid ?
            mp_obj_new_bool(link->dimmer_calibration_ready != 0) : mp_const_none);
    dict_store(result, MP_QSTR_dimmer_level_valid,
        mp_obj_new_bool(link->dimmer_level_valid != 0));
    dict_store(result, MP_QSTR_dimmer_level_percent,
        link->dimmer_level_valid ?
            mp_obj_new_int_from_uint(link->dimmer_level_percent) : mp_const_none);
    dict_store(result, MP_QSTR_power_diag_sampled_us,
        link->power_diag_sampled_us == 0 ? mp_const_none :
            mp_obj_new_int_from_ull(link->power_diag_sampled_us));
    dict_store(result, MP_QSTR_power_diag_valid_mask,
        mp_obj_new_int_from_uint(link->power_diag_valid_mask));
    dict_store(result, MP_QSTR_power_diag_error_mask,
        mp_obj_new_int_from_uint(link->power_diag_error_mask));
    dict_store(result, MP_QSTR_power_bus_en_latch,
        (link->power_diag_valid_mask & COFFEE_PUMP_POWER_DIAG_BUS_EN_VALID) != 0 ?
            mp_obj_new_bool(link->power_bus_en_latch != 0) : mp_const_none);
    dict_store(result, MP_QSTR_power_battery_present,
        (link->power_diag_valid_mask &
            COFFEE_PUMP_POWER_DIAG_BATTERY_VBUS_VALID) != 0 ?
            mp_obj_new_bool(link->power_battery_present != 0) : mp_const_none);
    dict_store(result, MP_QSTR_power_vbus_present,
        (link->power_diag_valid_mask &
            COFFEE_PUMP_POWER_DIAG_BATTERY_VBUS_VALID) != 0 ?
            mp_obj_new_bool(link->power_vbus_present != 0) : mp_const_none);
    dict_store(result, MP_QSTR_power_ts_raw,
        (link->power_diag_valid_mask & COFFEE_PUMP_POWER_DIAG_TS_VALID) != 0 ?
            mp_obj_new_int_from_uint(link->power_ts_raw) : mp_const_none);
    dict_store(result, MP_QSTR_power_ts_millivolts,
        (link->power_diag_valid_mask & COFFEE_PUMP_POWER_DIAG_TS_VALID) != 0 ?
            mp_obj_new_int_from_uint(link->power_ts_millivolts) : mp_const_none);
    dict_store(result, MP_QSTR_flow_enabled,
        mp_obj_new_bool(pump->flow_enabled != 0));
    dict_store(result, MP_QSTR_flow_delay_ms,
        mp_obj_new_int_from_uint(pump->flow_delay_ms));
    dict_store(result, MP_QSTR_flow_revision,
        mp_obj_new_int_from_uint(pump->flow_revision));
    dict_store(result, MP_QSTR_flow_shot_revision,
        mp_obj_new_int_from_uint(pump->flow_shot_revision));
    dict_store(result, MP_QSTR_flow_model_revision,
        mp_obj_new_int_from_uint(pump->flow_model_revision));
    dict_store(result, MP_QSTR_flow_model_flow_valid,
        mp_obj_new_bool(pump->flow_model_flow_valid != 0));
    dict_store(result, MP_QSTR_flow_model_pressure_valid,
        mp_obj_new_bool(pump->flow_model_pressure_valid != 0));
    dict_store(result, MP_QSTR_flow_ramp_complete,
        mp_obj_new_bool(pump->flow_ramp_complete != 0));
    dict_store(result, MP_QSTR_flow_pressure_limited,
        mp_obj_new_bool(pump->flow_pressure_limited != 0));
    dict_store(result, MP_QSTR_flow_effective_pressure_limit_mbar,
        mp_obj_new_int_from_uint(
            pump->flow_effective_pressure_limit_mbar));
    dict_store(result, MP_QSTR_flow_estimated_opv_mbar,
        mp_obj_new_int_from_uint(pump->flow_estimated_opv_mbar));
    dict_store(result, MP_QSTR_flow_shot_enabled,
        mp_obj_new_bool(pump->flow_shot_enabled != 0));
    dict_store(result, MP_QSTR_flow_shot_delay_ms,
        mp_obj_new_int_from_uint(pump->flow_shot_delay_ms));
    dict_store(result, MP_QSTR_flow_change_pending,
        mp_obj_new_bool(pump->flow_change_pending != 0));
    dict_store(result, MP_QSTR_flow_state,
        mp_obj_new_str(pump_flow_state_name(pump->flow_state),
            strlen(pump_flow_state_name(pump->flow_state))));
    dict_store(result, MP_QSTR_flow_reason,
        mp_obj_new_str(pump_flow_reason_name(pump->flow_reason),
            strlen(pump_flow_reason_name(pump->flow_reason))));
    dict_store(result, MP_QSTR_flow_target_valid,
        mp_obj_new_bool(pump->flow_target_valid != 0));
    dict_store(result, MP_QSTR_flow_target_output_g,
        pump->flow_target_valid ? mp_obj_new_float(pump->flow_target_output_g) :
                                 mp_const_none);
    dict_store(result, MP_QSTR_flow_target_time_s,
        pump->flow_target_valid ? mp_obj_new_float(pump->flow_target_time_s) :
                                 mp_const_none);
    dict_store(result, MP_QSTR_flow_target_g_s,
        pump->flow_target_valid ? mp_obj_new_float(pump->flow_target_g_s) :
                                 mp_const_none);
    dict_store(result, MP_QSTR_flow_observed_valid,
        mp_obj_new_bool(pump->flow_observed_valid != 0));
    dict_store(result, MP_QSTR_flow_observed_g_s,
        pump->flow_observed_valid ? mp_obj_new_float(pump->flow_observed_g_s) :
                                   mp_const_none);
    dict_store(result, MP_QSTR_flow_prediction_valid,
        mp_obj_new_bool(pump->flow_prediction_valid != 0));
    dict_store(result, MP_QSTR_flow_predicted_g_s,
        pump->flow_prediction_valid ? mp_obj_new_float(pump->flow_predicted_g_s) :
                                     mp_const_none);
    dict_store(result, MP_QSTR_flow_target_drive_percent,
        pump->flow_prediction_valid ?
            mp_obj_new_float(pump->flow_target_drive_percent) : mp_const_none);
    dict_store(result, MP_QSTR_flow_sample_received_us,
        pump->flow_sample_received_us != 0 ?
            mp_obj_new_int_from_ull(pump->flow_sample_received_us) :
            mp_const_none);
    dict_store(result, MP_QSTR_flow_effective_percent,
        mp_obj_new_float(pump->flow_effective_percent));
    dict_store(result, MP_QSTR_flow_pressure_inhibited,
        mp_obj_new_bool(pump->flow_pressure_inhibited != 0));
    dict_store(result, MP_QSTR_flow_settings,
        coffee_uart_flow_settings_dict(&pump->flow_settings));
    dict_store(result, MP_QSTR_flow_shot_settings,
        pump->shot_active ?
            coffee_uart_flow_settings_dict(&pump->flow_shot_settings) :
            mp_const_none);
    dict_store(result, MP_QSTR_flow_learning_state,
        coffee_uart_flow_learning_dict(&pump->flow_learning_state));
    dict_store(result, MP_QSTR_flow_learning_completed_shot_id,
        pump->flow_learning_completed_shot_id[0] == '\0' ? mp_const_none :
            mp_obj_new_str(pump->flow_learning_completed_shot_id,
                strlen(pump->flow_learning_completed_shot_id)));
    dict_store(result, MP_QSTR_flow_learning_completed_revision,
        pump->flow_learning_completed_shot_id[0] == '\0' ? mp_const_none :
            mp_obj_new_int_from_uint(
                pump->flow_learning_completed_revision));
    dict_store(result, MP_QSTR_preinfusion_enabled,
        mp_obj_new_bool(pump->preinfusion_enabled != 0));
    dict_store(result, MP_QSTR_preinfusion_pressure_timeout_s,
        mp_obj_new_int((int)coffee_victoria_acquisition_abort.value));
    const char *preinfusion_phase =
        preinfusion_phase_name(pump->preinfusion_phase);
    dict_store(result, MP_QSTR_preinfusion_phase,
        mp_obj_new_str(preinfusion_phase, strlen(preinfusion_phase)));
    const char *preinfusion_failure =
        preinfusion_failure_name(pump->preinfusion_failure_reason);
    dict_store(result, MP_QSTR_preinfusion_failure_reason,
        preinfusion_failure == NULL ? mp_const_none :
        mp_obj_new_str(preinfusion_failure, strlen(preinfusion_failure)));
    dict_store(result, MP_QSTR_preinfusion_stop_request_failed,
        mp_obj_new_bool(pump->preinfusion_stop_request_failed != 0));
    dict_store(result, MP_QSTR_preinfusion_start_percent,
        mp_obj_new_int_from_uint(pump->preinfusion_start_percent));
    dict_store(result, MP_QSTR_preinfusion_target_pressure_mbar,
        mp_obj_new_int_from_uint(pump->preinfusion_target_pressure_mbar));
    dict_store(result, MP_QSTR_preinfusion_acquisition_deadline_us,
        pump->preinfusion_acquisition_deadline_us != 0 ?
        mp_obj_new_int_from_ull(pump->preinfusion_acquisition_deadline_us) :
        mp_const_none);
    dict_store(result, MP_QSTR_bloom_start_us,
        pump->bloom_start_us != 0 ?
        mp_obj_new_int_from_ull(pump->bloom_start_us) : mp_const_none);
    dict_store(result, MP_QSTR_bloom_end_us,
        pump->bloom_end_us != 0 ?
        mp_obj_new_int_from_ull(pump->bloom_end_us) : mp_const_none);
    dict_store(result, MP_QSTR_normal_brew_start_us,
        pump->normal_brew_start_us != 0 ?
        mp_obj_new_int_from_ull(pump->normal_brew_start_us) : mp_const_none);
    dict_store(result, MP_QSTR_flow_at_limit,
        mp_obj_new_bool(pump->flow_at_limit != 0));
    return result;
}
static MP_DEFINE_CONST_FUN_OBJ_0(coffee_uart_pump_strength_status_obj,
                                 coffee_uart_pump_strength_status);

static mp_obj_t coffee_uart_pressure_status(void) {
    coffee_pressure_status_t pressure = {};
    if (!coffee_data_plane_pressure_status(&pressure)) return mp_const_none;
    const char *state = pressure.state == COFFEE_PRESSURE_STATE_CONNECTING ?
        "connecting" : pressure.state == COFFEE_PRESSURE_STATE_CONNECTED ?
        "connected" : pressure.state == COFFEE_PRESSURE_STATE_STALE ?
        "stale" : pressure.state == COFFEE_PRESSURE_STATE_FAULT ?
        "fault" : pressure.state == COFFEE_PRESSURE_STATE_SUSPENDED ?
        "suspended" : "unavailable";
    mp_obj_t result = mp_obj_new_dict(28);
    dict_store(result, MP_QSTR_state, mp_obj_new_str(state, strlen(state)));
    dict_store(result, MP_QSTR_bus_available,
        mp_obj_new_bool(pressure.bus_available != 0));
    dict_store(result, MP_QSTR_connected,
        mp_obj_new_bool(pressure.connected != 0));
    dict_store(result, MP_QSTR_sample_valid,
        mp_obj_new_bool(pressure.sample_valid != 0));
    dict_store(result, MP_QSTR_sample_fresh,
        mp_obj_new_bool(pressure.sample_fresh != 0));
    dict_store(result, MP_QSTR_sample_age_ms,
        pressure.sample_age_ms != UINT32_MAX ?
            mp_obj_new_int_from_uint(pressure.sample_age_ms) : mp_const_none);
    dict_store(result, MP_QSTR_sample_received_us,
        pressure.has_sample ? mp_obj_new_int_from_ull(pressure.received_us) :
                              mp_const_none);
    dict_store(result, MP_QSTR_quality_received_us,
        pressure.quality_received_us != 0 ?
            mp_obj_new_int_from_ull(pressure.quality_received_us) :
            mp_const_none);
    dict_store(result, MP_QSTR_sequence,
        mp_obj_new_int_from_uint(pressure.sequence));
    dict_store(result, MP_QSTR_sample_sequence,
        mp_obj_new_int_from_uint(pressure.sample_sequence));
    dict_store(result, MP_QSTR_generation,
        mp_obj_new_int_from_uint(pressure.generation));
    dict_store(result, MP_QSTR_adc_code,
        pressure.has_sample ? mp_obj_new_int(pressure.adc_code) : mp_const_none);
    dict_store(result, MP_QSTR_sensor_voltage_uv,
        pressure.has_sample ? mp_obj_new_int(pressure.sensor_voltage_uv) :
                              mp_const_none);
    dict_store(result, MP_QSTR_sensor_voltage_v,
        pressure.has_sample ? mp_obj_new_float(
            (float)pressure.sensor_voltage_uv / 1000000.0f) : mp_const_none);
    dict_store(result, MP_QSTR_raw_pressure_millibar,
        pressure.has_sample ? mp_obj_new_int(pressure.raw_pressure_millibar) :
                              mp_const_none);
    dict_store(result, MP_QSTR_raw_pressure_bar,
        pressure.has_sample ? mp_obj_new_float(
            (float)pressure.raw_pressure_millibar / 1000.0f) : mp_const_none);
    dict_store(result, MP_QSTR_filtered_pressure_millibar,
        pressure.has_filtered_pressure ?
            mp_obj_new_int(pressure.filtered_pressure_millibar) : mp_const_none);
    dict_store(result, MP_QSTR_filtered_pressure_bar,
        pressure.has_filtered_pressure && pressure.sample_fresh ?
            mp_obj_new_float(
                (float)pressure.filtered_pressure_millibar / 1000.0f) :
            mp_const_none);
    dict_store(result, MP_QSTR_quality_flags,
        mp_obj_new_int_from_uint(pressure.quality_flags));
    const coffee_pressure_i2c_diagnostics_t *i2c = &pressure.i2c;
    const char *operation = coffee_pressure_i2c_operation_name(i2c->last_operation);
    dict_store(result, MP_QSTR_i2c_start_errors, mp_obj_new_int_from_uint(i2c->start_errors));
    dict_store(result, MP_QSTR_i2c_read_errors, mp_obj_new_int_from_uint(i2c->read_errors));
    dict_store(result, MP_QSTR_last_i2c_operation,
        operation ? mp_obj_new_str(operation, strlen(operation)) : mp_const_none);
    dict_store(result, MP_QSTR_last_i2c_error_code,
        operation ? mp_obj_new_int(i2c->last_error_code) : mp_const_none);
    dict_store(result, MP_QSTR_last_i2c_error_us,
        operation ? mp_obj_new_int_from_ull(i2c->last_error_us) : mp_const_none);
    dict_store(result, MP_QSTR_calibration_version,
        mp_obj_new_int_from_uint(pressure.calibration_version));
    dict_store(result, MP_QSTR_calibration_state,
        mp_obj_new_str("two_point", 9));
    dict_store(result, MP_QSTR_sensor,
        mp_obj_new_str("SEN0257", 7));
    dict_store(result, MP_QSTR_adc,
        mp_obj_new_str("Unit ADC v1.1 / ADS1110", 23));
    return result;
}
static MP_DEFINE_CONST_FUN_OBJ_0(coffee_uart_pressure_status_obj,
                                 coffee_uart_pressure_status);

static void coffee_uart_flow_curve_parse(mp_obj_t value, uint16_t *points,
                                         uint32_t maximum, uint8_t *valid) {
    size_t length = 0;
    mp_obj_t *items = NULL;
    mp_obj_get_array(value, &length, &items);
    if (length != 0 && length != COFFEE_PUMP_FLOW_CALIBRATION_POINTS)
        mp_raise_ValueError(MP_ERROR_TEXT("invalid_target_flow_calibration"));
    *valid = length == COFFEE_PUMP_FLOW_CALIBRATION_POINTS ? 1U : 0U;
    for (uint8_t index = 0; index < length; ++index) {
        if (items[index] == mp_const_true || items[index] == mp_const_false ||
            !mp_obj_is_int(items[index]))
            mp_raise_ValueError(MP_ERROR_TEXT("invalid_target_flow_calibration"));
        points[index] = (uint16_t)shot_uint32(items[index], 0, maximum);
    }
    for (uint8_t index = (uint8_t)length;
         index < COFFEE_PUMP_FLOW_CALIBRATION_POINTS; ++index)
        points[index] = 0U;
}

static bool coffee_uart_flow_learning_parse(
    mp_obj_t value, coffee_pump_flow_learning_state_t *learning) {
    if (value == mp_const_none) return false;
    size_t length = 0;
    mp_obj_t *items = NULL;
    mp_obj_get_array(value, &length, &items);
    if (length != 31U)
        mp_raise_ValueError(MP_ERROR_TEXT("invalid_target_flow_learning_state"));
    memset(learning, 0, sizeof(*learning));
    learning->valid = (uint8_t)shot_uint32(items[0], 0U, 1U);
    learning->independent_observations =
        shot_uint32(items[1], 0U, UINT32_MAX);
    learning->delay_observations = shot_uint32(items[2], 0U, UINT32_MAX);
    learning->completed_shots = shot_uint32(items[3], 0U, UINT32_MAX);
    learning->delay_ms = (uint16_t)shot_uint32(items[4], 0U, 5000U);
    learning->mean_drive_exponent = shot_real(items[5]);
    learning->mean_pressure_coefficient_per_bar = shot_real(items[6]);
    learning->covariance_nn = shot_real(items[7]);
    learning->covariance_nk = shot_real(items[8]);
    learning->covariance_kk = shot_real(items[9]);
    for (uint8_t index = 0; index < COFFEE_PUMP_FLOW_DELAY_CANDIDATES;
         ++index)
        learning->delay_log_evidence[index] = shot_real(items[10U + index]);
    if (!coffee_pump_flow_learning_state_valid(learning))
        mp_raise_ValueError(MP_ERROR_TEXT("invalid_target_flow_learning_state"));
    return true;
}

static mp_obj_t coffee_uart_pump_flow_shot_fit(mp_obj_t id, mp_obj_t revision) {
    char shot_id[COFFEE_SHOT_ID_BYTES];
    copy_text_arg(shot_id, sizeof(shot_id), id, false);
    coffee_pump_flow_shot_fit_t fit = {};
    if (!coffee_data_plane_pump_flow_shot_fit(shot_id,
            shot_uint32(revision, 0, 0x7ffffffeU), &fit))
        return mp_const_none;
    _Static_assert(sizeof(fit) == 508, "flow summary wire layout changed");
    return mp_obj_new_bytes((const byte *)&fit, sizeof(fit));
}
static MP_DEFINE_CONST_FUN_OBJ_2(coffee_uart_pump_flow_shot_fit_obj,
    coffee_uart_pump_flow_shot_fit);

static mp_obj_t coffee_uart_pump_flow_learning_commit(mp_obj_t id,
    mp_obj_t revision, mp_obj_t state) {
    char shot_id[COFFEE_SHOT_ID_BYTES];
    copy_text_arg(shot_id, sizeof(shot_id), id, false);
    coffee_pump_flow_learning_state_t learning = {};
    if (!coffee_uart_flow_learning_parse(state, &learning))
        mp_raise_ValueError(MP_ERROR_TEXT("missing flow learning state"));
    return mp_obj_new_bool(coffee_data_plane_pump_flow_learning_commit(shot_id,
        shot_uint32(revision, 0, 0x7ffffffeU), &learning));
}
static MP_DEFINE_CONST_FUN_OBJ_3(coffee_uart_pump_flow_learning_commit_obj,
    coffee_uart_pump_flow_learning_commit);

static mp_obj_t coffee_uart_pump_flow_configure(size_t n_args,
                                                const mp_obj_t *args) {
    if (n_args != 13) {
        mp_raise_TypeError(MP_ERROR_TEXT(
            "pump_flow_configure expects settings, calibration tables, revision and learning state"));
    }
    if (args[0] != mp_const_true && args[0] != mp_const_false)
        mp_raise_ValueError(MP_ERROR_TEXT("enabled must be boolean"));
    coffee_pump_flow_settings_t settings = {};
    settings.enabled = args[0] == mp_const_true ? 1U : 0U;
    settings.delay_ms = (uint16_t)shot_uint32(args[1], 0, 5000);
    settings.drive_exponent = shot_real(args[2]);
    settings.pressure_coefficient_per_bar = shot_real(args[3]);
    settings.delay_learning_rate = shot_real(args[4]);
    settings.log_flow_observation_noise_sd = shot_real(args[5]);
    settings.learning_window_shots = (uint8_t)shot_uint32(args[6], 1, 10);
    settings.max_pressure_mbar =
        (uint16_t)shot_uint32(args[7], 1000, 12000);
    settings.handoff_pressure_mbar =
        (uint16_t)shot_uint32(args[8], 500, 12000);
    coffee_pump_flow_model_t model = {};
    coffee_uart_flow_curve_parse(args[9], model.flow_cg_s, 2000,
        &model.flow_valid);
    coffee_uart_flow_curve_parse(args[10], model.pressure_mbar, 12000,
        &model.pressure_valid);
    const uint32_t expected_revision =
        shot_uint32(args[11], 0, 0x7ffffffeU);
    coffee_pump_flow_learning_state_t learning = {};
    const bool learning_present = coffee_uart_flow_learning_parse(args[12],
        &learning);
    if (!coffee_pump_flow_settings_valid(&settings))
        mp_raise_ValueError(MP_ERROR_TEXT("invalid_target_flow_settings"));
    if (!coffee_data_plane_pump_flow_configure_state(
            &settings, &model, learning_present ? &learning : NULL,
            expected_revision)) {
        coffee_pump_strength_status_t current = {};
        (void)coffee_data_plane_pump_strength_status(&current);
        if (current.flow_revision != expected_revision)
            mp_raise_ValueError(MP_ERROR_TEXT("stale_revision"));
        if (current.flow_revision >= 0x7ffffffeU)
            mp_raise_ValueError(MP_ERROR_TEXT("flow_revision_exhausted"));
        mp_raise_ValueError(MP_ERROR_TEXT("pump flow settings rejected"));
    }
    return mp_const_true;
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(coffee_uart_pump_flow_configure_obj,
    13, 13, coffee_uart_pump_flow_configure);

static mp_obj_t coffee_uart_pump_strength_override(size_t n_args,
                                                   const mp_obj_t *args) {
    if (n_args != 3) {
        mp_raise_TypeError(MP_ERROR_TEXT(
            "pump_strength_override expects percent, expected_shot_id, and expected_idle_generation"));
    }
    const uint32_t percent = shot_uint32(args[0], 0, 100);
    char shot_id[COFFEE_SHOT_ID_BYTES] = {};
    if (args[1] != mp_const_none)
        shot_copy_text(shot_id, sizeof(shot_id), args[1], "expected_shot_id");
    const uint32_t idle_generation = args[2] == mp_const_none ? 0 :
        shot_uint32(args[2], 1, UINT32_MAX);
    if ((shot_id[0] != '\0') == (idle_generation != 0)) {
        mp_raise_ValueError(MP_ERROR_TEXT(
            "provide exactly one active shot id or idle generation"));
    }
    if (!coffee_data_plane_pump_strength_override(percent,
            shot_id[0] == '\0' ? NULL : shot_id, idle_generation)) {
        mp_raise_ValueError(MP_ERROR_TEXT(
            "pump strength request has a stale shot or idle generation"));
    }
    return mp_const_true;
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(coffee_uart_pump_strength_override_obj,
    3, 3, coffee_uart_pump_strength_override);

static mp_obj_t coffee_uart_pump_interface_select(size_t n_args,
                                                   const mp_obj_t *args) {
    if (n_args != 2) {
        mp_raise_TypeError(MP_ERROR_TEXT(
            "pump_interface_select expects mode and expected_idle_generation"));
    }
    char mode_text[5] = {};
    shot_copy_text(mode_text, sizeof(mode_text), args[0], "mode");
    const uint8_t mode = strcmp(mode_text, "uart") == 0 ?
        COFFEE_PUMP_INTERFACE_UART : strcmp(mode_text, "i2c") == 0 ?
        COFFEE_PUMP_INTERFACE_I2C : COFFEE_PUMP_INTERFACE_UNKNOWN;
    if (mode == COFFEE_PUMP_INTERFACE_UNKNOWN) {
        mp_raise_ValueError(MP_ERROR_TEXT("mode must be uart or i2c"));
    }
    const uint32_t idle_generation = shot_uint32(args[1], 1, UINT32_MAX);
    if (!coffee_data_plane_pump_interface_select(mode, idle_generation)) {
        return mp_const_false;
    }
    return mp_const_true;
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(coffee_uart_pump_interface_select_obj,
    2, 2, coffee_uart_pump_interface_select);

static mp_obj_t coffee_uart_pump_strength_reset(size_t n_args,
                                                const mp_obj_t *args) {
    if (n_args != 2) {
        mp_raise_TypeError(MP_ERROR_TEXT(
            "pump_strength_reset expects expected_shot_id and expected_idle_generation"));
    }
    char shot_id[COFFEE_SHOT_ID_BYTES] = {};
    if (args[0] != mp_const_none)
        shot_copy_text(shot_id, sizeof(shot_id), args[0], "expected_shot_id");
    const uint32_t idle_generation = args[1] == mp_const_none ? 0 :
        shot_uint32(args[1], 1, UINT32_MAX);
    if ((shot_id[0] != '\0') == (idle_generation != 0)) {
        mp_raise_ValueError(MP_ERROR_TEXT(
            "provide exactly one active shot id or idle generation"));
    }
    if (!coffee_data_plane_pump_strength_reset(
            shot_id[0] == '\0' ? NULL : shot_id, idle_generation)) {
        mp_raise_ValueError(MP_ERROR_TEXT(
            "pump strength reset has a stale shot or idle generation"));
    }
    return mp_const_true;
}
