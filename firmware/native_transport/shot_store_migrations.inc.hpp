int migrate_schema_1_to_2(coffee_shot_store_t *store) {
    int rc = begin_transaction(store);
    if (rc != SQLITE_OK) return rc;
    rc = exec_sql(store,
        "ALTER TABLE shot_samples ADD COLUMN temperature_display_offset_c REAL;"
        "PRAGMA user_version=2;",
        "migrate shot display-offset provenance");
    if (rc != SQLITE_OK)
        return rollback_transaction(store, rc, "migrate shot provenance");
    return commit_transaction(store);
}

int migrate_schema_2_to_3(coffee_shot_store_t *store) {
    int rc = begin_transaction(store);
    if (rc != SQLITE_OK) return rc;
    rc = exec_sql(store,
        "ALTER TABLE shots ADD COLUMN scale_quality_flags INTEGER NOT NULL DEFAULT 0;"
        "ALTER TABLE shots ADD COLUMN scale_policy_revision INTEGER;"
        "ALTER TABLE shots ADD COLUMN scale_baseline_weight_cg INTEGER;"
        "ALTER TABLE shots ADD COLUMN scale_baseline_start_us INTEGER;"
        "ALTER TABLE shots ADD COLUMN scale_baseline_end_us INTEGER;"
        "ALTER TABLE shots ADD COLUMN cup_onset_us INTEGER;"
        "ALTER TABLE shots ADD COLUMN scale_tail_end_us INTEGER;"
        "ALTER TABLE shots ADD COLUMN last_weight_delta_cg INTEGER;"
        "ALTER TABLE shots ADD COLUMN final_yield_cg INTEGER;"
        "ALTER TABLE shots ADD COLUMN cup_duration_us INTEGER;",
        "migrate scale shot metadata");
    if (rc == SQLITE_OK) rc = create_scale_events_table_v3(store);
    if (rc == SQLITE_OK)
        rc = exec_sql(store, "PRAGMA user_version=3;", "mark scale schema version");
    if (rc != SQLITE_OK) return rollback_transaction(store, rc, "migrate scale schema");
    return commit_transaction(store);
}

int migrate_schema_3_to_4(coffee_shot_store_t *store) {
    int rc = begin_transaction(store);
    if (rc != SQLITE_OK) return rc;
    rc = exec_sql(store,
        "DROP INDEX shot_scale_events_by_time;"
        "ALTER TABLE shot_scale_events RENAME TO shot_scale_events_v3;",
        "stage scale event schema v4");
    if (rc == SQLITE_OK) rc = create_scale_events_table_v4(store);
    if (rc == SQLITE_OK) {
        rc = exec_sql(store,
            "INSERT INTO shot_scale_events(shot_id,event_sequence,"
            "received_monotonic_us,kind,reason,address_type,address,"
            "connection_generation,scale_sequence,weight_cg,filtered_weight_cg,"
            "reported_flow_cg_s,scale_timer_ms,display_unit_code,battery_percent,"
            "smoothing,raw_byte_18,count,request_id,detail_status,quality_flags,"
            "loss_first_monotonic_us,loss_last_monotonic_us) "
            "SELECT shot_id,event_sequence,received_monotonic_us,kind,reason,"
            "address_type,address,connection_generation,scale_sequence,weight_cg,"
            "filtered_weight_cg,reported_flow_cg_s,scale_timer_ms,display_unit_code,"
            "battery_percent,smoothing,raw_byte_18,count,request_id,detail_status,"
            "quality_flags,NULL,NULL FROM shot_scale_events_v3;"
            "DROP TABLE shot_scale_events_v3;"
            "PRAGMA user_version=4;",
            "migrate scale event rows to schema v4");
    }
    if (rc != SQLITE_OK)
        return rollback_transaction(store, rc, "migrate scale event schema v4");
    return commit_transaction(store);
}

