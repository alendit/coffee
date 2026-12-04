int load_temperature_learning_row(
    coffee_shot_store_t *store, coffee_temperature_learning_state_t *state) {
    if (store == nullptr || !store->ready || state == nullptr)
        return SQLITE_MISUSE;
    memset(state, 0, sizeof(*state));
    state->schema_version = 1;
    state->multiplier_ppm = 1000000U;
    state->heater_gain_micro_c_s =
        COFFEE_THERMAL_MODEL_SEED_GAIN_MICRO_C_S;
    state->heater_delay_ms = COFFEE_THERMAL_MODEL_SEED_DELAY_MS;
    sqlite3_stmt *statement = nullptr;
    int rc = prepare(store,
        "SELECT schema_version,revision,profile_key,multiplier_ppm,"
        "last_trained_shot_id,last_target_milli_c,last_mean_error_milli_c,"
        "last_peak_temperature_milli_c,last_change_ppm,last_sample_count,"
        "last_saturation_permille,last_duration_us,update_reason,"
        "thermal_model_available,heater_gain_micro_c_s,heater_delay_ms,"
        "thermal_fit_rmse_milli_c,thermal_fit_support_count,"
        "thermal_fit_sample_count,thermal_fit_delay_grid_index,"
        "thermal_fit_reason,thermal_fit_shot_id,thermal_fit_recipe_id,"
        "thermal_fit_recipe_revision "
        "FROM temperature_learning_state WHERE id=1",
        &statement, "read temperature learning state");
    if (rc != SQLITE_OK) return rc;
    rc = sqlite3_step(statement);
    if (rc == SQLITE_DONE) {
        return finish_statement(store, statement, SQLITE_OK,
                                "read temperature learning state");
    }
    if (rc != SQLITE_ROW) return finish_statement(
        store, statement, rc, "read temperature learning state");
    const sqlite3_int64 schema_version = sqlite3_column_int64(statement, 0);
    const sqlite3_int64 revision = sqlite3_column_int64(statement, 1);
    const unsigned char *profile = sqlite3_column_text(statement, 2);
    const sqlite3_int64 multiplier = sqlite3_column_int64(statement, 3);
    const unsigned char *shot = sqlite3_column_text(statement, 4);
    const sqlite3_int64 target = sqlite3_column_int64(statement, 5);
    const sqlite3_int64 mean_error = sqlite3_column_int64(statement, 6);
    const sqlite3_int64 peak = sqlite3_column_int64(statement, 7);
    const sqlite3_int64 change = sqlite3_column_int64(statement, 8);
    const sqlite3_int64 samples = sqlite3_column_int64(statement, 9);
    const sqlite3_int64 saturation = sqlite3_column_int64(statement, 10);
    const sqlite3_int64 duration = sqlite3_column_int64(statement, 11);
    const sqlite3_int64 reason = sqlite3_column_int64(statement, 12);
    const sqlite3_int64 model_available = sqlite3_column_int64(statement, 13);
    const sqlite3_int64 gain = sqlite3_column_int64(statement, 14);
    const sqlite3_int64 delay = sqlite3_column_int64(statement, 15);
    const sqlite3_int64 rmse = sqlite3_column_int64(statement, 16);
    const sqlite3_int64 support = sqlite3_column_int64(statement, 17);
    const sqlite3_int64 fit_samples = sqlite3_column_int64(statement, 18);
    const sqlite3_int64 delay_index = sqlite3_column_int64(statement, 19);
    const sqlite3_int64 fit_reason = sqlite3_column_int64(statement, 20);
    const unsigned char *fit_shot = sqlite3_column_text(statement, 21);
    const unsigned char *fit_recipe = sqlite3_column_text(statement, 22);
    const sqlite3_int64 fit_recipe_revision = sqlite3_column_int64(statement, 23);
    if (schema_version != 1 || revision < 1 || revision > UINT32_MAX ||
        profile == nullptr || shot == nullptr || fit_shot == nullptr ||
        fit_recipe == nullptr || model_available < 0 || model_available > 1 ||
        gain < 1 || gain > UINT32_MAX || delay < 0 || delay > 30000 ||
        rmse < 0 || rmse > INT32_MAX || support < 0 || support > UINT16_MAX ||
        fit_samples < 0 || fit_samples > UINT32_MAX || delay_index < 0 ||
        delay_index > 30 || fit_reason < 0 || fit_reason > 9 ||
        fit_recipe_revision < 0 || fit_recipe_revision > UINT32_MAX ||
        strlen(reinterpret_cast<const char *>(profile)) >=
            sizeof(state->profile_key) ||
        strlen(reinterpret_cast<const char *>(shot)) >=
            sizeof(state->last_trained_shot_id) ||
        strlen(reinterpret_cast<const char *>(fit_shot)) >=
            sizeof(state->thermal_fit_shot_id) ||
        strlen(reinterpret_cast<const char *>(fit_recipe)) >=
            sizeof(state->thermal_fit_recipe_id) ||
        multiplier < 500000 || multiplier > 1250000 ||
        target < -50000 || target > 200000 ||
        mean_error < -200000 || mean_error > 200000 ||
        peak < -50000 || peak > 200000 ||
        change < -30000 || change > 30000 ||
        samples < 0 || samples > UINT32_MAX ||
        saturation < 0 || saturation > 1000 || duration < 0 ||
        reason < 0 || reason > UINT8_MAX) {
        return finish_statement(store, statement, SQLITE_CORRUPT,
                                "validate temperature learning state");
    }
    state->available = 1;
    state->schema_version = 1;
    state->revision = static_cast<uint32_t>(revision);
    state->multiplier_ppm = static_cast<uint32_t>(multiplier);
    state->last_target_milli_c = static_cast<int32_t>(target);
    state->last_mean_error_milli_c = static_cast<int32_t>(mean_error);
    state->last_peak_temperature_milli_c = static_cast<int32_t>(peak);
    state->last_change_ppm = static_cast<int32_t>(change);
    state->last_sample_count = static_cast<uint32_t>(samples);
    state->last_saturation_permille = static_cast<uint16_t>(saturation);
    state->last_duration_us = static_cast<uint64_t>(duration);
    state->update_reason = static_cast<uint8_t>(reason);
    state->thermal_model_available = static_cast<uint8_t>(model_available);
    state->heater_gain_micro_c_s = static_cast<uint32_t>(gain);
    state->heater_delay_ms = static_cast<uint32_t>(delay);
    state->thermal_fit_rmse_milli_c = static_cast<int32_t>(rmse);
    state->thermal_fit_support_count = static_cast<uint16_t>(support);
    state->thermal_fit_sample_count = static_cast<uint32_t>(fit_samples);
    state->thermal_fit_delay_grid_index = static_cast<uint32_t>(delay_index);
    state->thermal_fit_reason = static_cast<uint8_t>(fit_reason);
    state->thermal_fit_recipe_revision =
        static_cast<uint32_t>(fit_recipe_revision);
    coffee_text_copy(state->profile_key, sizeof(state->profile_key),
        reinterpret_cast<const char *>(profile));
    coffee_text_copy(state->last_trained_shot_id, sizeof(state->last_trained_shot_id),
        reinterpret_cast<const char *>(shot));
    coffee_text_copy(state->thermal_fit_shot_id,
        sizeof(state->thermal_fit_shot_id),
        reinterpret_cast<const char *>(fit_shot));
    coffee_text_copy(state->thermal_fit_recipe_id,
        sizeof(state->thermal_fit_recipe_id),
        reinterpret_cast<const char *>(fit_recipe));
    return finish_statement(store, statement, SQLITE_OK,
                            "read temperature learning state");
}

