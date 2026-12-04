bool valid_stop_learning_profile_key(const char *profile_key,
                                     bool allow_empty) {
    if (profile_key == nullptr) return false;
    const size_t length = strnlen(profile_key,
        COFFEE_STOP_LEARNING_PROFILE_KEY_BYTES);
    if (length >= COFFEE_STOP_LEARNING_PROFILE_KEY_BYTES ||
        (!allow_empty && length == 0)) return false;
    for (size_t i = 0; i < length; ++i) {
        const unsigned char ch =
            static_cast<unsigned char>(profile_key[i]);
        if (ch < 0x20 || ch > 0x7e) return false;
    }
    return true;
}

int load_stop_learning_row(coffee_shot_store_t *store,
                           coffee_stop_learning_state_t *state) {
    if (store == nullptr || !store->ready || state == nullptr)
        return SQLITE_MISUSE;
    memset(state, 0, sizeof(*state));
    sqlite3_stmt *statement = nullptr;
    int rc = prepare(store,
        "SELECT schema_version,revision,profile_key,correction_cg,"
        "last_trained_shot_id FROM stop_learning_state WHERE id=1",
        &statement, "read stop learning state");
    if (rc != SQLITE_OK) return rc;
    rc = sqlite3_step(statement);
    if (rc == SQLITE_DONE) {
        rc = finish_statement(store, statement, SQLITE_OK,
                              "read stop learning state");
        state->schema_version = 1;
        return rc;
    }
    if (rc != SQLITE_ROW) {
        return finish_statement(store, statement, rc,
                                "read stop learning state");
    }
    const int schema_version = sqlite3_column_int(statement, 0);
    const sqlite3_int64 revision = sqlite3_column_int64(statement, 1);
    const sqlite3_int64 correction_cg = sqlite3_column_int64(statement, 3);
    const unsigned char *profile = sqlite3_column_text(statement, 2);
    const unsigned char *shot = sqlite3_column_text(statement, 4);
    if (schema_version != 1 || revision < 1 || revision > UINT32_MAX ||
        correction_cg < -300 || correction_cg > 300 || profile == nullptr ||
        shot == nullptr ||
        strlen(reinterpret_cast<const char *>(profile)) >=
            sizeof(state->profile_key) ||
        strlen(reinterpret_cast<const char *>(shot)) >=
            sizeof(state->last_trained_shot_id)) {
        return finish_statement(store, statement, SQLITE_CORRUPT,
                                "validate stop learning state");
    }
    state->available = 1;
    state->schema_version = static_cast<uint8_t>(schema_version);
    state->revision = static_cast<uint32_t>(revision);
    state->correction_cg = static_cast<int32_t>(correction_cg);
    coffee_text_copy(state->profile_key, sizeof(state->profile_key),
        reinterpret_cast<const char *>(profile));
    coffee_text_copy(state->last_trained_shot_id, sizeof(state->last_trained_shot_id),
        reinterpret_cast<const char *>(shot));
    return finish_statement(store, statement, SQLITE_OK,
                            "read stop learning state");
}

int write_stop_learning_row(coffee_shot_store_t *store,
                            const coffee_stop_learning_state_t *state) {
    sqlite3_stmt *statement = nullptr;
    int rc = prepare(store,
        "INSERT OR REPLACE INTO stop_learning_state(id,schema_version,"
        "revision,profile_key,correction_cg,last_trained_shot_id)"
        " VALUES(1,1,?,?,?,?)",
        &statement, "prepare stop learning state write");
    if (rc != SQLITE_OK) return rc;
    sqlite3_bind_int64(statement, 1, state->revision);
    bind_text(statement, 2, state->profile_key);
    sqlite3_bind_int(statement, 3, state->correction_cg);
    bind_text(statement, 4, state->last_trained_shot_id);
    rc = sqlite3_step(statement);
    if (rc == SQLITE_DONE) rc = SQLITE_OK;
    return finish_statement(store, statement, rc,
                            "write stop learning state");
}

}  // namespace