int migrate_schema_4_to_5(coffee_shot_store_t *store) {
    int rc = begin_transaction(store);
    if (rc != SQLITE_OK) return rc;
    rc = exec_sql(store,
        "ALTER TABLE shots ADD COLUMN scale_tail_reason INTEGER CHECK("
        "scale_tail_reason IS NULL OR scale_tail_reason BETWEEN 0 AND 8);"
        "DROP INDEX shot_scale_events_by_time;"
        "ALTER TABLE shot_scale_events RENAME TO shot_scale_events_v4;",
        "stage scale tail and discontinuity schema v5");
    if (rc == SQLITE_OK) rc = create_scale_events_table(store);
    if (rc == SQLITE_OK) {
        rc = exec_sql(store,
            "INSERT INTO shot_scale_events(shot_id,event_sequence,"
            "received_monotonic_us,kind,reason,address_type,address,"
            "connection_generation,scale_sequence,weight_cg,filtered_weight_cg,"
            "reported_flow_cg_s,scale_timer_ms,display_unit_code,battery_percent,"
            "smoothing,raw_byte_18,count,request_id,detail_status,quality_flags,"
            "loss_first_monotonic_us,loss_last_monotonic_us) "
            "SELECT shot_id,event_sequence,received_monotonic_us,kind,reason,"
            "address_type,address,connection_generation,scale_sequence,weight_cg,"
            "filtered_weight_cg,reported_flow_cg_s,scale_timer_ms,display_unit_code,"
            "battery_percent,smoothing,raw_byte_18,count,request_id,detail_status,"
            "quality_flags,loss_first_monotonic_us,loss_last_monotonic_us "
            "FROM shot_scale_events_v4;"
            "DROP TABLE shot_scale_events_v4;"
            "PRAGMA user_version=5;",
            "migrate scale tail and discontinuity rows to schema v5");
    }
    if (rc != SQLITE_OK)
        return rollback_transaction(store, rc, "migrate scale tail schema v5");
    return commit_transaction(store);
}

int migrate_schema_5_to_6(coffee_shot_store_t *store) {
    int rc = begin_transaction(store);
    if (rc != SQLITE_OK) return rc;
    rc = exec_sql(store,
        "ALTER TABLE recipe_revisions ADD COLUMN target_temperature_c REAL;"
        "PRAGMA user_version=6;",
        "migrate recipe target temperature schema v6");
    if (rc != SQLITE_OK)
        return rollback_transaction(store, rc, "migrate recipe temperature schema v6");
    return commit_transaction(store);
}

int migrate_schema_6_to_7(coffee_shot_store_t *store) {
    int rc = begin_transaction(store);
    if (rc != SQLITE_OK) return rc;
    rc = exec_sql(store,
        "CREATE TABLE IF NOT EXISTS stop_learning_state("
        "id INTEGER PRIMARY KEY CHECK(id=1),"
        "schema_version INTEGER NOT NULL CHECK(schema_version=1),"
        "revision INTEGER NOT NULL CHECK(revision>0),"
        "profile_key TEXT NOT NULL,"
        "correction_cg INTEGER NOT NULL CHECK(correction_cg BETWEEN -300 AND 300),"
        "last_trained_shot_id TEXT NOT NULL DEFAULT '');"
        "PRAGMA user_version=7;",
        "create bounded stop learning state schema v7");
    if (rc != SQLITE_OK)
        return rollback_transaction(store, rc, "migrate stop learning schema v7");
    return commit_transaction(store);
}

int migrate_schema_7_to_8(coffee_shot_store_t *store) {
    int rc = begin_transaction(store);
    if (rc != SQLITE_OK) return rc;
    rc = exec_sql(store,
        "CREATE TABLE IF NOT EXISTS temperature_learning_state("
        "id INTEGER PRIMARY KEY CHECK(id=1),"
        "schema_version INTEGER NOT NULL CHECK(schema_version=1),"
        "revision INTEGER NOT NULL CHECK(revision>0),"
        "profile_key TEXT NOT NULL,"
        "multiplier_ppm INTEGER NOT NULL CHECK(multiplier_ppm BETWEEN 500000 AND 1250000),"
        "last_trained_shot_id TEXT NOT NULL DEFAULT '',"
        "last_target_milli_c INTEGER NOT NULL DEFAULT 0,"
        "last_mean_error_milli_c INTEGER NOT NULL DEFAULT 0,"
        "last_peak_temperature_milli_c INTEGER NOT NULL DEFAULT 0,"
        "last_change_ppm INTEGER NOT NULL DEFAULT 0,"
        "last_sample_count INTEGER NOT NULL DEFAULT 0,"
        "last_saturation_permille INTEGER NOT NULL DEFAULT 0 CHECK(last_saturation_permille BETWEEN 0 AND 1000),"
        "last_duration_us INTEGER NOT NULL DEFAULT 0,"
        "update_reason INTEGER NOT NULL DEFAULT 0);"
        "PRAGMA user_version=8;",
        "create bounded temperature learning state schema v8");
    if (rc != SQLITE_OK)
        return rollback_transaction(store, rc,
                                    "migrate temperature learning schema v8");
    return commit_transaction(store);
}

