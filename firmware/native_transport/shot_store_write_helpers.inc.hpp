bool valid_start(const coffee_shot_start_t *start) {
    return start != nullptr && valid_entity_id(start->id) &&
        valid_entity_id(start->recipe_id) && start->recipe_revision > 0 &&
        text_fits(start->runtime_id, sizeof(start->runtime_id)) &&
        text_fits(start->firmware_revision, sizeof(start->firmware_revision)) &&
        text_fits(start->profile_revision, sizeof(start->profile_revision)) &&
        start->preinfusion_enabled <= 1U &&
        start->requested_monotonic_us <=
            static_cast<uint64_t>(INT64_MAX) &&
        start->admission_monotonic_us <=
            static_cast<uint64_t>(INT64_MAX) &&
        (start->requested_monotonic_us == 0 ||
         start->requested_monotonic_us <= start->start_monotonic_us) &&
        (start->admission_monotonic_us == 0 ||
         start->admission_monotonic_us <= start->start_monotonic_us) &&
        start->start_monotonic_us <= static_cast<uint64_t>(INT64_MAX);
}

bool valid_preinfusion_event(const coffee_shot_event_t *event) {
    if (event == nullptr) return false;
    const coffee_shot_preinfusion_t &phase = event->preinfusion;
    if (phase.has_bloom_start_us > 1U || phase.has_bloom_end_us > 1U ||
        phase.has_normal_brew_start_us > 1U ||
        phase.stop_request_failed > 1U ||
        phase.failure_reason >
            COFFEE_SHOT_PREINFUSION_FAILURE_CONTROL_CONFLICT) return false;
    if (event->start.preinfusion_enabled == 0 &&
        (phase.has_bloom_start_us || phase.has_bloom_end_us ||
         phase.has_normal_brew_start_us ||
         phase.failure_reason != COFFEE_SHOT_PREINFUSION_FAILURE_NONE ||
         phase.stop_request_failed)) return false;
    if (phase.has_bloom_start_us &&
        (phase.bloom_start_us < event->start.start_monotonic_us ||
         phase.bloom_start_us > event->event_at_us)) return false;
    if (phase.has_bloom_end_us &&
        (!phase.has_bloom_start_us ||
         phase.bloom_end_us < phase.bloom_start_us ||
         phase.bloom_end_us > event->event_at_us)) return false;
    if (phase.has_normal_brew_start_us &&
        (!phase.has_bloom_end_us ||
         phase.normal_brew_start_us < phase.bloom_end_us ||
         phase.normal_brew_start_us > event->event_at_us)) return false;
    if (phase.stop_request_failed && phase.failure_reason ==
            COFFEE_SHOT_PREINFUSION_FAILURE_NONE) return false;
    return true;
}

