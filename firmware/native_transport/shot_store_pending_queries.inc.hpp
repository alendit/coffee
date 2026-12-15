int create_pending_tables(coffee_shot_store_t *store) {
    return exec_sql(store,
        "CREATE TEMP TABLE coffee_pending_samples AS"
        " SELECT *,CAST(0 AS INTEGER) AS event_sequence FROM main.shot_samples WHERE 0;"
        "CREATE TEMP TABLE coffee_pending_heat(shot_id TEXT,event_sequence INTEGER,"
        " at_us INTEGER,quality_flags INTEGER,invalidate_all INTEGER);"
        "CREATE UNIQUE INDEX temp.coffee_pending_samples_key"
        " ON coffee_pending_samples(shot_id,sample_index);"
        "CREATE TEMP TABLE coffee_pending_thermal_samples AS"
        " SELECT * FROM main.shot_thermal_samples WHERE 0;"
        "CREATE UNIQUE INDEX temp.coffee_pending_thermal_samples_key"
        " ON coffee_pending_thermal_samples(shot_id,trace_index);"
        "CREATE TEMP TABLE coffee_pending_scale_events AS"
        " SELECT * FROM main.shot_scale_events WHERE 0;"
        "CREATE TEMP TABLE coffee_pending_pressure_events AS"
        " SELECT * FROM main.shot_pressure_events WHERE 0;",
        "create TEMP shot readings tables");
}