int migrate_schema_8_to_9(coffee_shot_store_t *store) {
    int rc = begin_transaction(store);
    if (rc != SQLITE_OK) return rc;
    rc = exec_sql(store,
        "ALTER TABLE recipe_revisions ADD COLUMN pump_strength_percent "
        "INTEGER NOT NULL DEFAULT 100 CHECK(pump_strength_percent BETWEEN 0 AND 100);"
        "PRAGMA user_version=9;",
        "migrate recipe pump strength schema v9");
    if (rc != SQLITE_OK)
        return rollback_transaction(store, rc,
                                    "migrate recipe pump strength schema v9");
    return commit_transaction(store);
}

int migrate_schema_9_to_10(coffee_shot_store_t *store) {
    int rc = begin_transaction(store);
    if (rc != SQLITE_OK) return rc;
    rc = exec_sql(store,
        "ALTER TABLE shot_samples ADD COLUMN pump_strength_percent INTEGER "
        "CHECK(pump_strength_percent IS NULL OR "
        "pump_strength_percent BETWEEN 0 AND 100);"
        "PRAGMA user_version=10;",
        "migrate requested pump strength per shot sample schema v10");
    if (rc != SQLITE_OK)
        return rollback_transaction(store, rc,
                                    "migrate shot sample pump strength schema v10");
    return commit_transaction(store);
}

int migrate_schema_10_to_11(coffee_shot_store_t *store) {
    int rc = begin_transaction(store);
    if (rc != SQLITE_OK) return rc;
    rc = create_pressure_events_table(store);
    if (rc == SQLITE_OK)
        rc = exec_sql(store, "PRAGMA user_version=11;",
                      "mark pressure recording schema version");
    if (rc != SQLITE_OK)
        return rollback_transaction(store, rc,
                                    "migrate pressure recording schema v11");
    return commit_transaction(store);
}

int migrate_schema_11_to_12(coffee_shot_store_t *store) {
    int rc = begin_transaction(store);
    if (rc != SQLITE_OK) return rc;
    rc = exec_sql(store,
        "ALTER TABLE recipe_revisions ADD COLUMN preinfusion_enabled "
        "INTEGER NOT NULL DEFAULT 0 CHECK(preinfusion_enabled IN (0,1));"
        "ALTER TABLE recipe_revisions ADD COLUMN preinfusion_start_percent "
        "INTEGER NOT NULL DEFAULT 30 CHECK(preinfusion_start_percent BETWEEN 1 AND 100);"
        "ALTER TABLE recipe_revisions ADD COLUMN preinfusion_target_pressure_mbar "
        "INTEGER NOT NULL DEFAULT 3000 CHECK(preinfusion_target_pressure_mbar BETWEEN 100 AND 11000);"
        "ALTER TABLE recipe_revisions ADD COLUMN bloom_duration_s REAL "
        "NOT NULL DEFAULT 5.0 CHECK(bloom_duration_s>=0.1 AND bloom_duration_s<=30);"
        "ALTER TABLE shots ADD COLUMN bloom_start_us INTEGER;"
        "ALTER TABLE shots ADD COLUMN bloom_end_us INTEGER;"
        "ALTER TABLE shots ADD COLUMN normal_brew_start_us INTEGER;"
        "ALTER TABLE shots ADD COLUMN preinfusion_failure_reason INTEGER "
        "NOT NULL DEFAULT 0 CHECK(preinfusion_failure_reason BETWEEN 0 AND 4);"
        "ALTER TABLE shots ADD COLUMN preinfusion_stop_request_failed INTEGER "
        "NOT NULL DEFAULT 0 CHECK(preinfusion_stop_request_failed IN (0,1));"
        "PRAGMA user_version=12;",
        "migrate recipe preinfusion and shot phase schema v12");
    if (rc != SQLITE_OK)
        return rollback_transaction(store, rc,
                                    "migrate preinfusion schema v12");
    return commit_transaction(store);
}

