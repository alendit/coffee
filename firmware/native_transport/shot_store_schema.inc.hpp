bool text_fits(const char *value, size_t capacity, bool allow_empty = false) {
    if (value == nullptr) return false;
    size_t length = strnlen(value, capacity);
    if (length >= capacity || (!allow_empty && length == 0)) return false;
    for (size_t i = 0; i < length; ++i) {
        unsigned char character = static_cast<unsigned char>(value[i]);
        if (character < 0x20 || character == 0x7f) return false;
    }
    return true;
}

bool valid_entity_id(const char *id) {
    if (!text_fits(id, COFFEE_SHOT_ID_BYTES)) return false;
    for (const unsigned char *p =
             reinterpret_cast<const unsigned char *>(id); *p != 0; ++p) {
        if (!((*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9') ||
              *p == '-' || *p == '_')) return false;
    }
    return true;
}

bool valid_recipe_input(const coffee_shot_recipe_input_t *input) {
    const bool stage_or_draft = input != nullptr && input->profile != nullptr;
    if (input == nullptr || !valid_entity_id(input->id) ||
        strcmp(input->id, kUnspecifiedId) == 0 ||
        !text_fits(input->name, sizeof(input->name)) ||
        !text_fits(input->coffee_kind, sizeof(input->coffee_kind), stage_or_draft) ||
        !text_fits(input->coffee_beans, sizeof(input->coffee_beans), stage_or_draft) ||
        !isfinite(input->coffee_weight_g) || input->coffee_weight_g < 0.0f ||
        input->coffee_weight_g > 100.0f || input->grind_number > 31 ||
        (input->grind_letter && (input->grind_letter < 'A' || input->grind_letter > 'I')) ||
        !isfinite(input->target_time_s) ||
        input->target_time_s < 0.0f || input->target_time_s > 600.0f ||
        !isfinite(input->target_output_g) || input->target_output_g < 0.0f ||
        input->target_output_g > 2000.0f ||
        !isfinite(input->target_temperature_c) ||
        input->target_temperature_c < 0.0f ||
        input->target_temperature_c > 150.0f ||
        input->pump_strength_percent > 100U ||
        input->preinfusion_enabled > 1U ||
        input->preinfusion_start_percent < 1U ||
        input->preinfusion_start_percent > 100U ||
        input->preinfusion_target_pressure_mbar < 100U ||
        input->preinfusion_target_pressure_mbar > 11000U ||
        !isfinite(input->bloom_duration_s) ||
        input->bloom_duration_s < 0.1f ||
        input->bloom_duration_s > 30.0f ||
        !isfinite(input->pressurized_bloom_duration_s) ||
        input->pressurized_bloom_duration_s < 0.0f ||
        input->pressurized_bloom_duration_s > 30.0f) return false;
    if (!stage_or_draft)
        return input->coffee_weight_g > 0.0f && input->grind_number > 0 &&
            input->grind_letter != '\0' && input->target_time_s > 0.0f &&
            input->target_output_g > 0.0f;
    const auto &profile = *input->profile;
    return !input->preinfusion_enabled && profile.text != nullptr &&
        profile.text_length > 0 && profile.text_length <= COFFEE_RECIPE_PROFILE_MAX_TEXT &&
        ((profile.kind == COFFEE_RECIPE_DRAFT && profile.program.version == 0) ||
         (profile.kind == COFFEE_RECIPE_STAGES && coffee_profile_program_valid(&profile.program)));
}

bool normalize_recipe_input(const coffee_shot_recipe_input_t *input,
                            coffee_shot_recipe_input_t *normalized) {
    if (input == nullptr || normalized == nullptr) return false;
    *normalized = *input;
    if (normalized->preinfusion_enabled == 0 &&
        normalized->preinfusion_start_percent == 0 &&
        normalized->preinfusion_target_pressure_mbar == 0 &&
        normalized->bloom_duration_s == 0.0f) {
        normalized->preinfusion_start_percent = 30U;
        normalized->preinfusion_target_pressure_mbar = 3000U;
        normalized->bloom_duration_s = 5.0f;
    }
    return valid_recipe_input(normalized);
}

void bind_text(sqlite3_stmt *statement, int index, const char *value) {
    sqlite3_bind_text(statement, index, value, -1, SQLITE_TRANSIENT);
}

int pragma_integer(coffee_shot_store_t *store, const char *sql, int *value) {
    sqlite3_stmt *statement = nullptr;
    int rc = prepare(store, sql, &statement, "read database setting");
    if (rc != SQLITE_OK) return rc;
    rc = sqlite3_step(statement);
    if (rc == SQLITE_ROW) {
        *value = sqlite3_column_int(statement, 0);
        rc = SQLITE_OK;
    } else if (rc == SQLITE_DONE) {
        rc = SQLITE_ERROR;
    }
    return finish_statement(store, statement, rc, "read database setting");
}

int pragma_text_is(coffee_shot_store_t *store, const char *sql,
                   const char *expected) {
    sqlite3_stmt *statement = nullptr;
    int rc = prepare(store, sql, &statement, "verify database setting");
    if (rc != SQLITE_OK) return rc;
    rc = sqlite3_step(statement);
    if (rc == SQLITE_ROW) {
        const unsigned char *text = sqlite3_column_text(statement, 0);
        rc = text != nullptr && strcmp(reinterpret_cast<const char *>(text),
                                       expected) == 0 ? SQLITE_OK : SQLITE_ERROR;
    } else if (rc == SQLITE_DONE) {
        rc = SQLITE_ERROR;
    }
    return finish_statement(store, statement, rc, "verify database setting");
}

int check_quick_integrity(coffee_shot_store_t *store) {
    sqlite3_stmt *statement = nullptr;
    int rc = prepare(store, "PRAGMA quick_check(1)", &statement,
                     "check database integrity");
    if (rc != SQLITE_OK) return rc;
    rc = sqlite3_step(statement);
    char detail[COFFEE_SHOT_ERROR_BYTES] = {};
    if (rc == SQLITE_ROW) {
        const unsigned char *text = sqlite3_column_text(statement, 0);
        rc = text != nullptr && strcmp(reinterpret_cast<const char *>(text),
                                       "ok") == 0 ? SQLITE_OK : SQLITE_CORRUPT;
        if (rc != SQLITE_OK && text != nullptr)
            {
                coffee_text_t output_text = coffee_text_begin(detail, sizeof(detail));
                coffee_text_append(&output_text, "database integrity check: ");
                coffee_text_append(&output_text, reinterpret_cast<const char *>(text));
            }
    } else if (rc == SQLITE_DONE) {
        rc = SQLITE_CORRUPT;
    }
    rc = finish_statement(store, statement, rc, "check database integrity");
    if (detail[0] != '\0') copy_error(store, detail);
    return rc;
}

int schema_object_count(coffee_shot_store_t *store, int *count) {
    sqlite3_stmt *statement = nullptr;
    int rc = prepare(store,
        "SELECT count(*) FROM sqlite_master WHERE name NOT LIKE 'sqlite_%'",
        &statement, "inspect empty schema");
    if (rc != SQLITE_OK) return rc;
    rc = sqlite3_step(statement);
    if (rc == SQLITE_ROW) {
        *count = sqlite3_column_int(statement, 0);
        rc = SQLITE_OK;
    } else if (rc == SQLITE_DONE) {
        rc = SQLITE_CORRUPT;
    }
    return finish_statement(store, statement, rc, "inspect empty schema");
}

int create_scale_events_table(coffee_shot_store_t *store) {
    return exec_sql(store,
        "CREATE TABLE shot_scale_events("
        "shot_id TEXT NOT NULL,event_sequence INTEGER NOT NULL CHECK(event_sequence>0),"
        "received_monotonic_us INTEGER NOT NULL CHECK(received_monotonic_us>=0),"
        "kind INTEGER NOT NULL CHECK(kind IN (1,2)),"
        "reason INTEGER NOT NULL DEFAULT 0 CHECK(reason BETWEEN 0 AND 17),"
        "address_type INTEGER NOT NULL CHECK(address_type IN (0,1)),"
        "address BLOB NOT NULL CHECK(length(address)=6),"
        "connection_generation INTEGER NOT NULL DEFAULT 0 CHECK(connection_generation>=0),"
        "scale_sequence INTEGER NOT NULL DEFAULT 0 CHECK(scale_sequence>=0),"
        "weight_cg INTEGER,filtered_weight_cg INTEGER,reported_flow_cg_s INTEGER,"
        "scale_timer_ms INTEGER,display_unit_code INTEGER,battery_percent INTEGER,"
        "smoothing INTEGER,raw_byte_18 INTEGER,count INTEGER NOT NULL DEFAULT 0,"
        "request_id INTEGER NOT NULL DEFAULT 0,detail_status INTEGER NOT NULL DEFAULT 0,"
        "quality_flags INTEGER NOT NULL DEFAULT 0,"
        "loss_first_monotonic_us INTEGER,loss_last_monotonic_us INTEGER,"
        "PRIMARY KEY(shot_id,event_sequence),"
        "FOREIGN KEY(shot_id) REFERENCES shots(id) ON UPDATE RESTRICT ON DELETE RESTRICT,"
        "CHECK((kind=1 AND reason=0 AND weight_cg IS NOT NULL AND "
        "filtered_weight_cg IS NOT NULL AND reported_flow_cg_s IS NOT NULL AND "
        "scale_timer_ms IS NOT NULL AND display_unit_code IS NOT NULL AND "
        "battery_percent BETWEEN 0 AND 100 AND smoothing IS NOT NULL AND "
        "raw_byte_18 IS NOT NULL) OR (kind=2 AND reason>0 AND "
        "weight_cg IS NULL AND filtered_weight_cg IS NULL AND "
        "reported_flow_cg_s IS NULL AND scale_timer_ms IS NULL AND "
        "display_unit_code IS NULL AND battery_percent IS NULL AND "
        "smoothing IS NULL AND raw_byte_18 IS NULL)),"
        "CHECK((loss_first_monotonic_us IS NULL AND loss_last_monotonic_us IS NULL) OR "
        "(loss_first_monotonic_us>0 AND loss_last_monotonic_us>=loss_first_monotonic_us))"
        ");"
        "CREATE INDEX shot_scale_events_by_time ON "
        "shot_scale_events(shot_id,received_monotonic_us,event_sequence);",
        "create scale event schema");
}

int create_pressure_events_table(coffee_shot_store_t *store) {
    return exec_sql(store,
        "CREATE TABLE shot_pressure_events("
        "shot_id TEXT NOT NULL,event_sequence INTEGER NOT NULL CHECK(event_sequence>0),"
        "received_monotonic_us INTEGER NOT NULL CHECK(received_monotonic_us>=0),"
        "kind INTEGER NOT NULL CHECK(kind IN (1,2)),"
        "reason INTEGER NOT NULL DEFAULT 0 CHECK(reason BETWEEN 0 AND 6),"
        "sensor_generation INTEGER NOT NULL DEFAULT 0 CHECK(sensor_generation>=0),"
        "sensor_sequence INTEGER NOT NULL DEFAULT 0 CHECK(sensor_sequence>=0),"
        "adc_code INTEGER,sensor_voltage_uv INTEGER,raw_pressure_millibar INTEGER,"
        "filtered_pressure_millibar INTEGER,pressure_valid INTEGER,"
        "calibration_version INTEGER NOT NULL DEFAULT 1 CHECK(calibration_version>=0),"
        "quality_flags INTEGER NOT NULL DEFAULT 0,"
        "count INTEGER NOT NULL DEFAULT 0,loss_first_monotonic_us INTEGER,"
        "loss_last_monotonic_us INTEGER,"
        "PRIMARY KEY(shot_id,event_sequence),"
        "FOREIGN KEY(shot_id) REFERENCES shots(id) ON UPDATE RESTRICT ON DELETE RESTRICT,"
        "CHECK((kind=1 AND reason=0 AND adc_code IS NOT NULL AND "
        "sensor_voltage_uv IS NOT NULL AND raw_pressure_millibar IS NOT NULL AND "
        "pressure_valid IN (0,1) AND ((pressure_valid=1 AND "
        "filtered_pressure_millibar IS NOT NULL) OR (pressure_valid=0 AND "
        "filtered_pressure_millibar IS NULL))) OR (kind=2 AND reason>0 AND "
        "adc_code IS NULL AND sensor_voltage_uv IS NULL AND "
        "raw_pressure_millibar IS NULL AND filtered_pressure_millibar IS NULL AND "
        "pressure_valid IS NULL)),"
        "CHECK((loss_first_monotonic_us IS NULL AND loss_last_monotonic_us IS NULL) OR "
        "(loss_first_monotonic_us>0 AND loss_last_monotonic_us>=loss_first_monotonic_us))"
        ");"
        "CREATE INDEX shot_pressure_events_by_time ON "
        "shot_pressure_events(shot_id,received_monotonic_us,event_sequence);",
        "create pressure event schema");
}

int create_scale_events_table_v4(coffee_shot_store_t *store) {
    return exec_sql(store,
        "CREATE TABLE shot_scale_events("
        "shot_id TEXT NOT NULL,event_sequence INTEGER NOT NULL CHECK(event_sequence>0),"
        "received_monotonic_us INTEGER NOT NULL CHECK(received_monotonic_us>=0),"
        "kind INTEGER NOT NULL CHECK(kind IN (1,2)),"
        "reason INTEGER NOT NULL DEFAULT 0 CHECK(reason BETWEEN 0 AND 15),"
        "address_type INTEGER NOT NULL CHECK(address_type IN (0,1)),"
        "address BLOB NOT NULL CHECK(length(address)=6),"
        "connection_generation INTEGER NOT NULL DEFAULT 0 CHECK(connection_generation>=0),"
        "scale_sequence INTEGER NOT NULL DEFAULT 0 CHECK(scale_sequence>=0),"
        "weight_cg INTEGER,filtered_weight_cg INTEGER,reported_flow_cg_s INTEGER,"
        "scale_timer_ms INTEGER,display_unit_code INTEGER,battery_percent INTEGER,"
        "smoothing INTEGER,raw_byte_18 INTEGER,count INTEGER NOT NULL DEFAULT 0,"
        "request_id INTEGER NOT NULL DEFAULT 0,detail_status INTEGER NOT NULL DEFAULT 0,"
        "quality_flags INTEGER NOT NULL DEFAULT 0,"
        "loss_first_monotonic_us INTEGER,loss_last_monotonic_us INTEGER,"
        "PRIMARY KEY(shot_id,event_sequence),"
        "FOREIGN KEY(shot_id) REFERENCES shots(id) ON UPDATE RESTRICT ON DELETE RESTRICT,"
        "CHECK((kind=1 AND reason=0 AND weight_cg IS NOT NULL AND "
        "filtered_weight_cg IS NOT NULL AND reported_flow_cg_s IS NOT NULL AND "
        "scale_timer_ms IS NOT NULL AND display_unit_code IS NOT NULL AND "
        "battery_percent BETWEEN 0 AND 100 AND smoothing IS NOT NULL AND "
        "raw_byte_18 IS NOT NULL) OR (kind=2 AND reason>0 AND "
        "weight_cg IS NULL AND filtered_weight_cg IS NULL AND "
        "reported_flow_cg_s IS NULL AND scale_timer_ms IS NULL AND "
        "display_unit_code IS NULL AND battery_percent IS NULL AND "
        "smoothing IS NULL AND raw_byte_18 IS NULL)),"
        "CHECK((loss_first_monotonic_us IS NULL AND loss_last_monotonic_us IS NULL) OR "
        "(loss_first_monotonic_us>0 AND loss_last_monotonic_us>=loss_first_monotonic_us))"
        ");"
        "CREATE INDEX shot_scale_events_by_time ON "
        "shot_scale_events(shot_id,received_monotonic_us,event_sequence);",
        "create scale event v4 schema for migration");
}

int create_scale_events_table_v3(coffee_shot_store_t *store) {
    return exec_sql(store,
        "CREATE TABLE shot_scale_events("
        "shot_id TEXT NOT NULL,event_sequence INTEGER NOT NULL CHECK(event_sequence>0),"
        "received_monotonic_us INTEGER NOT NULL CHECK(received_monotonic_us>=0),"
        "kind INTEGER NOT NULL CHECK(kind IN (1,2)),"
        "reason INTEGER NOT NULL DEFAULT 0 CHECK(reason BETWEEN 0 AND 14),"
        "address_type INTEGER NOT NULL CHECK(address_type IN (0,1)),"
        "address BLOB NOT NULL CHECK(length(address)=6),"
        "connection_generation INTEGER NOT NULL DEFAULT 0 CHECK(connection_generation>=0),"
        "scale_sequence INTEGER NOT NULL DEFAULT 0 CHECK(scale_sequence>=0),"
        "weight_cg INTEGER,filtered_weight_cg INTEGER,reported_flow_cg_s INTEGER,"
        "scale_timer_ms INTEGER,display_unit_code INTEGER,battery_percent INTEGER,"
        "smoothing INTEGER,raw_byte_18 INTEGER,count INTEGER NOT NULL DEFAULT 0,"
        "request_id INTEGER NOT NULL DEFAULT 0,detail_status INTEGER NOT NULL DEFAULT 0,"
        "quality_flags INTEGER NOT NULL DEFAULT 0,"
        "PRIMARY KEY(shot_id,event_sequence),"
        "FOREIGN KEY(shot_id) REFERENCES shots(id) ON UPDATE RESTRICT ON DELETE RESTRICT,"
        "CHECK((kind=1 AND reason=0 AND weight_cg IS NOT NULL AND "
        "filtered_weight_cg IS NOT NULL AND reported_flow_cg_s IS NOT NULL AND "
        "scale_timer_ms IS NOT NULL AND display_unit_code IS NOT NULL AND "
        "battery_percent BETWEEN 0 AND 100 AND smoothing IS NOT NULL AND "
        "raw_byte_18 IS NOT NULL) OR (kind=2 AND reason>0 AND "
        "weight_cg IS NULL AND filtered_weight_cg IS NULL AND "
        "reported_flow_cg_s IS NULL AND scale_timer_ms IS NULL AND "
        "display_unit_code IS NULL AND battery_percent IS NULL AND "
        "smoothing IS NULL AND raw_byte_18 IS NULL))"
        ");"
        "CREATE INDEX shot_scale_events_by_time ON "
        "shot_scale_events(shot_id,received_monotonic_us,event_sequence);",
        "create scale event v3 schema for migration");
}

int migrate_new_database(coffee_shot_store_t *store) {
    static const char schema[] =
        "CREATE TABLE recipes("
        "id TEXT PRIMARY KEY NOT NULL,"
        "current_revision INTEGER NOT NULL CHECK(current_revision>0),"
        "archived INTEGER NOT NULL DEFAULT 0 CHECK(archived IN (0,1)),"
        "is_unspecified INTEGER NOT NULL DEFAULT 0 CHECK(is_unspecified IN (0,1))"
        ");"
        "CREATE TABLE recipe_revisions("
        "recipe_id TEXT NOT NULL, revision INTEGER NOT NULL CHECK(revision>0),"
        "name TEXT NOT NULL, coffee_kind TEXT, coffee_beans TEXT,"
        "coffee_weight_g REAL, grind_number INTEGER, grind_letter TEXT,"
        "target_time_s REAL, target_output_g REAL,"
        "target_temperature_c REAL, created_monotonic_us INTEGER,"
        "PRIMARY KEY(recipe_id,revision),"
        "FOREIGN KEY(recipe_id) REFERENCES recipes(id) ON UPDATE RESTRICT ON DELETE RESTRICT"
        ");"
        "CREATE TRIGGER recipe_revisions_no_update BEFORE UPDATE ON recipe_revisions"
        " BEGIN SELECT RAISE(ABORT,'recipe revisions are immutable'); END;"
        "CREATE TRIGGER recipe_revisions_no_delete BEFORE DELETE ON recipe_revisions"
        " BEGIN SELECT RAISE(ABORT,'recipe revisions are immutable'); END;"
        "CREATE TABLE selected_recipe("
        "singleton INTEGER PRIMARY KEY CHECK(singleton=1),"
        "recipe_id TEXT NOT NULL, revision INTEGER NOT NULL,"
        "FOREIGN KEY(recipe_id,revision) REFERENCES recipe_revisions(recipe_id,revision)"
        ");"
        "CREATE TABLE shots("
        "id TEXT PRIMARY KEY NOT NULL, recipe_id TEXT NOT NULL,"
        "recipe_revision INTEGER NOT NULL, runtime_id TEXT NOT NULL,"
        "firmware_revision TEXT NOT NULL, profile_revision TEXT NOT NULL,"
        "start_monotonic_us INTEGER NOT NULL, start_utc_us INTEGER, end_monotonic_us INTEGER,"
        "status INTEGER NOT NULL CHECK(status BETWEEN 1 AND 4),"
        "quality_flags INTEGER NOT NULL DEFAULT 0,"
        "metric_definition_revision INTEGER NOT NULL,"
        "last_sequence INTEGER NOT NULL DEFAULT 0,"
        "sequence_contiguous INTEGER NOT NULL DEFAULT 1 CHECK(sequence_contiguous IN (0,1)),"
        "scale_quality_flags INTEGER NOT NULL DEFAULT 0,"
        "scale_policy_revision INTEGER,scale_baseline_weight_cg INTEGER,"
        "scale_baseline_start_us INTEGER,scale_baseline_end_us INTEGER,"
        "cup_onset_us INTEGER,scale_tail_end_us INTEGER,last_weight_delta_cg INTEGER,"
        "final_yield_cg INTEGER,cup_duration_us INTEGER,"
        "scale_tail_reason INTEGER CHECK(scale_tail_reason IS NULL OR "
        "scale_tail_reason BETWEEN 0 AND 8),"
        "FOREIGN KEY(recipe_id,recipe_revision) REFERENCES recipe_revisions(recipe_id,revision)"
        ");"
        "CREATE TABLE shot_samples("
        "shot_id TEXT NOT NULL, sample_index INTEGER NOT NULL CHECK(sample_index>=0),"
        "interval_start_us INTEGER NOT NULL, interval_end_us INTEGER NOT NULL,"
        "cycle_count INTEGER NOT NULL CHECK(cycle_count BETWEEN 1 AND 5),"
        "temperature_mean_c REAL, temperature_observations INTEGER NOT NULL CHECK(temperature_observations BETWEEN 0 AND cycle_count),"
        "temperature_display_offset_c REAL,"
        "heat_percent REAL CHECK(heat_percent IS NULL OR (heat_percent>=0 AND heat_percent<=100)),"
        "heater_observations INTEGER NOT NULL CHECK(heater_observations>=0),"
        "quality_flags INTEGER NOT NULL DEFAULT 0,"
        "PRIMARY KEY(shot_id,sample_index),"
        "FOREIGN KEY(shot_id) REFERENCES shots(id) ON UPDATE RESTRICT ON DELETE RESTRICT,"
        "CHECK(interval_end_us>=interval_start_us)"
        ");"
        "CREATE INDEX shot_samples_by_time ON shot_samples(shot_id,interval_start_us,interval_end_us);"
        "INSERT INTO recipes(id,current_revision,archived,is_unspecified)"
        " VALUES('unspecified',1,0,1);"
        "INSERT INTO recipe_revisions(recipe_id,revision,name,coffee_kind,coffee_beans,"
        "coffee_weight_g,grind_number,grind_letter,target_time_s,target_output_g,"
        "target_temperature_c,created_monotonic_us)"
        " VALUES('unspecified',1,'Unspecified',NULL,NULL,NULL,NULL,NULL,NULL,NULL,NULL,0);"
        "INSERT INTO selected_recipe(singleton,recipe_id,revision)"
        " VALUES(1,'unspecified',1);"
        "PRAGMA application_id=1129270854;"
        "PRAGMA user_version=6;";
    int rc = begin_transaction(store);
    if (rc != SQLITE_OK) return rc;
    rc = exec_sql(store, schema, "create database schema");
    if (rc != SQLITE_OK) return rollback_transaction(store, rc, "migration");
    rc = create_scale_events_table(store);
    if (rc != SQLITE_OK) return rollback_transaction(store, rc, "migration");
    rc = commit_transaction(store);
    return rc;
}

int configure_memory_bounds(coffee_shot_store_t *store) {
    int rc = sqlite3_db_config(db(store), SQLITE_DBCONFIG_LOOKASIDE,
        nullptr, kSqliteLookasideSlotBytes, kSqliteLookasideSlots);
    if (rc != SQLITE_OK) return fail_sql(store, "configure SQLite lookaside", rc);
    // The store owns its SQL. Bound allocations and statement size while
    // allowing result columns to grow within SQLite's built-in limit.
    sqlite3_limit(db(store), SQLITE_LIMIT_LENGTH, 8192);
    sqlite3_limit(db(store), SQLITE_LIMIT_SQL_LENGTH, 8192);
    sqlite3_limit(db(store), SQLITE_LIMIT_COMPOUND_SELECT, 8);
    sqlite3_limit(db(store), SQLITE_LIMIT_VDBE_OP, 10000);
    sqlite3_extended_result_codes(db(store), 1);
    sqlite3_busy_timeout(db(store), 0);
    // Startup integrity checks scan the database too. Bound their cache before
    // they can exhaust the fixed heap and return an apparent corruption row.
    return exec_sql(store, "PRAGMA cache_size=64;", "bound SQLite page cache");
}

int configure_database(coffee_shot_store_t *store) {
    int rc = exec_sql(store, "PRAGMA locking_mode=EXCLUSIVE;",
                  "set exclusive SQLite locking");
    if (rc != SQLITE_OK) return rc;
    rc = pragma_text_is(store, "PRAGMA locking_mode", "exclusive");
    if (rc != SQLITE_OK)
        return fail_sql(store, "verify exclusive SQLite locking", rc);
    rc = exec_sql(store,
        "PRAGMA foreign_keys=ON;"
        "PRAGMA temp_store=MEMORY;"
        "PRAGMA mmap_size=0;"
        "PRAGMA synchronous=NORMAL;"
        "PRAGMA journal_mode=PERSIST;",
        "set SQLite durability and bounds");
    if (rc != SQLITE_OK) return rc;
    rc = pragma_text_is(store, "PRAGMA journal_mode", "persist");
    if (rc != SQLITE_OK) return fail_sql(store, "verify persistent journal", rc);
    int value = 0;
    rc = pragma_integer(store, "PRAGMA synchronous", &value);
    if (rc != SQLITE_OK) return rc;
    if (value != 1) {
        copy_error(store, "SQLite synchronous setting is not NORMAL");
        return SQLITE_ERROR;
    }
    rc = pragma_integer(store, "PRAGMA foreign_keys", &value);
    if (rc != SQLITE_OK) return rc;
    if (value != 1) {
        copy_error(store, "SQLite foreign keys are disabled");
        return SQLITE_ERROR;
    }
    rc = pragma_integer(store, "PRAGMA temp_store", &value);
    if (rc != SQLITE_OK) return rc;
    if (value != 2) {
        copy_error(store, "SQLite temporary storage is not in memory");
        return SQLITE_ERROR;
    }
    rc = pragma_integer(store, "PRAGMA max_page_count=65536", &value);
    if (rc != SQLITE_OK) return rc;
    if (value > static_cast<int>(kMaximumPageCount)) {
        copy_error(store, "SQLite database exceeds configured size bound");
        return SQLITE_FULL;
    }
    return SQLITE_OK;
}
