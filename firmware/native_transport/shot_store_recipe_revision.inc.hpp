int read_recipe_by_revision(coffee_shot_store_t *store, const char *id,
                            uint32_t revision,
                            coffee_shot_recipe_t *result) {
    sqlite3_stmt *statement = nullptr;
    int rc = prepare(store,
        "SELECT r.id,rr.revision,rr.name,rr.coffee_kind,rr.coffee_beans,"
        "r.is_unspecified,r.archived,rr.coffee_weight_g,rr.grind_number,"
        "rr.grind_letter,rr.target_time_s,rr.target_output_g,"
        "rr.target_temperature_c,rr.pump_strength_percent,"
        "rr.preinfusion_enabled,rr.preinfusion_start_percent,"
        "rr.preinfusion_target_pressure_mbar,rr.bloom_duration_s,rr.profile_kind,rr.stage_count,"
        "rr.pressurized_bloom_duration_s "
        "FROM recipes r JOIN recipe_revisions rr ON rr.recipe_id=r.id "
        "WHERE r.id=? AND rr.revision=?",
        &statement, "read recipe revision");
    if (rc != SQLITE_OK) return rc;
    bind_text(statement, 1, id);
    sqlite3_bind_int64(statement, 2, revision);
    rc = sqlite3_step(statement);
    if (rc == SQLITE_ROW) {
        read_recipe(statement, 0, result, 12, 13, 14, 15, 16, 17, 18, 19, 20);
        rc = SQLITE_OK;
    } else if (rc == SQLITE_DONE) {
        rc = SQLITE_NOTFOUND;
    }
    return finish_statement(store, statement, rc, "read recipe revision");
}

int read_current_revision(coffee_shot_store_t *store, const char *id,
                          uint32_t *current, bool *archived) {
    sqlite3_stmt *statement = nullptr;
    int rc = prepare(store,
        "SELECT current_revision,archived FROM recipes WHERE id=?",
        &statement, "read recipe revision");
    if (rc != SQLITE_OK) return rc;
    bind_text(statement, 1, id);
    rc = sqlite3_step(statement);
    if (rc == SQLITE_ROW) {
        *current = static_cast<uint32_t>(sqlite3_column_int64(statement, 0));
        *archived = sqlite3_column_int(statement, 1) != 0;
        rc = SQLITE_OK;
    } else if (rc == SQLITE_DONE) {
        rc = SQLITE_NOTFOUND;
    }
    return finish_statement(store, statement, rc, "read recipe revision");
}

static int insert_profile_text(coffee_shot_store_t *store,
        const coffee_shot_recipe_input_t *input, uint32_t revision) {
    sqlite3_stmt *statement = nullptr;
    int rc = prepare(store, "INSERT INTO recipe_profile_text_chunks VALUES(?,?,?,?)",
                     &statement, "prepare recipe profile source");
    if (rc != SQLITE_OK) return rc;
    size_t offset = 0;
    unsigned index = 0;
    const auto &profile = *input->profile;
    while (offset < profile.text_length && rc == SQLITE_OK) {
        size_t bytes = profile.text_length - offset;
        if (bytes > COFFEE_RECIPE_PROFILE_TEXT_CHUNK) bytes = COFFEE_RECIPE_PROFILE_TEXT_CHUNK;
        bind_text(statement, 1, input->id);
        sqlite3_bind_int64(statement, 2, revision);
        sqlite3_bind_int(statement, 3, index++);
        rc = sqlite3_bind_blob(statement, 4, profile.text + offset, bytes, SQLITE_STATIC);
        if (rc == SQLITE_OK) {
            rc = sqlite3_step(statement);
            if (rc == SQLITE_DONE) rc = sqlite3_reset(statement);
        }
        offset += bytes;
    }
    return finish_statement(store, statement, rc, "insert recipe profile source");
}

int insert_revision(coffee_shot_store_t *store,
                    const coffee_shot_recipe_input_t *input,
                    uint32_t revision) {
    sqlite3_stmt *statement = nullptr;
    int rc = prepare(store,
        "INSERT INTO recipe_revisions(recipe_id,revision,name,coffee_kind,"
        "coffee_beans,coffee_weight_g,grind_number,grind_letter,target_time_s,"
        "target_output_g,target_temperature_c,pump_strength_percent,"
        "preinfusion_enabled,preinfusion_start_percent,"
        "preinfusion_target_pressure_mbar,bloom_duration_s,"
        "pressurized_bloom_duration_s,profile_kind,stage_count,profile_program,"
        "created_monotonic_us) "
        "VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,0)",
        &statement, "prepare recipe revision");
    if (rc != SQLITE_OK) return rc;
    bind_text(statement, 1, input->id);
    sqlite3_bind_int64(statement, 2, revision);
    bind_recipe_fields(statement, input, 3);
    const auto *profile = input->profile;
    sqlite3_bind_int(statement, 18, profile == nullptr ? COFFEE_RECIPE_VICTORIA : profile->kind);
    sqlite3_bind_int(statement, 19, profile == nullptr ? 0 : profile->program.stage_count);
    if (profile != nullptr && profile->kind == COFFEE_RECIPE_STAGES)
        rc = sqlite3_bind_blob(statement, 20, &profile->program, sizeof(profile->program), SQLITE_STATIC);
    if (rc == SQLITE_OK) rc = sqlite3_step(statement);
    if (rc == SQLITE_DONE) rc = SQLITE_OK;
    rc = finish_statement(store, statement, rc, "insert recipe revision");
    if (rc == SQLITE_OK && profile != nullptr) rc = insert_profile_text(store, input, revision);
    return rc;
}

int recipe_update_result(coffee_shot_store_t *store, const char *id,
                         uint32_t revision,
                         coffee_shot_recipe_t *result) {
    return read_recipe_by_revision(store, id, revision, result);
}