int migrate_schema_12_to_13(coffee_shot_store_t *store) {
    int rc = begin_transaction(store);
    if (rc != SQLITE_OK) return rc;
    rc = exec_sql(store,
        "CREATE TABLE shot_flow_debug_events("
        "shot_id TEXT NOT NULL,event_sequence INTEGER NOT NULL CHECK(event_sequence>=0),"
        "event_at_us INTEGER NOT NULL CHECK(event_at_us>=0),"
        "kind INTEGER NOT NULL CHECK(kind BETWEEN 1 AND 4),"
        "format_version INTEGER NOT NULL CHECK(format_version=1),"
        "payload BLOB NOT NULL CHECK(length(payload) BETWEEN 1 AND 384),"
        "PRIMARY KEY(shot_id,event_sequence),"
        "FOREIGN KEY(shot_id) REFERENCES shots(id) ON UPDATE RESTRICT ON DELETE CASCADE"
        ");"
        "CREATE INDEX shot_flow_debug_events_by_time ON "
        "shot_flow_debug_events(shot_id,event_at_us,event_sequence);"
        "PRAGMA user_version=13;",
        "migrate shot flow debug schema v13");
    if (rc != SQLITE_OK)
        return rollback_transaction(store, rc,
                                    "migrate shot flow debug schema v13");
    return commit_transaction(store);
}

int migrate_schema_13_to_14(coffee_shot_store_t *store) {
    int rc = begin_transaction(store);
    if (rc != SQLITE_OK) return rc;
    rc = exec_sql(store,
        "ALTER TABLE shots ADD COLUMN requested_monotonic_us INTEGER "
        "NOT NULL DEFAULT 0;"
        "ALTER TABLE shots ADD COLUMN admission_monotonic_us INTEGER "
        "NOT NULL DEFAULT 0;"
        "PRAGMA user_version=14;",
        "migrate native brew lifecycle timestamps v14");
    if (rc != SQLITE_OK)
        return rollback_transaction(store, rc,
                                    "migrate native brew lifecycle timestamps");
    return commit_transaction(store);
}

int migrate_schema_14_to_15(coffee_shot_store_t *store) {
    int rc = begin_transaction(store);
    if (rc != SQLITE_OK) return rc;
    rc = exec_sql(store,
        "CREATE TABLE shot_thermal_samples("
        "shot_id TEXT NOT NULL,trace_index INTEGER NOT NULL CHECK(trace_index>=0),"
        "at_us INTEGER NOT NULL CHECK(at_us>=0),"
        "phase INTEGER NOT NULL CHECK(phase BETWEEN 1 AND 5),"
        "close_reason INTEGER NOT NULL DEFAULT 0 CHECK(close_reason BETWEEN 0 AND 7),"
        "sensor_temperature_milli_c INTEGER,display_offset_milli_c INTEGER,"
        "heater_request_permille INTEGER CHECK(heater_request_permille IS NULL OR "
        "heater_request_permille BETWEEN 0 AND 1000),"
        "heater_actual_permille INTEGER CHECK(heater_actual_permille IS NULL OR "
        "heater_actual_permille BETWEEN 0 AND 1000),"
        "heater_owner_id INTEGER NOT NULL DEFAULT 0 CHECK(heater_owner_id>=0),"
        "pump_on INTEGER NOT NULL CHECK(pump_on IN (0,1)),"
        "valve_on INTEGER NOT NULL CHECK(valve_on IN (0,1)),"
        "path_owner_id INTEGER NOT NULL DEFAULT 0 CHECK(path_owner_id>=0),"
        "reported_output_flow_at_us INTEGER CHECK(reported_output_flow_at_us IS NULL OR "
        "reported_output_flow_at_us>=0),reported_output_flow_cg_s INTEGER,"
        "reported_output_flow_source INTEGER NOT NULL DEFAULT 0 "
        "CHECK(reported_output_flow_source BETWEEN 0 AND 2),"
        "pump_inlet_estimate_at_us INTEGER CHECK(pump_inlet_estimate_at_us IS NULL OR "
        "pump_inlet_estimate_at_us>=0),pump_inlet_estimate_milli_g_s INTEGER,"
        "pump_inlet_estimate_source INTEGER NOT NULL DEFAULT 0 "
        "CHECK(pump_inlet_estimate_source BETWEEN 0 AND 2),"
        "water_load_milli_g_s INTEGER,water_load_source INTEGER NOT NULL DEFAULT 0 "
        "CHECK(water_load_source BETWEEN 0 AND 2),"
        "lost_before INTEGER NOT NULL DEFAULT 0 CHECK(lost_before>=0),"
        "PRIMARY KEY(shot_id,trace_index),"
        "FOREIGN KEY(shot_id) REFERENCES shots(id) ON UPDATE RESTRICT ON DELETE CASCADE"
        ");"
        "CREATE INDEX shot_thermal_samples_by_time ON "
        "shot_thermal_samples(shot_id,at_us,trace_index);"
        "PRAGMA user_version=15;",
        "migrate thermal trace schema v15");
    if (rc != SQLITE_OK)
        return rollback_transaction(store, rc,
                                    "migrate thermal trace schema v15");
    return commit_transaction(store);
}

