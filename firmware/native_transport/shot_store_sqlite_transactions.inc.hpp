void copy_error(coffee_shot_store_t *store, const char *message) {
    if (store == nullptr) return;
    coffee_text_copy(store->error, sizeof(store->error),
        message == nullptr ? "SQLite storage error" : message);
}

extern "C" void coffee_sql_message(coffee_shot_store_t *store, const char *operation,
                                   const char *detail, int rc) {
    char buffer[COFFEE_SHOT_ERROR_BYTES] = {};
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

extern "C" void coffee_sql_revoke(coffee_shot_store_t *store) {
    store->ready = 0;
#if defined(COFFEE_SHOT_STORE_TESTING)
    s_test_insert_timing_hook = nullptr;
    s_test_insert_timing_context = nullptr;
#endif
}

int fail_sql(coffee_shot_store_t *store, const char *operation, int rc) {
    return coffee_db_failed(storage_task_id(), store, operation, rc);
}

__attribute__((noinline))
int run_transaction(coffee_shot_store_t *store, uint8_t request, int code = SQLITE_OK) {
    return coffee_db_transaction(storage_task_id(), store, request, code);
}

int prepare(coffee_shot_store_t *store, const char *sql,
            Statement *statement, const char *operation) {
    const int rc = statement->prepare(store, sql);
    // Rejected loans cannot write an error into a foreign or busy owner.
    if (rc == SQLITE_MISUSE) return rc;
    if (rc == SQLITE_OK && !statement->installed()) {
        copy_error(store, "SQLite statement capacity reached");
        return SQLITE_NOMEM;
    }
    return rc == SQLITE_OK ? rc : fail_sql(store, operation, rc);
}

int finish_statement(coffee_shot_store_t *store, const Statement &statement,
                     int rc, const char *operation) {
    int finalize_rc = statement.finalize();
    if (rc == SQLITE_OK) rc = finalize_rc;
    if (rc == SQLITE_NOTFOUND) return rc;
    return rc == SQLITE_OK ? SQLITE_OK : fail_sql(store, operation, rc);
}

int reset_cached_statement(coffee_shot_store_t *store, const Statement &statement,
                           const char *operation) {
    (void)statement.reset();
    const int rc = statement.clear_bindings();
    return rc == SQLITE_OK ? SQLITE_OK : fail_sql(store, operation, rc);
}

int finish_cached_statement(coffee_shot_store_t *store,
                            const Statement &statement, int rc,
                            const char *operation) {
    const int step_rc = rc;
    const int reset_rc = statement.reset();
    const int clear_rc = statement.clear_bindings();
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

#if !defined(ESP_PLATFORM)
extern "C" uint64_t coffee_sql_timing_begin(uint8_t) {
#if defined(COFFEE_SHOT_STORE_TESTING)
    if (s_test_insert_timing_hook != nullptr) {
        timespec now = {};
        clock_gettime(CLOCK_MONOTONIC, &now);
        return static_cast<uint64_t>(now.tv_sec) * 1000000000U + now.tv_nsec;
    }
#endif
    return 0;
}
extern "C" void coffee_sql_timing_end(uint8_t kind, uint64_t before) {
#if defined(COFFEE_SHOT_STORE_TESTING)
    if (before && s_test_insert_timing_hook != nullptr) {
        const uint64_t after = coffee_sql_timing_begin(kind);
        s_test_insert_timing_hook(s_test_insert_timing_context,
            static_cast<coffee_shot_store_test_insert_kind_t>(kind),
            after > before ? after - before : 0);
    }
#else
    (void)kind;
    (void)before;
#endif
}
#endif