int insert_completed_shot(coffee_shot_store_t *store,
                          const ShotAdmissionState &state) {
    sqlite3_stmt *statement = state.shot_insert;
    int rc = reset_cached_statement(store, statement, "reset completed shot summary");
    if (rc != SQLITE_OK) return rc;
    int index = 1;
    const auto bind_int = [&](sqlite3_int64 value) {
        sqlite3_bind_int64(statement, index++, value);
    };
    const auto bind_optional = [&](bool present, sqlite3_int64 value) {
        if (present) bind_int(value);
        else sqlite3_bind_null(statement, index++);
    };
    const coffee_shot_start_t &start = state.start;
    bind_text(statement, index++, start.id);
    bind_text(statement, index++, start.recipe_id);
    bind_int(start.recipe_revision);
    bind_text(statement, index++, start.runtime_id);
    bind_text(statement, index++, start.firmware_revision);
    bind_text(statement, index++, start.profile_revision);
    bind_int(start.start_monotonic_us);
    bind_optional(start.start_utc_us > 0, start.start_utc_us);
    bind_int(start.metric_definition_revision);
    bind_int(start.requested_monotonic_us);
    bind_int(start.admission_monotonic_us);
    bind_optional(state.has_end, state.end_us);
    bind_int(state.status);
    bind_int(state.quality_flags);
    bind_int(state.last_sequence);
    bind_int(state.sequence_contiguous);
    bind_int(state.scale_quality_flags);
    const coffee_shot_scale_metrics_t &scale = state.scale_metrics;
    bind_optional(scale.has_scale_policy_revision, scale.scale_policy_revision);
    bind_optional(scale.has_scale_baseline, scale.scale_baseline_weight_cg);
    bind_optional(scale.has_scale_baseline, scale.scale_baseline_start_us);
    bind_optional(scale.has_scale_baseline, scale.scale_baseline_end_us);
    bind_optional(scale.has_cup_onset, scale.cup_onset_us);
    bind_optional(scale.has_scale_tail_end, scale.scale_tail_end_us);
    bind_optional(scale.has_last_weight_delta, scale.last_weight_delta_cg);
    bind_optional(scale.has_final_yield, scale.final_yield_cg);
    bind_optional(scale.has_cup_duration, scale.cup_duration_us);
    bind_optional(scale.has_scale_tail_reason, scale.scale_tail_reason);
    const coffee_shot_preinfusion_t &preinfusion = state.preinfusion;
    bind_optional(preinfusion.has_bloom_start_us, preinfusion.bloom_start_us);
    bind_optional(preinfusion.has_bloom_end_us, preinfusion.bloom_end_us);
    bind_optional(preinfusion.has_normal_brew_start_us, preinfusion.normal_brew_start_us);
    bind_int(preinfusion.failure_reason);
    bind_int(preinfusion.stop_request_failed != 0);
    if (state.stop_reason[0]) bind_text(statement, index++, state.stop_reason);
    else sqlite3_bind_null(statement, index++);
    if (state.profile_trace_count != 0)
        sqlite3_bind_blob(statement, index, state.profile_trace,
            sizeof(state.profile_trace[0]) * state.profile_trace_count, SQLITE_STATIC);
    rc = sqlite3_step(statement);
    return finish_cached_statement(store, statement, rc, "write completed shot summary");
}

int insert_sample(coffee_shot_store_t *store,
                  const coffee_shot_event_t *event) {
    sqlite3_stmt *statement = s_admission_state == nullptr ? nullptr :
        s_admission_state->sample_insert;
    int rc = reset_cached_statement(store, statement,
                                    "reset staged machine interval");
    if (rc != SQLITE_OK) return rc;
    bind_text(statement, 1, event->start.id);
    sqlite3_bind_int(statement, 2, event->sample_index);
    sqlite3_bind_int64(statement, 3,
                       static_cast<sqlite3_int64>(event->interval_start_us));
    sqlite3_bind_int64(statement, 4,
                       static_cast<sqlite3_int64>(event->interval_end_us));
    sqlite3_bind_int(statement, 5, event->cycle_count);
    if (event->temperature_valid && event->temperature_observations != 0) {
        sqlite3_bind_double(statement, 6, event->temperature_mean_c);
    } else {
        sqlite3_bind_null(statement, 6);
    }
    sqlite3_bind_int(statement, 7, event->temperature_observations);
    if (event->temperature_valid && event->temperature_observations != 0) {
        sqlite3_bind_double(statement, 8, event->display_offset_mean_c);
    } else {
        sqlite3_bind_null(statement, 8);
    }
    if (event->heat_valid && event->heater_observations != 0) {
        sqlite3_bind_double(statement, 9, event->heater_percent);
    } else {
        sqlite3_bind_null(statement, 9);
    }
    sqlite3_bind_int(statement, 10, event->heater_observations);
    sqlite3_bind_int64(statement, 11, event->quality_flags);
    if (event->pump_strength_percent_valid &&
        event->pump_strength_percent <= 100U) {
        sqlite3_bind_int(statement, 12, event->pump_strength_percent);
    } else {
        sqlite3_bind_null(statement, 12);
    }
    sqlite3_bind_int64(statement, 13, event->sequence);
    rc = step_cached_insert(statement, kTestInsertSample);
    return finish_cached_statement(store, statement, rc,
                                   "write staged machine interval");
}