int migrate_schema_15_to_16(coffee_shot_store_t *store) {
    int rc = begin_transaction(store);
    if (rc != SQLITE_OK) return rc;
    rc = exec_sql(store,
        "DROP INDEX shot_thermal_samples_by_time;"
        "CREATE TABLE shot_thermal_samples_v16("
        "shot_id TEXT NOT NULL,trace_index INTEGER NOT NULL CHECK(trace_index>=0),"
        "at_us INTEGER NOT NULL CHECK(at_us>=0),"
        "phase INTEGER NOT NULL CHECK(phase BETWEEN 1 AND 5),"
        "close_reason INTEGER NOT NULL DEFAULT 0 CHECK(close_reason BETWEEN 0 AND 7),"
        "sensor_temperature_milli_c INTEGER,display_offset_milli_c INTEGER,"
        "heater_request_permille INTEGER CHECK(heater_request_permille IS NULL OR "
        "heater_request_permille BETWEEN 0 AND 1000),"
        "heater_actual_permille INTEGER CHECK(heater_actual_permille IS NULL OR "
        "heater_actual_permille BETWEEN 0 AND 1000),"
        "heater_owner_id INTEGER NOT NULL DEFAULT 0 CHECK(heater_owner_id>=0),"
        "pump_on INTEGER NOT NULL CHECK(pump_on IN (0,1)),"
        "valve_on INTEGER NOT NULL CHECK(valve_on IN (0,1)),"
        "path_owner_id INTEGER NOT NULL DEFAULT 0 CHECK(path_owner_id>=0),"
        "reported_output_flow_at_us INTEGER CHECK(reported_output_flow_at_us IS NULL OR "
        "reported_output_flow_at_us>=0),reported_output_flow_cg_s INTEGER,"
        "reported_output_flow_source INTEGER NOT NULL DEFAULT 0 "
        "CHECK(reported_output_flow_source BETWEEN 0 AND 2),"
        "pump_inlet_estimate_at_us INTEGER CHECK(pump_inlet_estimate_at_us IS NULL OR "
        "pump_inlet_estimate_at_us>=0),pump_inlet_estimate_milli_g_s INTEGER,"
        "pump_inlet_estimate_source INTEGER NOT NULL DEFAULT 0 "
        "CHECK(pump_inlet_estimate_source BETWEEN 0 AND 2),"
        "water_load_milli_g_s INTEGER,water_load_source INTEGER NOT NULL DEFAULT 0 "
        "CHECK(water_load_source BETWEEN 0 AND 2),"
        "lost_before INTEGER NOT NULL DEFAULT 0 CHECK(lost_before>=0),"
        "PRIMARY KEY(shot_id,trace_index));"
        "INSERT INTO shot_thermal_samples_v16 SELECT * FROM shot_thermal_samples;"
        "DROP TABLE shot_thermal_samples;"
        "ALTER TABLE shot_thermal_samples_v16 RENAME TO shot_thermal_samples;"
        "CREATE INDEX shot_thermal_samples_by_time ON "
        "shot_thermal_samples(shot_id,at_us,trace_index);"
        "DELETE FROM shot_thermal_samples WHERE NOT EXISTS("
        "SELECT 1 FROM shots WHERE shots.id=shot_thermal_samples.shot_id);"
        "PRAGMA user_version=16;",
        "migrate thermal pre-start staging schema v16");
    if (rc != SQLITE_OK)
        return rollback_transaction(store, rc,
                                    "migrate thermal pre-start staging schema");
    return commit_transaction(store);
}

