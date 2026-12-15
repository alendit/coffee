sqlite3 *db(coffee_shot_store_t *store) {
    return static_cast<sqlite3 *>(store == nullptr ? nullptr : store->connection);
}

void copy_error(coffee_shot_store_t *store, const char *message) {
    if (store == nullptr) return;
    coffee_text_copy(store->error, sizeof(store->error),
        message == nullptr ? "SQLite storage error" : message);
}

void copy_db_error(coffee_shot_store_t *store, const char *operation,
                   sqlite3 *connection, int rc) {
    char buffer[COFFEE_SHOT_ERROR_BYTES] = {};
    const char *detail = connection == nullptr ? sqlite3_errstr(rc) :
        sqlite3_errmsg(connection);
    {
        coffee_text_t output_text = coffee_text_begin(buffer, sizeof(buffer));
        coffee_text_append(&output_text, operation);
        coffee_text_append(&output_text, ": ");
        coffee_text_append(&output_text, detail == nullptr ? "SQLite error" : detail);
        coffee_text_append(&output_text, " (");
        coffee_text_signed(&output_text, rc);
        coffee_text_append(&output_text, ")");
    }
    copy_error(store, buffer);
}

void release_sqlite_heap(coffee_shot_store_t *store) {
    if (store->sqlite_heap == nullptr) return;
#if defined(ESP_PLATFORM)
    heap_caps_free(store->sqlite_heap);
#endif
    store->sqlite_heap = nullptr;
}

void stop_sqlite_runtime(coffee_shot_store_t *store) {
    sqlite3_shutdown();
    release_sqlite_heap(store);
}

void invalidate_store(coffee_shot_store_t *store) {
    if (store == nullptr) return;
    if (admission(store) != nullptr && admission(store)->applying) {
        admission(store)->transaction_batch = 0;
        finalize_admission_statements(admission(store));
    } else {
        release_admission_state(store);
    }
    sqlite3 *connection = db(store);
    store->connection = nullptr;
    store->ready = 0;
    store->owns_sqlite_runtime = 0;
    if (connection != nullptr) sqlite3_close_v2(connection);
    if (s_active_store == store) s_active_store = nullptr;
    stop_sqlite_runtime(store);
}

bool is_io_error(int rc) {
    return (rc & 0xff) == SQLITE_IOERR || rc == SQLITE_FULL ||
           rc == SQLITE_CORRUPT || rc == SQLITE_NOTADB;
}

int fail_sql(coffee_shot_store_t *store, const char *operation, int rc) {
    copy_db_error(store, operation, db(store), rc);
    if (is_io_error(rc)) invalidate_store(store);
    return rc;
}

int flush_admission_transaction(coffee_shot_store_t *store) {
    ShotAdmissionState *state = admission(store);
    if (state == nullptr || state->transaction_batch == 0) return SQLITE_OK;
    state->transaction_batch = 0;
    char *detail = nullptr;
    int rc = sqlite3_exec(db(store), "COMMIT", nullptr, nullptr, &detail);
    if (rc == SQLITE_OK) {
        sqlite3_free(detail);
        return SQLITE_OK;
    }
    char message[COFFEE_SHOT_ERROR_BYTES] = {};
    {
        coffee_text_t output_text = coffee_text_begin(message, sizeof(message));
        coffee_text_append(&output_text, "commit TEMP readings: ");
        coffee_text_append(&output_text, detail == nullptr ? sqlite3_errmsg(db(store)) : detail);
        coffee_text_append(&output_text, " (");
        coffee_text_signed(&output_text, rc);
        coffee_text_append(&output_text, ")");
    }
    sqlite3_free(detail);
    copy_error(store, message);
    sqlite3_exec(db(store), "ROLLBACK", nullptr, nullptr, nullptr);
    if (is_io_error(rc)) invalidate_store(store);
    return rc;
}

int exec_sql(coffee_shot_store_t *store, const char *sql,
             const char *operation) {
    char *detail = nullptr;
    int rc = sqlite3_exec(db(store), sql, nullptr, nullptr, &detail);
    if (rc != SQLITE_OK) {
        char message[COFFEE_SHOT_ERROR_BYTES] = {};
        {
            coffee_text_t output_text = coffee_text_begin(message, sizeof(message));
            coffee_text_append(&output_text, operation);
            coffee_text_append(&output_text, ": ");
            coffee_text_append(&output_text, detail == nullptr ? sqlite3_errmsg(db(store)) : detail);
            coffee_text_append(&output_text, " (");
            coffee_text_signed(&output_text, rc);
            coffee_text_append(&output_text, ")");
        }
        sqlite3_free(detail);
        copy_error(store, message);
        if (is_io_error(rc)) invalidate_store(store);
    }
    return rc;
}

int prepare(coffee_shot_store_t *store, const char *sql,
            sqlite3_stmt **statement, const char *operation) {
    int rc = sqlite3_prepare_v2(db(store), sql, -1, statement, nullptr);
    return rc == SQLITE_OK ? rc : fail_sql(store, operation, rc);
}