int insert_thermal_sample(coffee_shot_store_t *store,
                           const coffee_shot_event_t *event,
                           bool pending) {
    if (s_admission_state == nullptr || event == nullptr)
        return SQLITE_MISUSE;
    sqlite3_stmt *statement = pending ?
        s_admission_state->thermal_insert_pending :
        s_admission_state->thermal_insert_durable;
    int rc = reset_cached_statement(store, statement,
                                    "reset thermal context insert");
    if (rc != SQLITE_OK) return rc;
    const coffee_shot_thermal_sample_t &sample = event->thermal;
    bind_text(statement, 1, event->start.id);
    sqlite3_bind_int64(statement, 2,
        static_cast<sqlite3_int64>(event->sequence));
    sqlite3_bind_int64(statement, 3,
        static_cast<sqlite3_int64>(event->event_at_us));
    sqlite3_bind_int(statement, 4, sample.phase);
    sqlite3_bind_int(statement, 5, sample.close_reason);
    if (sample.sensor_temperature_valid)
        sqlite3_bind_int(statement, 6, sample.sensor_temperature_milli_c);
    else
        sqlite3_bind_null(statement, 6);
    if (sample.display_offset_valid)
        sqlite3_bind_int(statement, 7, sample.display_offset_milli_c);
    else
        sqlite3_bind_null(statement, 7);
    if (sample.heater_request_valid)
        sqlite3_bind_int(statement, 8, sample.heater_request_permille);
    else
        sqlite3_bind_null(statement, 8);
    if (sample.heater_actual_valid)
        sqlite3_bind_int(statement, 9, sample.heater_actual_permille);
    else
        sqlite3_bind_null(statement, 9);
    sqlite3_bind_int64(statement, 10, sample.heater_owner_id);
    sqlite3_bind_int(statement, 11, sample.pump_on != 0);
    sqlite3_bind_int(statement, 12, sample.valve_on != 0);
    sqlite3_bind_int64(statement, 13, sample.path_owner_id);
    if (sample.reported_output_flow_valid) {
        sqlite3_bind_int64(statement, 14,
            static_cast<sqlite3_int64>(sample.reported_output_flow_at_us));
        sqlite3_bind_int(statement, 15, sample.reported_output_flow_cg_s);
        sqlite3_bind_int(statement, 16,
                         sample.reported_output_flow_source);
    } else {
        sqlite3_bind_null(statement, 14);
        sqlite3_bind_null(statement, 15);
        sqlite3_bind_int(statement, 16, COFFEE_SHOT_FLOW_SOURCE_NONE);
    }
    if (sample.pump_inlet_estimate_valid) {
        sqlite3_bind_int64(statement, 17,
            static_cast<sqlite3_int64>(sample.pump_inlet_estimate_at_us));
        sqlite3_bind_int(statement, 18,
            sample.pump_inlet_estimate_milli_g_s);
        sqlite3_bind_int(statement, 19,
                         sample.pump_inlet_estimate_source);
    } else {
        sqlite3_bind_null(statement, 17);
        sqlite3_bind_null(statement, 18);
        sqlite3_bind_int(statement, 19, COFFEE_SHOT_FLOW_SOURCE_NONE);
    }
    if (sample.water_load_valid)
        sqlite3_bind_int(statement, 20, sample.water_load_milli_g_s);
    else
        sqlite3_bind_null(statement, 20);
    sqlite3_bind_int(statement, 21, sample.water_load_source);
    sqlite3_bind_int64(statement, 22, sample.lost_before);
    rc = step_cached_insert(statement, kTestInsertThermal);
    return finish_cached_statement(store, statement, rc,
                                   "write thermal context");
}