int migrate_schema_16_to_17(coffee_shot_store_t *store) {
    int rc = begin_transaction(store);
    if (rc != SQLITE_OK) return rc;
    rc = exec_sql(store,
        "ALTER TABLE temperature_learning_state ADD COLUMN "
        "thermal_model_available INTEGER NOT NULL DEFAULT 0 CHECK(thermal_model_available IN (0,1));"
        "ALTER TABLE temperature_learning_state ADD COLUMN "
        "heater_gain_micro_c_s INTEGER NOT NULL DEFAULT 847400 CHECK(heater_gain_micro_c_s BETWEEN 1 AND 4294967295);"
        "ALTER TABLE temperature_learning_state ADD COLUMN "
        "heater_delay_ms INTEGER NOT NULL DEFAULT 17471 CHECK(heater_delay_ms BETWEEN 0 AND 30000);"
        "ALTER TABLE temperature_learning_state ADD COLUMN "
        "thermal_fit_rmse_milli_c INTEGER NOT NULL DEFAULT 0 CHECK(thermal_fit_rmse_milli_c>=0);"
        "ALTER TABLE temperature_learning_state ADD COLUMN "
        "thermal_fit_support_count INTEGER NOT NULL DEFAULT 0 CHECK(thermal_fit_support_count>=0);"
        "ALTER TABLE temperature_learning_state ADD COLUMN "
        "thermal_fit_sample_count INTEGER NOT NULL DEFAULT 0 CHECK(thermal_fit_sample_count>=0);"
        "ALTER TABLE temperature_learning_state ADD COLUMN "
        "thermal_fit_delay_grid_index INTEGER NOT NULL DEFAULT 0 CHECK(thermal_fit_delay_grid_index BETWEEN 0 AND 30);"
        "ALTER TABLE temperature_learning_state ADD COLUMN "
        "thermal_fit_reason INTEGER NOT NULL DEFAULT 0 CHECK(thermal_fit_reason BETWEEN 0 AND 9);"
        "ALTER TABLE temperature_learning_state ADD COLUMN "
        "thermal_fit_shot_id TEXT NOT NULL DEFAULT '';"
        "ALTER TABLE temperature_learning_state ADD COLUMN "
        "thermal_fit_recipe_id TEXT NOT NULL DEFAULT '';"
        "ALTER TABLE temperature_learning_state ADD COLUMN "
        "thermal_fit_recipe_revision INTEGER NOT NULL DEFAULT 0 CHECK(thermal_fit_recipe_revision>=0);"
        "PRAGMA user_version=17;",
        "migrate learned thermal response model schema v17");
    if (rc != SQLITE_OK)
        return rollback_transaction(store, rc,
                                    "migrate learned thermal response model");
    return commit_transaction(store);
}