extern "C" int coffee_shot_store_stop_learning_load(
    coffee_shot_store_t *store, coffee_stop_learning_state_t *state) {
    return load_stop_learning_row(store, state);
}

extern "C" int coffee_shot_store_stop_learning_apply(
    coffee_shot_store_t *store, const coffee_stop_learning_update_t *update,
    coffee_stop_learning_state_t *state) {
    if (store == nullptr || !store->ready || update == nullptr ||
        state == nullptr ||
        !valid_stop_learning_profile_key(update->profile_key, false) ||
        !valid_entity_id(update->shot_id) || update->target_cg <= 0 ||
        update->final_yield_cg < 0) return SQLITE_RANGE;

    int rc = begin_transaction(store);
    if (rc != SQLITE_OK) return rc;
    coffee_stop_learning_state_t current = {};
    rc = load_stop_learning_row(store, &current);
    if (rc != SQLITE_OK) return rollback_transaction(
        store, rc, "read stop learning state for update");
    if (current.available &&
        strcmp(current.last_trained_shot_id, update->shot_id) == 0) {
        rc = commit_transaction(store);
        if (rc == SQLITE_OK) *state = current;
        return rc;
    }

    int32_t correction_cg = current.available &&
        strcmp(current.profile_key, update->profile_key) == 0 ?
        current.correction_cg : 0;
    int32_t residual_cg = update->final_yield_cg - update->target_cg;
    if (residual_cg > 100) residual_cg = 100;
    if (residual_cg < -100) residual_cg = -100;
    const int32_t delta_cg = residual_cg >= 0 ?
        (residual_cg + 2) / 4 : -((-residual_cg + 2) / 4);
    correction_cg += delta_cg;
    if (correction_cg > 300) correction_cg = 300;
    if (correction_cg < -300) correction_cg = -300;

    coffee_stop_learning_state_t next = {};
    next.available = 1;
    next.schema_version = 1;
    next.revision = current.revision == 0 ? 1 : current.revision + 1;
    if (next.revision == 0) return rollback_transaction(
        store, SQLITE_FULL, "stop learning revision exhausted");
    next.correction_cg = correction_cg;
    coffee_text_copy(next.profile_key, sizeof(next.profile_key), update->profile_key);
    coffee_text_copy(next.last_trained_shot_id, sizeof(next.last_trained_shot_id),
        update->shot_id);
    rc = write_stop_learning_row(store, &next);
    if (rc != SQLITE_OK) return rollback_transaction(
        store, rc, "write stop learning state");
    rc = commit_transaction(store);
    if (rc == SQLITE_OK) *state = next;
    return rc;
}

extern "C" int coffee_shot_store_stop_learning_reset(
    coffee_shot_store_t *store, const char *profile_key,
    coffee_stop_learning_state_t *state) {
    if (store == nullptr || !store->ready || state == nullptr ||
        !valid_stop_learning_profile_key(profile_key, true)) return SQLITE_RANGE;
    int rc = begin_transaction(store);
    if (rc != SQLITE_OK) return rc;
    coffee_stop_learning_state_t current = {};
    rc = load_stop_learning_row(store, &current);
    if (rc != SQLITE_OK) return rollback_transaction(
        store, rc, "read stop learning state for reset");
    coffee_stop_learning_state_t next = {};
    next.available = 1;
    next.schema_version = 1;
    next.revision = current.revision == 0 ? 1 : current.revision + 1;
    if (next.revision == 0) return rollback_transaction(
        store, SQLITE_FULL, "stop learning revision exhausted");
    if (current.available)
        coffee_text_copy(next.last_trained_shot_id, sizeof(next.last_trained_shot_id),
            current.last_trained_shot_id);
    coffee_text_copy(next.profile_key, sizeof(next.profile_key), profile_key);
    next.correction_cg = 0;
    rc = write_stop_learning_row(store, &next);
    if (rc != SQLITE_OK) return rollback_transaction(
        store, rc, "write reset stop learning state");
    rc = commit_transaction(store);
    if (rc == SQLITE_OK) *state = next;
    return rc;
}