int delete_orphan_thermal_rows(coffee_shot_store_t *store,
                               const char *shot_id) {
    if (s_admission_state == nullptr || shot_id == nullptr ||
        shot_id[0] == '\0') return SQLITE_MISUSE;
    sqlite3_stmt *check = s_admission_state->thermal_orphan_check;
    int rc = reset_cached_statement(store, check,
                                    "reset provisional thermal lookup");
    if (rc != SQLITE_OK) return rc;
    bind_text(check, 1, shot_id);
    rc = sqlite3_step(check);
    const bool has_rows = rc == SQLITE_ROW;
    if (rc == SQLITE_ROW || rc == SQLITE_DONE) rc = SQLITE_OK;
    rc = finish_cached_statement(store, check, rc,
                                 "read provisional thermal context");
    if (rc != SQLITE_OK || !has_rows) return rc;
    sqlite3_stmt *statement = s_admission_state->thermal_orphan_delete;
    rc = begin_transaction(store);
    if (rc != SQLITE_OK) return rc;
    rc = reset_cached_statement(store, statement,
                                "reset provisional thermal deletion");
    if (rc == SQLITE_OK) {
        bind_text(statement, 1, shot_id);
        bind_text(statement, 2, shot_id);
        rc = sqlite3_step(statement);
        if (rc == SQLITE_DONE) rc = SQLITE_OK;
        rc = finish_cached_statement(store, statement, rc,
                                     "delete provisional thermal context");
    }
    if (rc != SQLITE_OK)
        return rollback_transaction(store, rc,
                                    "delete provisional thermal context");
    return commit_transaction(store);
}

int insert_scale_event(coffee_shot_store_t *store,
                       const coffee_shot_event_t *event, uint32_t quality_flags) {
    sqlite3_stmt *statement = s_admission_state == nullptr ? nullptr :
        s_admission_state->scale_insert;
    int rc = reset_cached_statement(store, statement,
                                    "reset staged scale event");
    if (rc != SQLITE_OK) return rc;
    const coffee_shot_scale_event_t &scale = event->scale;
    bind_text(statement, 1, event->start.id);
    sqlite3_bind_int64(statement, 2, static_cast<sqlite3_int64>(event->sequence));
    sqlite3_bind_int64(statement, 3,
        static_cast<sqlite3_int64>(scale.received_us));
    sqlite3_bind_int(statement, 4, scale.kind);
    sqlite3_bind_int(statement, 5, scale.reason);
    sqlite3_bind_int(statement, 6, scale.address_type);
    sqlite3_bind_blob(statement, 7, scale.address, sizeof(scale.address),
                      SQLITE_TRANSIENT);
    sqlite3_bind_int64(statement, 8, scale.generation);
    sqlite3_bind_int64(statement, 9, scale.scale_sequence);
    if (scale.kind == COFFEE_SHOT_SCALE_SAMPLE) {
        sqlite3_bind_int(statement, 10, scale.weight_cg);
        sqlite3_bind_int(statement, 11, scale.filtered_weight_cg);
        sqlite3_bind_int(statement, 12, scale.reported_flow_cg_s);
        sqlite3_bind_int64(statement, 13, scale.scale_timer_ms);
        sqlite3_bind_int(statement, 14, scale.display_unit_code);
        sqlite3_bind_int(statement, 15, scale.battery_percent);
        sqlite3_bind_int(statement, 16, scale.smoothing);
        sqlite3_bind_int(statement, 17, scale.raw_byte_18);
    } else {
        for (int index = 10; index <= 17; ++index)
            sqlite3_bind_null(statement, index);
    }
    sqlite3_bind_int64(statement, 18, scale.count);
    sqlite3_bind_int64(statement, 19, scale.request_id);
    sqlite3_bind_int(statement, 20, scale.detail_status);
    sqlite3_bind_int64(statement, 21, quality_flags);
    if (scale.loss_first_us != 0) {
        sqlite3_bind_int64(statement, 22,
            static_cast<sqlite3_int64>(scale.loss_first_us));
        sqlite3_bind_int64(statement, 23,
            static_cast<sqlite3_int64>(scale.loss_last_us));
    } else {
        sqlite3_bind_null(statement, 22);
        sqlite3_bind_null(statement, 23);
    }
    rc = step_cached_insert(statement, kTestInsertScale);
    return finish_cached_statement(store, statement, rc,
                                   "write staged scale event");
}