int write_temperature_learning_row(
    coffee_shot_store_t *store,
    const coffee_temperature_learning_state_t *state) {
    sqlite3_stmt *statement = nullptr;
    int rc = prepare(store,
        "INSERT OR REPLACE INTO temperature_learning_state(id,schema_version,"
        "revision,profile_key,multiplier_ppm,last_trained_shot_id,"
        "last_target_milli_c,last_mean_error_milli_c,"
        "last_peak_temperature_milli_c,last_change_ppm,last_sample_count,"
        "last_saturation_permille,last_duration_us,update_reason,"
        "thermal_model_available,heater_gain_micro_c_s,heater_delay_ms,"
        "thermal_fit_rmse_milli_c,thermal_fit_support_count,"
        "thermal_fit_sample_count,thermal_fit_delay_grid_index,"
        "thermal_fit_reason,thermal_fit_shot_id,thermal_fit_recipe_id,"
        "thermal_fit_recipe_revision)"
        " VALUES(1,1,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
        &statement, "prepare temperature learning state write");
    if (rc != SQLITE_OK) return rc;
    sqlite3_bind_int64(statement, 1, state->revision);
    bind_text(statement, 2, state->profile_key);
    sqlite3_bind_int64(statement, 3, state->multiplier_ppm);
    bind_text(statement, 4, state->last_trained_shot_id);
    sqlite3_bind_int(statement, 5, state->last_target_milli_c);
    sqlite3_bind_int(statement, 6, state->last_mean_error_milli_c);
    sqlite3_bind_int(statement, 7, state->last_peak_temperature_milli_c);
    sqlite3_bind_int(statement, 8, state->last_change_ppm);
    sqlite3_bind_int64(statement, 9, state->last_sample_count);
    sqlite3_bind_int(statement, 10, state->last_saturation_permille);
    sqlite3_bind_int64(statement, 11,
                       static_cast<sqlite3_int64>(state->last_duration_us));
    sqlite3_bind_int(statement, 12, state->update_reason);
    sqlite3_bind_int(statement, 13, state->thermal_model_available);
    sqlite3_bind_int64(statement, 14, state->heater_gain_micro_c_s);
    sqlite3_bind_int64(statement, 15, state->heater_delay_ms);
    sqlite3_bind_int(statement, 16, state->thermal_fit_rmse_milli_c);
    sqlite3_bind_int(statement, 17, state->thermal_fit_support_count);
    sqlite3_bind_int64(statement, 18, state->thermal_fit_sample_count);
    sqlite3_bind_int64(statement, 19, state->thermal_fit_delay_grid_index);
    sqlite3_bind_int(statement, 20, state->thermal_fit_reason);
    bind_text(statement, 21, state->thermal_fit_shot_id);
    bind_text(statement, 22, state->thermal_fit_recipe_id);
    sqlite3_bind_int64(statement, 23, state->thermal_fit_recipe_revision);
    rc = sqlite3_step(statement);
    if (rc == SQLITE_DONE) rc = SQLITE_OK;
    return finish_statement(store, statement, rc,
                            "write temperature learning state");
}

