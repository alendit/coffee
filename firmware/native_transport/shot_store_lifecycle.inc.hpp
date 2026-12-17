extern "C" int coffee_schema_apply(void *task, coffee_shot_store_t *store, bool existed);

extern "C" void coffee_sql_record(coffee_shot_store_t *store, const char *operation, int code) {
    copy_db_error(store, operation, db(store), code);
}
extern "C" void coffee_sql_discard(coffee_shot_store_t *store) {
    if (!store->error[0]) copy_error(store, "transaction failed; SQLite connection closed");
    invalidate_store(store);
}
extern "C" void coffee_sql_error(coffee_shot_store_t *store, const char *message) {
    copy_error(store, message);
}
extern "C" int coffee_sql_failed(coffee_shot_store_t *store, const char *operation, int code) {
    return fail_sql(store, operation, code);
}

extern "C" int coffee_shot_store_open(coffee_shot_store_t *store,
                                       const char *path) {
    if (store == nullptr || path == nullptr || path[0] != '/') return SQLITE_MISUSE;
    if (current(store) && coffee_db_event(storage_task_id(), store, COFFEE_DB_RETRY))
        coffee_db_drain(storage_task_id(), store);
    if (!coffee_db_claim(storage_task_id(), store)) return SQLITE_BUSY;
    memset(store, 0, sizeof(*store));
    if (!text_fits(path, 512)) {
        coffee_db_release(storage_task_id(), store);
        copy_error(store, "database path is invalid or too long");
        return SQLITE_CANTOPEN;
    }
    struct stat file_info = {};
    bool existed = stat(path, &file_info) == 0;
    if (existed && file_info.st_size == 0) {
        coffee_db_release(storage_task_id(), store);
        copy_error(store, "existing SQLite database is empty; refusing recreation");
        return SQLITE_CORRUPT;
    }
    if (!existed && errno != ENOENT) {
        coffee_db_release(storage_task_id(), store);
        copy_error(store, "could not inspect SQLite database path");
        return SQLITE_CANTOPEN;
    }
#if defined(ESP_PLATFORM)
    void *heap = heap_caps_malloc(kSqliteHeapBytes,
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (heap == nullptr) {
        coffee_db_release(storage_task_id(), store);
        copy_error(store, "SQLite PSRAM heap allocation failed");
        return SQLITE_NOMEM;
    }
#else
    void *heap = s_host_sqlite_heap;
#endif
    coffee_db_attach(storage_task_id(), store, COFFEE_DB_ACQUIRE_HEAP, heap);
    // A 4 KiB page plus its header rounds up to 8 KiB in memsys5. Give
    // the page cache exact-size slots within the existing PSRAM reservation.
    int page_header = 0;
    int rc = sqlite3_config(SQLITE_CONFIG_PCACHE_HDRSZ, &page_header);
    const int slot_bytes = (4096 + page_header + 7) & ~7;
    const int slots = static_cast<int>((kSqliteHeapBytes * 2 / 5) / slot_bytes);
    const int cache_bytes = slots * slot_bytes;
    auto *memory = static_cast<unsigned char *>(heap);
    if (rc == SQLITE_OK)
        rc = sqlite3_config(SQLITE_CONFIG_PAGECACHE, memory, slot_bytes, slots);
    if (rc == SQLITE_OK)
        rc = sqlite3_config(SQLITE_CONFIG_HEAP, memory + cache_bytes,
                            static_cast<int>(kSqliteHeapBytes) - cache_bytes, 8);
    if (rc == SQLITE_OK) rc = sqlite3_config(SQLITE_CONFIG_MEMSTATUS, 0);
    if (rc == SQLITE_OK) rc = sqlite3_initialize();
    if (rc != SQLITE_OK) {
        copy_db_error(store, "initialize SQLite", nullptr, rc);
        invalidate_store(store);
        return rc;
    }
    rc = coffee_sqlite_vfs_register();
    if (rc != SQLITE_OK) {
        copy_db_error(store, "register SQLite VFS", nullptr, rc);
        invalidate_store(store);
        return rc;
    }
    int open_flags = SQLITE_OPEN_READWRITE | (existed ? 0 : SQLITE_OPEN_CREATE);
    sqlite3 *connection = nullptr;
    rc = sqlite3_open_v2(path, &connection, open_flags, "coffee");
    coffee_db_attach(storage_task_id(), store, COFFEE_DB_ATTACH, connection);
    if (rc != SQLITE_OK) {
        copy_db_error(store, "open SQLite database", connection, rc);
        invalidate_store(store);
        return rc;
    }
    sqlite3_extended_result_codes(connection, 1);
    rc = sqlite3_db_config(connection, SQLITE_DBCONFIG_DEFENSIVE, 1, nullptr);
    if (rc == SQLITE_OK)
        rc = sqlite3_db_config(connection, SQLITE_DBCONFIG_TRUSTED_SCHEMA, 0, nullptr);
    // Keep binding changes from recompiling cached recording queries on the
    // storage task. Schema changes can still require a reprepare.
    if (rc == SQLITE_OK)
        rc = sqlite3_db_config(connection, SQLITE_DBCONFIG_ENABLE_QPSG, 1, nullptr);
    if (rc == SQLITE_OK) rc = configure_memory_bounds(store);
    if (rc == SQLITE_OK)
        rc = exec_sql(store, "PRAGMA locking_mode=EXCLUSIVE;",
                      "set exclusive SQLite locking before recovery");
    if (rc == SQLITE_OK) rc = coffee_schema_apply(storage_task_id(), store, existed);
    if (rc != SQLITE_OK) {
        if (store->error[0] == '\0')
            copy_db_error(store, "configure or migrate database", db(store), rc);
        coffee_shot_store_close(store);
        return rc;
    }
    coffee_db_attach(storage_task_id(), store, COFFEE_DB_STAGE, allocate_admission_state());
    if (admission(store) == nullptr) {
        copy_error(store, "shot staging PSRAM allocation failed");
        store->ready = 1;
        return SQLITE_OK;
    }
    rc = create_pending_tables(store);
    if (rc == SQLITE_OK)
        rc = prepare_staging_statements(store, admission(store));
    if (rc != SQLITE_OK) {
        coffee_shot_store_close(store);
        return rc;
    }
    store->ready = 1;
    store->error[0] = '\0';
    return SQLITE_OK;
}

extern "C" void coffee_shot_store_close(coffee_shot_store_t *store) {
    if (!current(store)) return;
    if (db(store) != nullptr) (void)run_transaction(store, COFFEE_DB_FLUSH);
    coffee_db_drain(storage_task_id(), store);
}

extern "C" int coffee_shot_store_extended_error(coffee_shot_store_t *store, int fallback) {
    auto *handle = db(store);
    int rc = handle ? sqlite3_extended_errcode(handle) : SQLITE_OK;
    return rc == SQLITE_OK ? fallback : rc;
}

#ifndef ESP_PLATFORM
extern "C" void *coffee_shot_store_test_db(coffee_shot_store_t *store) {
    return db(store);
}
#endif

#ifdef COFFEE_SHOT_STORE_TESTING
extern "C" void coffee_shot_store_test_set_insert_timing_hook(
    coffee_shot_store_t *store,
    coffee_shot_store_test_insert_timing_fn callback, void *context) {
    if (!current(store)) return;
    s_test_insert_timing_hook = callback;
    s_test_insert_timing_context = context;
}
#endif
