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
        const Statement &statement, const char *shot_id, uint64_t sequence,
        uint64_t at_us, uint8_t kind, const void *payload, size_t payload_size) {
    if (store == nullptr || shot_id == nullptr ||
        payload == nullptr || payload_size == 0 ||
        payload_size > COFFEE_PUMP_FLOW_DEBUG_PAYLOAD_MAX ||
        sequence > static_cast<uint64_t>(INT64_MAX) ||
        at_us > static_cast<uint64_t>(INT64_MAX)) return SQLITE_MISUSE;
    int rc = reset_cached_statement(store, statement,
                                    "reset flow debug insert");
    if (rc != SQLITE_OK) return rc;
    bind_text(statement, 1, shot_id);
    statement.bind_int64(2, static_cast<sqlite3_int64>(sequence));
    statement.bind_int64(3, static_cast<sqlite3_int64>(at_us));
    statement.bind_int(4, kind);
    statement.bind_int(5, COFFEE_PUMP_FLOW_DEBUG_FORMAT_VERSION);
    statement.bind_blob(6, payload, static_cast<int>(payload_size),
                      SQLITE_TRANSIENT);
    rc = statement.step();
    return finish_cached_statement(store, statement, rc,
                                   "write shot flow debug record");
}