bool valid_temperature_learning_profile_key(const char *profile_key,
                                             bool allow_empty) {
    return valid_stop_learning_profile_key(profile_key, allow_empty);
}

}  // namespace

extern "C" int coffee_shot_store_temperature_learning_load(
    coffee_shot_store_t *store, coffee_temperature_learning_state_t *state) {
    return load_temperature_learning_row(store, state);
}

extern "C" int coffee_shot_store_temperature_learning_reset(
    coffee_shot_store_t *store, const char *profile_key,
    coffee_temperature_learning_state_t *state) {
    if (store == nullptr || !store->ready || state == nullptr ||
        !valid_temperature_learning_profile_key(profile_key, true))
        return SQLITE_RANGE;
    int rc = begin_transaction(store);
    if (rc != SQLITE_OK) return rc;
    coffee_temperature_learning_state_t current = {};
    rc = load_temperature_learning_row(store, &current);
    if (rc != SQLITE_OK) return rollback_transaction(
        store, rc, "read temperature learning state for reset");
    coffee_temperature_learning_state_t next = {};
    next.available = 1;
    next.schema_version = 1;
    next.revision = current.revision == 0 ? 1 : current.revision + 1U;
    if (next.revision == 0) return rollback_transaction(
        store, SQLITE_FULL, "temperature learning revision exhausted");
    next.multiplier_ppm = 1000000U;
    next.thermal_model_available = 0;
    next.heater_gain_micro_c_s = COFFEE_THERMAL_MODEL_SEED_GAIN_MICRO_C_S;
    next.heater_delay_ms = COFFEE_THERMAL_MODEL_SEED_DELAY_MS;
    next.thermal_fit_rmse_milli_c = 0;
    next.thermal_fit_support_count = 0;
    next.thermal_fit_sample_count = 0;
    next.thermal_fit_delay_grid_index = 0;
    next.thermal_fit_reason = COFFEE_THERMAL_FIT_NONE;
    next.thermal_fit_recipe_revision = 0;
    next.thermal_fit_shot_id[0] = '\0';
    next.thermal_fit_recipe_id[0] = '\0';
    if (current.available)
        coffee_text_copy(next.last_trained_shot_id, sizeof(next.last_trained_shot_id),
            current.last_trained_shot_id);
    coffee_text_copy(next.profile_key, sizeof(next.profile_key), profile_key);
    rc = write_temperature_learning_row(store, &next);
    if (rc != SQLITE_OK) return rollback_transaction(
        store, rc, "write reset temperature learning state");
    rc = commit_transaction(store);
    if (rc == SQLITE_OK) *state = next;
    return rc;
}