int migrate_schema_17_to_18(coffee_shot_store_t *store) {
    int rc = begin_transaction(store);
    if (rc != SQLITE_OK) return rc;
    rc = exec_sql(store,
        "CREATE TABLE temperature_learning_state_v18("
        "id INTEGER PRIMARY KEY CHECK(id=1),"
        "schema_version INTEGER NOT NULL CHECK(schema_version=1),"
        "revision INTEGER NOT NULL CHECK(revision>0),"
        "profile_key TEXT NOT NULL,"
        "multiplier_ppm INTEGER NOT NULL CHECK(multiplier_ppm BETWEEN 500000 AND 1250000),"
        "last_trained_shot_id TEXT NOT NULL DEFAULT '',"
        "last_target_milli_c INTEGER NOT NULL DEFAULT 0,"
        "last_mean_error_milli_c INTEGER NOT NULL DEFAULT 0,"
        "last_peak_temperature_milli_c INTEGER NOT NULL DEFAULT 0,"
        "last_change_ppm INTEGER NOT NULL DEFAULT 0,"
        "last_sample_count INTEGER NOT NULL DEFAULT 0,"
        "last_saturation_permille INTEGER NOT NULL DEFAULT 0 CHECK(last_saturation_permille BETWEEN 0 AND 1000),"
        "last_duration_us INTEGER NOT NULL DEFAULT 0,"
        "update_reason INTEGER NOT NULL DEFAULT 0,"
        "thermal_model_available INTEGER NOT NULL DEFAULT 0 CHECK(thermal_model_available IN (0,1)),"
        "heater_gain_micro_c_s INTEGER NOT NULL DEFAULT 847400 CHECK(heater_gain_micro_c_s BETWEEN 1 AND 4294967295),"
        "heater_delay_ms INTEGER NOT NULL DEFAULT 17471 CHECK(heater_delay_ms BETWEEN 0 AND 30000),"
        "thermal_fit_rmse_milli_c INTEGER NOT NULL DEFAULT 0 CHECK(thermal_fit_rmse_milli_c>=0),"
        "thermal_fit_support_count INTEGER NOT NULL DEFAULT 0 CHECK(thermal_fit_support_count>=0),"
        "thermal_fit_sample_count INTEGER NOT NULL DEFAULT 0 CHECK(thermal_fit_sample_count>=0),"
        "thermal_fit_delay_grid_index INTEGER NOT NULL DEFAULT 0 CHECK(thermal_fit_delay_grid_index BETWEEN 0 AND 30),"
        "thermal_fit_reason INTEGER NOT NULL DEFAULT 0 CHECK(thermal_fit_reason BETWEEN 0 AND 9),"
        "thermal_fit_shot_id TEXT NOT NULL DEFAULT '',"
        "thermal_fit_recipe_id TEXT NOT NULL DEFAULT '',"
        "thermal_fit_recipe_revision INTEGER NOT NULL DEFAULT 0 CHECK(thermal_fit_recipe_revision>=0));"
        "INSERT INTO temperature_learning_state_v18 SELECT * FROM temperature_learning_state;"
        "DROP TABLE temperature_learning_state;"
        "ALTER TABLE temperature_learning_state_v18 RENAME TO temperature_learning_state;"
        "PRAGMA user_version=18;",
        "migrate thermal fit model bounds schema v18");
    if (rc != SQLITE_OK)
        return rollback_transaction(store, rc,
                                    "migrate thermal fit model bounds");
    return commit_transaction(store);
}

int migrate_schema_18_to_19(coffee_shot_store_t *store) {
    int rc = begin_transaction(store);
    if (rc != SQLITE_OK) return rc;
    rc = exec_sql(store,
        "ALTER TABLE recipe_revisions ADD COLUMN profile_kind INTEGER NOT NULL DEFAULT 0 CHECK(profile_kind BETWEEN 0 AND 2);"
        "ALTER TABLE recipe_revisions ADD COLUMN stage_count INTEGER NOT NULL DEFAULT 0;"
        "ALTER TABLE recipe_revisions ADD COLUMN profile_program BLOB;"
        "CREATE TABLE recipe_profile_text_chunks("
        "recipe_id TEXT NOT NULL,revision INTEGER NOT NULL,chunk_index INTEGER NOT NULL,"
        "content BLOB NOT NULL,"
        "PRIMARY KEY(recipe_id,revision,chunk_index),"
        "FOREIGN KEY(recipe_id,revision) REFERENCES recipe_revisions(recipe_id,revision));"
        "CREATE TRIGGER recipe_profile_text_no_update BEFORE UPDATE ON recipe_profile_text_chunks"
        " BEGIN SELECT RAISE(ABORT,'recipe profiles are immutable'); END;"
        "CREATE TRIGGER recipe_profile_text_no_delete BEFORE DELETE ON recipe_profile_text_chunks"
        " BEGIN SELECT RAISE(ABORT,'recipe profiles are immutable'); END;"
        "ALTER TABLE shots ADD COLUMN stage_trace BLOB;"
        "PRAGMA user_version=19;",
        "add staged recipe revisions");
    if (rc != SQLITE_OK) return rollback_transaction(store, rc, "add staged recipe revisions");
    return commit_transaction(store);
}