int insert_pressure_event(coffee_shot_store_t *store,
                          const coffee_shot_event_t *event,
                          uint32_t extra_quality_flags = 0) {
    sqlite3_stmt *statement = s_admission_state == nullptr ? nullptr :
        s_admission_state->pressure_insert;
    int rc = reset_cached_statement(store, statement,
                                    "reset staged pressure event");
    if (rc != SQLITE_OK) return rc;
    const coffee_pressure_event_t &pressure = event->pressure;
    bind_text(statement, 1, event->start.id);
    sqlite3_bind_int64(statement, 2,
        static_cast<sqlite3_int64>(event->sequence));
    sqlite3_bind_int64(statement, 3,
        static_cast<sqlite3_int64>(pressure.received_us));
    sqlite3_bind_int(statement, 4, pressure.kind);
    sqlite3_bind_int(statement, 5, pressure.reason);
    sqlite3_bind_int64(statement, 6, pressure.generation);
    sqlite3_bind_int64(statement, 7, pressure.sequence);
    if (pressure.kind == COFFEE_PRESSURE_EVENT_SAMPLE && pressure.has_sample) {
        sqlite3_bind_int(statement, 8, pressure.adc_code);
        sqlite3_bind_int(statement, 9, pressure.sensor_voltage_uv);
        sqlite3_bind_int(statement, 10, pressure.raw_pressure_millibar);
        if (pressure.has_filtered_pressure)
            sqlite3_bind_int(statement, 11,
                pressure.filtered_pressure_millibar);
        else
            sqlite3_bind_null(statement, 11);
        sqlite3_bind_int(statement, 12, pressure.pressure_valid != 0);
    } else {
        for (int index = 8; index <= 12; ++index)
            sqlite3_bind_null(statement, index);
    }
    sqlite3_bind_int(statement, 13, pressure.calibration_version);
    sqlite3_bind_int64(statement, 14,
        pressure.quality_flags | extra_quality_flags);
    sqlite3_bind_int64(statement, 15, pressure.count);
    if (pressure.loss_first_us != 0 && pressure.loss_last_us >=
            pressure.loss_first_us) {
        sqlite3_bind_int64(statement, 16,
            static_cast<sqlite3_int64>(pressure.loss_first_us));
        sqlite3_bind_int64(statement, 17,
            static_cast<sqlite3_int64>(pressure.loss_last_us));
    } else {
        sqlite3_bind_null(statement, 16);
        sqlite3_bind_null(statement, 17);
    }
    if (pressure.i2c_operation != COFFEE_PRESSURE_I2C_NONE) {
        sqlite3_bind_int(statement, 18, pressure.i2c_operation);
        sqlite3_bind_int(statement, 19, pressure.i2c_error_code);
    }
    rc = step_cached_insert(statement, kTestInsertPressure);
    return finish_cached_statement(store, statement, rc,
                                   "write staged pressure event");
}

coffee_pump_flow_debug_snapshot_wire_t flow_debug_snapshot_wire(
    const coffee_pump_flow_debug_snapshot_t *snapshot,
    uint32_t dropped_decisions, uint32_t dropped_commands) {
    coffee_pump_flow_debug_snapshot_wire_t wire = {};
    if (snapshot == nullptr) return wire;
    wire.format_version = snapshot->format_version;
    wire.flags = snapshot->flags;
    memcpy(wire.runtime_id, snapshot->runtime_id, sizeof(wire.runtime_id));
    wire.recipe_revision = snapshot->recipe_revision;
    wire.flow_revision = snapshot->flow_revision;
    wire.model_revision = snapshot->model_revision;
    wire.shot_start_us = snapshot->shot_start_us;
    wire.captured_us = snapshot->captured_us;
    wire.delay_ms = snapshot->settings.delay_ms;
    wire.max_pressure_mbar = snapshot->settings.max_pressure_mbar;
    wire.drive_exponent = snapshot->settings.drive_exponent;
    wire.pressure_coefficient_per_bar =
        snapshot->settings.pressure_coefficient_per_bar;
    wire.delay_learning_rate = snapshot->settings.delay_learning_rate;
    wire.log_flow_observation_noise_sd =
        snapshot->settings.log_flow_observation_noise_sd;
    /* Reserved V1 covariance-growth slot; rolling fits use no inflation. */
    wire.posterior_process_noise_per_shot = 0.0f;
    wire.flow_valid = snapshot->model.flow_valid;
    wire.pressure_valid = snapshot->model.pressure_valid;
    memcpy(wire.flow_cg_s, snapshot->model.flow_cg_s,
        sizeof(wire.flow_cg_s));
    memcpy(wire.pressure_mbar, snapshot->model.pressure_mbar,
        sizeof(wire.pressure_mbar));
    wire.independent_observations =
        snapshot->posterior.independent_observations;
    wire.delay_observations = snapshot->posterior.delay_observations;
    wire.completed_shots = snapshot->posterior.completed_shots;
    wire.dropped_decisions = dropped_decisions;
    wire.dropped_commands = dropped_commands;
    wire.posterior_delay_ms = snapshot->posterior.delay_ms;
    wire.posterior_mean_drive_exponent =
        snapshot->posterior.mean_drive_exponent;
    wire.posterior_mean_pressure_coefficient_per_bar =
        snapshot->posterior.mean_pressure_coefficient_per_bar;
    wire.covariance_nn = snapshot->posterior.covariance_nn;
    wire.covariance_nk = snapshot->posterior.covariance_nk;
    wire.covariance_kk = snapshot->posterior.covariance_kk;
    memcpy(wire.delay_log_evidence,
        snapshot->posterior.delay_log_evidence,
        sizeof(wire.delay_log_evidence));
    return wire;
}