int prepare_staging_statements(coffee_shot_store_t *store,
                               ShotAdmissionState *state) {
    int rc = prepare(store,
        "INSERT INTO temp.coffee_pending_samples(shot_id,sample_index,"
        "interval_start_us,interval_end_us,cycle_count,temperature_mean_c,"
        "temperature_observations,temperature_display_offset_c,heat_percent,"
        "heater_observations,quality_flags,pump_strength_percent,event_sequence)"
        " VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?)",
        &state->sample_insert, "prepare staged machine interval");
    if (rc == SQLITE_OK) rc = prepare(store,
        "INSERT INTO temp.coffee_pending_thermal_samples(shot_id,trace_index,"
        "at_us,phase,close_reason,sensor_temperature_milli_c,"
        "display_offset_milli_c,heater_request_permille,heater_actual_permille,"
        "heater_owner_id,pump_on,valve_on,path_owner_id,"
        "reported_output_flow_at_us,reported_output_flow_cg_s,"
        "reported_output_flow_source,pump_inlet_estimate_at_us,"
        "pump_inlet_estimate_milli_g_s,pump_inlet_estimate_source,"
        "water_load_milli_g_s,water_load_source,lost_before)"
        " VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
        &state->thermal_insert_pending,
        "prepare staged thermal context");
    if (rc == SQLITE_OK) rc = prepare(store,
        "INSERT INTO main.shot_thermal_samples(shot_id,trace_index,"
        "at_us,phase,close_reason,sensor_temperature_milli_c,"
        "display_offset_milli_c,heater_request_permille,heater_actual_permille,"
        "heater_owner_id,pump_on,valve_on,path_owner_id,"
        "reported_output_flow_at_us,reported_output_flow_cg_s,"
        "reported_output_flow_source,pump_inlet_estimate_at_us,"
        "pump_inlet_estimate_milli_g_s,pump_inlet_estimate_source,"
        "water_load_milli_g_s,water_load_source,lost_before)"
        " VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
        &state->thermal_insert_durable,
        "prepare durable thermal context");
    if (rc == SQLITE_OK) rc = prepare(store,
        "SELECT 1 FROM main.shots WHERE id=?",
        &state->thermal_owner_check,
        "prepare durable thermal shot owner lookup");
    if (rc == SQLITE_OK) rc = prepare(store,
        "DELETE FROM main.shot_thermal_samples WHERE shot_id=? AND NOT EXISTS("
        "SELECT 1 FROM main.shots WHERE id=?)",
        &state->thermal_orphan_delete,
        "prepare provisional thermal context deletion");
    if (rc == SQLITE_OK) rc = prepare(store,
        "SELECT 1 FROM main.shot_thermal_samples WHERE shot_id=? LIMIT 1",
        &state->thermal_orphan_check,
        "prepare provisional thermal context lookup");
    if (rc == SQLITE_OK) rc = prepare(store,
        "INSERT INTO temp.coffee_pending_scale_events(shot_id,event_sequence,"
        "received_monotonic_us,kind,reason,address_type,address,"
        "connection_generation,scale_sequence,weight_cg,filtered_weight_cg,"
        "reported_flow_cg_s,scale_timer_ms,display_unit_code,battery_percent,"
        "smoothing,raw_byte_18,count,request_id,detail_status,quality_flags,"
        "loss_first_monotonic_us,loss_last_monotonic_us)"
        " VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
        &state->scale_insert, "prepare staged scale event");
    if (rc == SQLITE_OK) rc = prepare(store,
        "INSERT INTO temp.coffee_pending_pressure_events(shot_id,event_sequence,"
        "received_monotonic_us,kind,reason,sensor_generation,sensor_sequence,"
        "adc_code,sensor_voltage_uv,raw_pressure_millibar,"
        "filtered_pressure_millibar,pressure_valid,calibration_version,"
        "quality_flags,count,loss_first_monotonic_us,loss_last_monotonic_us,"
        "i2c_operation,i2c_error_code) VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
        &state->pressure_insert, "prepare staged pressure event");
    if (rc == SQLITE_OK) rc = prepare(store,
        "INSERT INTO main.shots(id,recipe_id,recipe_revision,runtime_id,"
        "firmware_revision,profile_revision,start_monotonic_us,start_utc_us,"
        "metric_definition_revision,requested_monotonic_us,admission_monotonic_us,"
        "end_monotonic_us,status,quality_flags,last_sequence,sequence_contiguous,"
        "scale_quality_flags,scale_policy_revision,scale_baseline_weight_cg,"
        "scale_baseline_start_us,scale_baseline_end_us,cup_onset_us,scale_tail_end_us,"
        "last_weight_delta_cg,final_yield_cg,cup_duration_us,scale_tail_reason,"
        "bloom_start_us,bloom_end_us,normal_brew_start_us,preinfusion_failure_reason,"
        "preinfusion_stop_request_failed,stop_reason,stage_trace)"
        " VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
        &state->shot_insert, "prepare completed shot summary");
    if (rc == SQLITE_OK) rc = prepare(store,
        "INSERT INTO main.shot_samples(shot_id,sample_index,interval_start_us,"
        "interval_end_us,cycle_count,temperature_mean_c,temperature_observations,"
        "temperature_display_offset_c,heat_percent,heater_observations,quality_flags,"
        "pump_strength_percent) SELECT shot_id,sample_index,interval_start_us,"
        "interval_end_us,cycle_count,temperature_mean_c,temperature_observations,"
        "temperature_display_offset_c,heat_percent,heater_observations,quality_flags,"
        "pump_strength_percent FROM temp.coffee_pending_samples"
        " WHERE shot_id=? ORDER BY sample_index",
        &state->samples_copy, "prepare durable machine interval copy");
    if (rc == SQLITE_OK) rc = prepare(store,
        "INSERT INTO main.shot_thermal_samples SELECT * "
        "FROM temp.coffee_pending_thermal_samples WHERE shot_id=? "
        "ORDER BY trace_index",
        &state->thermal_samples_copy,
        "prepare durable thermal context copy");
    if (rc == SQLITE_OK) rc = prepare(store,
        "INSERT INTO temp.coffee_pending_samples "
        "SELECT *,0 FROM main.shot_samples WHERE shot_id=? ORDER BY sample_index",
        &state->late_samples_copy, "prepare late pressure interval lookup");
    // Only eligible readings join an interval. Every other event gets its own
    // sequence-keyed group, preserving its values and diagnostic metadata.
    // MAX selects the latest reading's bare metadata for each averaged group.
    static const char pressure_sql[] =
        "INSERT INTO main.shot_pressure_events(shot_id,event_sequence,"
        "received_monotonic_us,kind,reason,sensor_generation,sensor_sequence,"
        "adc_code,sensor_voltage_uv,raw_pressure_millibar,"
        "filtered_pressure_millibar,pressure_valid,calibration_version,"
        "quality_flags,count,loss_first_monotonic_us,loss_last_monotonic_us,"
        "i2c_operation,i2c_error_code) "
        "SELECT p.shot_id,p.event_sequence,MAX(p.received_monotonic_us),"
        "p.kind,p.reason,p.sensor_generation,p.sensor_sequence,p.adc_code,"
        "p.sensor_voltage_uv,ROUND(AVG(p.raw_pressure_millibar)),"
        "ROUND(AVG(p.filtered_pressure_millibar)),p.pressure_valid,"
        "p.calibration_version,p.quality_flags,p.count,"
        "p.loss_first_monotonic_us,p.loss_last_monotonic_us,"
        "p.i2c_operation,p.i2c_error_code "
        "FROM temp.coffee_pending_pressure_events p "
        "LEFT JOIN temp.coffee_pending_samples m ON m.shot_id=p.shot_id "
        "AND p.kind=1 AND p.pressure_valid=1 AND p.quality_flags=0 "
        "AND p.received_monotonic_us<=m.interval_end_us "
        "AND (p.received_monotonic_us>m.interval_start_us OR "
        "(m.sample_index=0 AND p.received_monotonic_us=m.interval_start_us)) "
        "WHERE p.shot_id=?1 GROUP BY p.shot_id,m.sample_index,"
        "CASE WHEN m.sample_index IS NULL THEN p.event_sequence END";
    if (rc == SQLITE_OK) rc = prepare(store, pressure_sql,
        &state->pressure_aggregate, "prepare pressure history aggregation");
    static const char scale_sql[] =
        "INSERT INTO main.shot_scale_events(shot_id,event_sequence,"
        "received_monotonic_us,kind,reason,address_type,address,"
        "connection_generation,scale_sequence,weight_cg,filtered_weight_cg,"
        "reported_flow_cg_s,scale_timer_ms,display_unit_code,battery_percent,"
        "smoothing,raw_byte_18,count,request_id,detail_status,quality_flags,"
        "loss_first_monotonic_us,loss_last_monotonic_us) "
        "SELECT p.shot_id,p.event_sequence,MAX(p.received_monotonic_us),"
        "p.kind,p.reason,p.address_type,p.address,p.connection_generation,"
        "p.scale_sequence,ROUND(AVG(p.weight_cg)),"
        "ROUND(AVG(p.filtered_weight_cg)),ROUND(AVG(p.reported_flow_cg_s)),"
        "p.scale_timer_ms,p.display_unit_code,p.battery_percent,p.smoothing,"
        "p.raw_byte_18,p.count,p.request_id,p.detail_status,p.quality_flags,"
        "p.loss_first_monotonic_us,p.loss_last_monotonic_us "
        "FROM temp.coffee_pending_scale_events p "
        "LEFT JOIN temp.coffee_pending_samples m ON m.shot_id=p.shot_id "
        "AND p.kind=1 AND p.quality_flags=0 "
        "AND p.received_monotonic_us<=m.interval_end_us "
        "AND (p.received_monotonic_us>m.interval_start_us OR "
        "(m.sample_index=0 AND p.received_monotonic_us=m.interval_start_us)) "
        "LEFT JOIN main.shots s ON s.id=p.shot_id "
        "AND p.kind=1 AND p.quality_flags=0 "
        "AND s.end_monotonic_us IS NOT NULL "
        "AND s.scale_tail_reason BETWEEN 3 AND 8 "
        "AND s.scale_tail_end_us IS NOT NULL "
        "AND p.received_monotonic_us>s.end_monotonic_us "
        "AND p.received_monotonic_us<=s.scale_tail_end_us "
        "AND ?2>0 "
        "WHERE p.shot_id=?1 GROUP BY p.shot_id,m.sample_index,"
        "CASE WHEN m.sample_index IS NULL AND s.id IS NOT NULL "
        "THEN (p.received_monotonic_us-s.end_monotonic_us-1)/?2 END,"
        "CASE WHEN m.sample_index IS NULL AND s.id IS NULL "
        "THEN p.event_sequence END";
    if (rc == SQLITE_OK) rc = prepare(store, scale_sql,
        &state->scale_aggregate, "prepare scale history aggregation");
    if (rc == SQLITE_OK) rc = prepare(store,
        "SELECT interval_end_us-interval_start_us "
        "FROM temp.coffee_pending_samples WHERE shot_id=?1 "
        "AND cycle_count=5 AND interval_end_us>interval_start_us "
        "ORDER BY sample_index DESC LIMIT 1",
        &state->tail_cadence, "prepare scale tail cadence");
    const char *const delete_sql[] = {
        "DELETE FROM temp.coffee_pending_thermal_samples WHERE shot_id=?",
        "DELETE FROM temp.coffee_pending_pressure_events WHERE shot_id=?",
        "DELETE FROM temp.coffee_pending_scale_events WHERE shot_id=?",
        "DELETE FROM temp.coffee_pending_samples WHERE shot_id=?",
        "DELETE FROM temp.coffee_pending_heat WHERE shot_id=?",
    };
    for (unsigned i = 0; i < 5 && rc == SQLITE_OK; ++i) {
        rc = prepare(store, delete_sql[i], &state->pending_delete[i],
                     "prepare TEMP shot cleanup");
    }
    if (rc == SQLITE_OK) rc = prepare(store,
        "SELECT last_sequence,status,sequence_contiguous,start_monotonic_us,"
        "end_monotonic_us,scale_tail_reason,scale_tail_end_us FROM main.shots WHERE id=?",
        &state->durable_sequence, "prepare durable shot sequence");
    if (rc == SQLITE_OK) rc = prepare(store,
        "UPDATE main.shots SET last_sequence=?,sequence_contiguous=? WHERE id=?",
        &state->durable_pressure_sequence_update, "prepare durable pressure sequence update");
    if (rc == SQLITE_OK) rc = prepare(store,
        "INSERT INTO temp.coffee_pending_heat VALUES(?,?,?,?,?)",
        &state->heat_insert, "prepare staged heat correction");
    if (rc == SQLITE_OK) rc = prepare(store,
        "SELECT event_sequence,at_us,quality_flags,invalidate_all "
        "FROM temp.coffee_pending_heat WHERE shot_id=?",
        &state->heat_read, "prepare staged heat correction lookup");
    if (rc == SQLITE_OK) rc = prepare(store,
        "UPDATE temp.coffee_pending_samples SET heat_percent=NULL,"
        "quality_flags=quality_flags|?3 WHERE shot_id=?1 AND event_sequence<?2 "
        "AND (?4 OR ((interval_start_us<?5 OR (sample_index=0 AND interval_start_us=?5)) "
        "AND interval_end_us>=?5))",
        &state->heat_invalidate, "prepare shot heat correction");
    return rc;
}