int migrate_schema_19_to_20(coffee_shot_store_t *store) {
    int rc = begin_transaction(store);
    if (rc != SQLITE_OK) return rc;
    rc = exec_sql(store,
        "CREATE INDEX shots_by_utc_id ON shots(start_utc_us DESC,id DESC);"
        "PRAGMA user_version=20;",
        "index shots by UTC start for statistics pages");
    if (rc != SQLITE_OK)
        return rollback_transaction(store, rc,
                                    "index shots by UTC start");
    return commit_transaction(store);
}
int migrate_schema_20_to_21(coffee_shot_store_t *store) {
    int rc = begin_transaction(store);
    if (rc != SQLITE_OK) return rc;
    rc = exec_sql(store,
        "CREATE TABLE shot_reviews("
        "shot_id TEXT PRIMARY KEY REFERENCES shots(id) ON DELETE CASCADE,"
        "revision INTEGER NOT NULL,overall INTEGER NOT NULL,sweetness INTEGER NOT NULL,"
        "smoothness INTEGER NOT NULL,acidity INTEGER NOT NULL,notes TEXT NOT NULL);"
        "PRAGMA user_version=21;", "create shot reviews");
    if (rc != SQLITE_OK) return rollback_transaction(store, rc, "create shot reviews");
    return commit_transaction(store);
}

int migrate_schema_21_to_22(coffee_shot_store_t *store) {
    int rc = begin_transaction(store);
    if (rc != SQLITE_OK) return rc;
    rc = exec_sql(store,
        "ALTER TABLE shot_reviews ADD COLUMN modifier TEXT "
        "CHECK(modifier IN ('cappuccino','americano','milk','sugar'));"
        "PRAGMA user_version=22;", "add shot review modifier");
    if (rc != SQLITE_OK) return rollback_transaction(store, rc, "add shot review modifier");
    return commit_transaction(store);
}

int migrate_schema_22_to_23(coffee_shot_store_t *store) {
    int rc = begin_transaction(store);
    if (rc != SQLITE_OK) return rc;
    rc = exec_sql(store,
        "ALTER TABLE recipe_revisions ADD COLUMN pressurized_bloom_duration_s "
        "REAL NOT NULL DEFAULT 0.0 CHECK(pressurized_bloom_duration_s>=0 "
        "AND pressurized_bloom_duration_s<=30);"
        "PRAGMA user_version=23;", "add pressurized bloom recipe duration");
    if (rc != SQLITE_OK)
        return rollback_transaction(store, rc,
                                    "add pressurized bloom recipe duration");
    return commit_transaction(store);
}

int migrate_schema_23_to_24(coffee_shot_store_t *store) {
    int rc = begin_transaction(store);
    if (rc != SQLITE_OK) return rc;
    rc = exec_sql(store,
        "ALTER TABLE shots ADD COLUMN stop_reason TEXT;"
        "PRAGMA user_version=24;", "add native shot stop reason");
    if (rc != SQLITE_OK)
        return rollback_transaction(store, rc, "add native shot stop reason");
    return commit_transaction(store);
}

// Both columns are optional and v24 writers name their insert columns. Keep
// the store readable by the previous GOOD image if installation rolls back.
int ensure_pressure_i2c_columns(coffee_shot_store_t *store) {
    int rc = sqlite3_table_column_metadata(db(store), "main",
        "shot_pressure_events", "i2c_operation", nullptr, nullptr,
        nullptr, nullptr, nullptr);
    if (rc != SQLITE_ERROR) return rc;
    rc = begin_transaction(store);
    if (rc != SQLITE_OK) return rc;
    rc = exec_sql(store,
        "ALTER TABLE shot_pressure_events ADD COLUMN i2c_operation INTEGER;"
        "ALTER TABLE shot_pressure_events ADD COLUMN i2c_error_code INTEGER;",
        "add pressure I2C diagnostics");
    if (rc != SQLITE_OK)
        return rollback_transaction(store, rc, "add pressure I2C diagnostics");
    return commit_transaction(store);
}