coffee_pump_flow_debug_decision_wire_t flow_debug_decision_wire(
    const coffee_pump_flow_debug_decision_t *decision) {
    coffee_pump_flow_debug_decision_wire_t wire = {};
    if (decision == nullptr) return wire;
    wire.format_version = COFFEE_PUMP_FLOW_DEBUG_FORMAT_VERSION;
    wire.flags = decision->flags;
    wire.sequence = decision->sequence;
    wire.pressure_sequence = decision->pressure_sequence;
    wire.scale_sequence = decision->scale_sequence;
    wire.independent_observations = decision->independent_observations;
    wire.decision_us = decision->decision_us;
    wire.pressure_received_us = decision->pressure_received_us;
    wire.scale_received_us = decision->scale_received_us;
    wire.pressure_mbar = decision->pressure_mbar;
    wire.weight_cg = decision->weight_cg;
    wire.reported_flow_cg_s = decision->reported_flow_cg_s;
    wire.target_flow_g_s = decision->target_flow_g_s;
    wire.predicted_flow_g_s = decision->predicted_flow_g_s;
    wire.target_drive_percent = decision->target_drive_percent;
    wire.observed_prediction_error_g_s =
        decision->observed_prediction_error_g_s;
    wire.desired_percent = decision->desired_percent;
    wire.acknowledged_percent = decision->acknowledged_percent;
    wire.flow_error_percent = decision->flow_error_percent;
    wire.stage = decision->stage;
    wire.profile_pump = decision->profile_pump;
    wire.forecast_bar = decision->forecast_bar;
    wire.preview_bar = decision->preview_bar;
    wire.shadow_drive_percent = decision->shadow_drive_percent;
    return wire;
}

coffee_pump_flow_debug_command_wire_t flow_debug_command_wire(
    const coffee_pump_flow_debug_command_t *command) {
    coffee_pump_flow_debug_command_wire_t wire = {};
    if (command == nullptr) return wire;
    wire.format_version = COFFEE_PUMP_FLOW_DEBUG_FORMAT_VERSION;
    wire.flags = command->reserved;
    wire.sequence = command->sequence;
    wire.desired_generation = command->desired_generation;
    wire.sent_us = command->sent_us;
    wire.acknowledged_us = command->acknowledged_us;
    wire.retry_deadline_us = command->retry_deadline_us;
    wire.finished_us = command->finished_us;
    wire.percent = command->percent;
    wire.result = command->result;
    wire.interface_mode = command->interface_mode;
    return wire;
}

