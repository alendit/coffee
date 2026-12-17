sqlite3 *db(coffee_shot_store_t *store) {
    return static_cast<sqlite3 *>(
        coffee_db_resource(storage_task_id(), store, COFFEE_DB_CONNECTION));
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

void drain_store(coffee_shot_store_t *store, uint8_t reason) {
    if (!current(store) || !coffee_db_event(storage_task_id(), store, reason)) return;
    store->ready = 0;
#if defined(COFFEE_SHOT_STORE_TESTING)
    s_test_insert_timing_hook = nullptr;
    s_test_insert_timing_context = nullptr;
#endif
    coffee_stmt_drain(storage_task_id(), store);
    release_admission_state(store);
    auto *connection = static_cast<sqlite3 *>(
        coffee_db_resource(storage_task_id(), store, COFFEE_DB_DISCONNECT));
    // A busy close cannot release the VFS or its allocator. The owner
    // remains unavailable, retaining exactly the resources needed to retry.
    int rc = connection ? sqlite3_close(connection) : SQLITE_OK;
    if (!coffee_db_event(storage_task_id(), store, COFFEE_DB_CLOSED, rc)) {
        copy_error(store, "SQLite close pending");
        return;
    }
    if (!coffee_db_event(storage_task_id(), store, COFFEE_DB_STOP, sqlite3_shutdown())) {
        copy_error(store, "SQLite shutdown pending");
        return;
    }
    auto *heap = coffee_db_resource(storage_task_id(), store, COFFEE_DB_HEAP);
#if defined(ESP_PLATFORM)
    if (heap) heap_caps_free(heap);
#else
    (void)heap;
#endif
    coffee_db_release(storage_task_id(), store);
}

void invalidate_store(coffee_shot_store_t *store) {
    drain_store(store, COFFEE_DB_INVALIDATE);
}

int fail_sql(coffee_shot_store_t *store, const char *operation, int rc) {
    copy_db_error(store, operation, db(store), rc);
    if (coffee_db_event(storage_task_id(), store, COFFEE_DB_FAILED, rc)) invalidate_store(store);
    return rc;
}

__attribute__((noinline))
int run_transaction(coffee_shot_store_t *store, uint8_t request, int code = SQLITE_OK) {
    return coffee_db_transaction(storage_task_id(), store, request, code);
}

int exec_sql(coffee_shot_store_t *store, const char *sql, const char *operation) {
    int rc = sqlite3_exec(db(store), sql, nullptr, nullptr, nullptr);
    return rc == SQLITE_OK ? rc : fail_sql(store, operation, rc);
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

#if defined(COFFEE_SHOT_STORE_TESTING)
int step_cached_insert(const Statement &statement, unsigned kind) {
    if (s_test_insert_timing_hook != nullptr) {
        timespec before = {}, after = {};
        clock_gettime(CLOCK_MONOTONIC, &before);
        const int rc = statement.step();
        clock_gettime(CLOCK_MONOTONIC, &after);
        const int64_t seconds = after.tv_sec - before.tv_sec;
        int64_t nanoseconds = after.tv_nsec - before.tv_nsec;
        const int64_t elapsed_ns = seconds * 1000000000LL + nanoseconds;
        s_test_insert_timing_hook(s_test_insert_timing_context,
            static_cast<coffee_shot_store_test_insert_kind_t>(kind),
            elapsed_ns > 0 ? static_cast<uint64_t>(elapsed_ns) : 0);
        return rc;
    }
    return statement.step();
}
#else
#define step_cached_insert(statement, kind) statement.step()
#endif
