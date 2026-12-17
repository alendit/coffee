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

void bind_text(const Statement &statement, int index, const char *value) {
    statement.bind_text(index, value, -1, SQLITE_TRANSIENT);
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