int execute_cached_for_shot(coffee_shot_store_t *store,
                            sqlite3_stmt *statement, const char *shot_id,
                            const char *operation) {
    int rc = reset_cached_statement(store, statement, operation);
    if (rc != SQLITE_OK) return rc;
    bind_text(statement, 1, shot_id);
    rc = sqlite3_step(statement);
    return finish_cached_statement(store, statement, rc, operation);
}

int execute_cached_for_shot_cadence(coffee_shot_store_t *store,
                                    sqlite3_stmt *statement,
                                    const char *shot_id, uint64_t cadence,
                                    const char *operation) {
    int rc = reset_cached_statement(store, statement, operation);
    if (rc != SQLITE_OK) return rc;
    bind_text(statement, 1, shot_id);
    sqlite3_bind_int64(statement, 2, static_cast<sqlite3_int64>(cadence));
    rc = sqlite3_step(statement);
    return finish_cached_statement(store, statement, rc, operation);
}

int read_tail_cadence(coffee_shot_store_t *store, const char *shot_id,
                      uint64_t *cadence) {
    if (s_admission_state == nullptr || cadence == nullptr)
        return SQLITE_MISUSE;
    sqlite3_stmt *statement = s_admission_state->tail_cadence;
    int rc = reset_cached_statement(store, statement,
                                    "reset scale tail cadence lookup");
    if (rc != SQLITE_OK) return rc;
    bind_text(statement, 1, shot_id);
    rc = sqlite3_step(statement);
    if (rc == SQLITE_ROW) {
        *cadence = static_cast<uint64_t>(sqlite3_column_int64(statement, 0));
        rc = SQLITE_OK;
    } else if (rc == SQLITE_DONE) {
        *cadence = 0;
        rc = SQLITE_OK;
    }
    const int reset_rc = sqlite3_reset(statement);
    const int clear_rc = sqlite3_clear_bindings(statement);
    if (rc == SQLITE_OK && reset_rc != SQLITE_OK) rc = reset_rc;
    if (rc == SQLITE_OK && clear_rc != SQLITE_OK) rc = clear_rc;
    return rc == SQLITE_OK ? SQLITE_OK :
        fail_sql(store, "read scale tail cadence", rc);
}

int clear_pending_rows(coffee_shot_store_t *store, const char *shot_id) {
    if (s_admission_state == nullptr || shot_id == nullptr) return SQLITE_OK;
    static const char *const operations[] = {
        "clear staged thermal samples",
        "clear staged pressure readings", "clear staged scale readings",
        "clear staged machine intervals", "clear staged heat corrections",
    };
    for (unsigned i = 0; i < 5; ++i) {
        int rc = execute_cached_for_shot(store,
            s_admission_state->pending_delete[i], shot_id, operations[i]);
        if (rc != SQLITE_OK) return rc;
    }
    return SQLITE_OK;
}

int validate_page(uint32_t offset, uint16_t limit, uint16_t maximum) {
    if (offset > kMaximumOffset || limit == 0 || limit > maximum) {
        return SQLITE_RANGE;
    }
    return SQLITE_OK;
}