int finish_statement(coffee_shot_store_t *store, sqlite3_stmt *statement,
                     int rc, const char *operation) {
    int finalize_rc = sqlite3_finalize(statement);
    if (rc == SQLITE_OK) rc = finalize_rc;
    if (rc == SQLITE_NOTFOUND) return rc;
    return rc == SQLITE_OK ? SQLITE_OK : fail_sql(store, operation, rc);
}

int reset_cached_statement(coffee_shot_store_t *store, sqlite3_stmt *statement,
                           const char *operation) {
    if (statement == nullptr) return SQLITE_MISUSE;
    (void)sqlite3_reset(statement);
    const int rc = sqlite3_clear_bindings(statement);
    return rc == SQLITE_OK ? SQLITE_OK : fail_sql(store, operation, rc);
}

int finish_cached_statement(coffee_shot_store_t *store,
                            sqlite3_stmt *statement, int rc,
                            const char *operation) {
    if (statement == nullptr) return SQLITE_MISUSE;
    const int step_rc = rc;
    const int reset_rc = sqlite3_reset(statement);
    const int clear_rc = sqlite3_clear_bindings(statement);
    if (step_rc == SQLITE_NOTFOUND) return step_rc;
    if (step_rc == SQLITE_DONE) {
        rc = reset_rc != SQLITE_OK ? reset_rc : clear_rc;
        if (rc == SQLITE_OK) return SQLITE_OK;
    } else {
        rc = step_rc;
        if (rc == SQLITE_OK && reset_rc != SQLITE_OK) rc = reset_rc;
        if (rc == SQLITE_OK && clear_rc != SQLITE_OK) rc = clear_rc;
    }
    return fail_sql(store, operation, rc);
}

#if defined(COFFEE_SHOT_STORE_TESTING)
int step_cached_insert(sqlite3_stmt *statement, unsigned kind) {
    if (s_test_insert_timing_hook != nullptr) {
        timespec before = {}, after = {};
        clock_gettime(CLOCK_MONOTONIC, &before);
        const int rc = sqlite3_step(statement);
        clock_gettime(CLOCK_MONOTONIC, &after);
        const int64_t seconds = after.tv_sec - before.tv_sec;
        int64_t nanoseconds = after.tv_nsec - before.tv_nsec;
        const int64_t elapsed_ns = seconds * 1000000000LL + nanoseconds;
        s_test_insert_timing_hook(s_test_insert_timing_context,
            static_cast<coffee_shot_store_test_insert_kind_t>(kind),
            elapsed_ns > 0 ? static_cast<uint64_t>(elapsed_ns) : 0);
        return rc;
    }
    return sqlite3_step(statement);
}
#else
#define step_cached_insert(statement, kind) sqlite3_step(statement)
#endif

int begin_transaction(coffee_shot_store_t *store) {
    if (admission(store) != nullptr &&
        admission(store)->transaction_batch != 0) {
        const int flush_rc = flush_admission_transaction(store);
        if (flush_rc != SQLITE_OK) return flush_rc;
    }
    return exec_sql(store, "BEGIN IMMEDIATE", "begin transaction");
}

int rollback_transaction(coffee_shot_store_t *store, int original_rc,
                          const char *operation) {
    const bool admission_batch = admission(store) != nullptr &&
        admission(store)->transaction_batch != 0;
    char original_error[COFFEE_SHOT_ERROR_BYTES] = {};
    coffee_text_copy(original_error, sizeof(original_error), store->error);
    sqlite3 *connection = db(store);
    int rollback_rc = connection == nullptr ? SQLITE_MISUSE :
        sqlite3_exec(connection, "ROLLBACK", nullptr, nullptr, nullptr);
    if (admission_batch)
        admission(store)->transaction_batch = 0;
    if (rollback_rc != SQLITE_OK || is_io_error(original_rc) ||
        is_io_error(rollback_rc)) {
        copy_error(store, original_error[0] == '\0' ?
                   "transaction failed; SQLite connection closed" :
                   original_error);
        invalidate_store(store);
    } else {
        copy_error(store, original_error);
    }
    (void)operation;
    return original_rc;
}

int commit_transaction(coffee_shot_store_t *store) {
    char *detail = nullptr;
    int rc = sqlite3_exec(db(store), "COMMIT", nullptr, nullptr, &detail);
    if (rc == SQLITE_OK) {
        sqlite3_free(detail);
        return SQLITE_OK;
    }
    char message[COFFEE_SHOT_ERROR_BYTES] = {};
    {
        coffee_text_t output_text = coffee_text_begin(message, sizeof(message));
        coffee_text_append(&output_text, "commit: ");
        coffee_text_append(&output_text, detail == nullptr ? sqlite3_errmsg(db(store)) : detail);
        coffee_text_append(&output_text, " (");
        coffee_text_signed(&output_text, rc);
        coffee_text_append(&output_text, ")");
    }
    sqlite3_free(detail);
    copy_error(store, message);
    return rollback_transaction(store, rc, "commit");
}