int write_flow_debug_payload(coffee_shot_store_t *store,
        sqlite3_stmt *statement, const char *shot_id, uint64_t sequence,
        uint64_t at_us, uint8_t kind, const void *payload, size_t payload_size) {
    if (store == nullptr || statement == nullptr || shot_id == nullptr ||
        payload == nullptr || payload_size == 0 ||
        payload_size > COFFEE_PUMP_FLOW_DEBUG_PAYLOAD_MAX ||
        sequence > static_cast<uint64_t>(INT64_MAX) ||
        at_us > static_cast<uint64_t>(INT64_MAX)) return SQLITE_MISUSE;
    int rc = reset_cached_statement(store, statement,
                                    "reset flow debug insert");
    if (rc != SQLITE_OK) return rc;
    bind_text(statement, 1, shot_id);
    sqlite3_bind_int64(statement, 2, static_cast<sqlite3_int64>(sequence));
    sqlite3_bind_int64(statement, 3, static_cast<sqlite3_int64>(at_us));
    sqlite3_bind_int(statement, 4, kind);
    sqlite3_bind_int(statement, 5, COFFEE_PUMP_FLOW_DEBUG_FORMAT_VERSION);
    sqlite3_bind_blob(statement, 6, payload, static_cast<int>(payload_size),
                      SQLITE_TRANSIENT);
    rc = sqlite3_step(statement);
    return finish_cached_statement(store, statement, rc,
                                   "write shot flow debug record");
}
#undef step_cached_insert

int stage_heat_correction(coffee_shot_store_t *store,
                          const coffee_shot_event_t *event) {
    const uint32_t flags = event->quality_flags;
    const bool all_samples = (flags & COFFEE_SHOT_QUALITY_HEAT_UNKNOWN_ALL) != 0;
    if (!all_samples && (flags & (COFFEE_SHOT_QUALITY_HEAT_LOSS |
                                 COFFEE_SHOT_QUALITY_LATE_OBSERVATION)) == 0)
        return SQLITE_OK;
    sqlite3_stmt *statement = s_admission_state->heat_insert;
    int rc = reset_cached_statement(store, statement, "reset staged heat correction");
    if (rc != SQLITE_OK) return rc;
    bind_text(statement, 1, event->start.id);
    sqlite3_bind_int64(statement, 2, event->sequence);
    sqlite3_bind_int64(statement, 3, event->event_at_us);
    sqlite3_bind_int64(statement, 4, flags);
    sqlite3_bind_int(statement, 5, all_samples);
    rc = sqlite3_step(statement);
    return finish_cached_statement(store, statement, rc, "stage heat correction");
}

int apply_heat_corrections(coffee_shot_store_t *store,
                           const ShotAdmissionState &state) {
    sqlite3_stmt *read = state.heat_read;
    sqlite3_stmt *update = state.heat_invalidate;
    const char *operation = "apply staged heat corrections";
    int rc = reset_cached_statement(store, read, operation);
    if (rc != SQLITE_OK) return rc;
    bind_text(read, 1, state.start.id);
    bind_text(update, 1, state.start.id);
    // The event sequence limits each correction to intervals already recorded
    // when it arrived, including corrections with a shot-wide scope.
    while ((rc = sqlite3_step(read)) == SQLITE_ROW) {
        sqlite3_bind_int64(update, 2, sqlite3_column_int64(read, 0));
        sqlite3_bind_int64(update, 3, sqlite3_column_int64(read, 2));
        sqlite3_bind_int(update, 4, sqlite3_column_int(read, 3));
        sqlite3_bind_int64(update, 5, sqlite3_column_int64(read, 1));
        const int step_rc = sqlite3_step(update);
        const int reset_rc = sqlite3_reset(update);
        rc = step_rc == SQLITE_DONE ? reset_rc : step_rc;
        if (rc != SQLITE_OK) break;
    }
    sqlite3_clear_bindings(update);
    return finish_cached_statement(store, read, rc, operation);
}

uint8_t worsened_status(uint8_t current, uint8_t requested,
                        uint32_t quality_flags, bool contiguous) {
    if (requested == COFFEE_SHOT_INTERRUPTED || current == COFFEE_SHOT_INTERRUPTED)
        return COFFEE_SHOT_INTERRUPTED;
    if (requested == COFFEE_SHOT_INCOMPLETE || current == COFFEE_SHOT_INCOMPLETE ||
        quality_flags != 0 || !contiguous) return COFFEE_SHOT_INCOMPLETE;
    if (current == COFFEE_SHOT_ACTIVE) return requested;
    return current;
}