extern "C" int coffee_shot_store_temperature_model_fit_apply(
    coffee_shot_store_t *store, const coffee_temperature_model_fit_t *fit,
    coffee_temperature_learning_state_t *state) {
    if (store == nullptr || !store->ready || fit == nullptr || state == nullptr ||
        !valid_entity_id(fit->shot_id) || !valid_entity_id(fit->recipe_id) ||
        fit->recipe_revision == 0 ||
        fit->reason > COFFEE_THERMAL_FIT_DELAY_UNIDENTIFIABLE ||
        fit->delay_grid_index > 30U || fit->rmse_milli_c < 0)
        return SQLITE_RANGE;
    const bool promotes_gain = fit->reason == COFFEE_THERMAL_FIT_ACCEPTED ||
        fit->reason == COFFEE_THERMAL_FIT_DELAY_UNIDENTIFIABLE;
    if (promotes_gain && (fit->heater_gain_micro_c_s == 0U ||
        fit->heater_delay_ms > 30000U || fit->sample_count <= 2U))
        return SQLITE_RANGE;
    int rc = begin_transaction(store);
    if (rc != SQLITE_OK) return rc;
    coffee_temperature_learning_state_t next = {};
    rc = load_temperature_learning_row(store, &next);
    if (rc != SQLITE_OK) return rollback_transaction(
        store, rc, "read thermal model state for fit");
    if (next.thermal_fit_shot_id[0] != '\0' &&
        strcmp(next.thermal_fit_shot_id, fit->shot_id) == 0) {
        rc = commit_transaction(store);
        if (rc == SQLITE_OK) *state = next;
        return rc;
    }
    next.schema_version = 1;
    next.revision = next.revision == 0 ? 1U : next.revision + 1U;
    if (next.revision == 0) return rollback_transaction(
        store, SQLITE_FULL, "thermal model revision exhausted");
    next.thermal_fit_reason = fit->reason;
    next.thermal_fit_support_count = fit->support_count;
    next.thermal_fit_sample_count = fit->sample_count;
    next.thermal_fit_rmse_milli_c = fit->rmse_milli_c;
    next.thermal_fit_delay_grid_index = fit->delay_grid_index;
    next.thermal_fit_recipe_revision = fit->recipe_revision;
    coffee_text_copy(next.thermal_fit_shot_id,
        sizeof(next.thermal_fit_shot_id), fit->shot_id);
    coffee_text_copy(next.thermal_fit_recipe_id,
        sizeof(next.thermal_fit_recipe_id), fit->recipe_id);
    coffee_text_copy(next.profile_key, sizeof(next.profile_key),
        COFFEE_THERMAL_MODEL_PROFILE_KEY);
    if (promotes_gain) {
        next.available = 1U;
        next.thermal_model_available = 1U;
        next.multiplier_ppm = 1000000U;
        next.heater_gain_micro_c_s = fit->heater_gain_micro_c_s;
        if (fit->reason == COFFEE_THERMAL_FIT_ACCEPTED)
            next.heater_delay_ms = fit->heater_delay_ms;
        coffee_text_copy(next.last_trained_shot_id,
            sizeof(next.last_trained_shot_id), fit->shot_id);
    }
    rc = write_temperature_learning_row(store, &next);
    if (rc != SQLITE_OK)
        return rollback_transaction(store, rc,
                                    "write thermal response fit state");
    rc = commit_transaction(store);
    if (rc == SQLITE_OK) *state = next;
    return rc;
}
