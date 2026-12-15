extern "C" int coffee_shot_store_open(coffee_shot_store_t *store,
                                       const char *path) {
    if (store == nullptr || path == nullptr || path[0] != '/') return SQLITE_MISUSE;
    if (s_active_store == store) return SQLITE_BUSY;
    memset(store, 0, sizeof(*store));
    if (s_active_store != nullptr) {
        copy_error(store, "another SQLite store already owns the VFS");
        return SQLITE_BUSY;
    }
    if (!text_fits(path, 512)) {
        copy_error(store, "database path is invalid or too long");
        return SQLITE_CANTOPEN;
    }
    struct stat file_info = {};
    bool existed = stat(path, &file_info) == 0;
    if (existed && file_info.st_size == 0) {
        copy_error(store, "existing SQLite database is empty; refusing recreation");
        return SQLITE_CORRUPT;
    }
    if (!existed && errno != ENOENT) {
        copy_error(store, "could not inspect SQLite database path");
        return SQLITE_CANTOPEN;
    }
#if defined(ESP_PLATFORM)
    store->sqlite_heap = heap_caps_malloc(kSqliteHeapBytes,
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (store->sqlite_heap == nullptr) {
        copy_error(store, "SQLite PSRAM heap allocation failed");
        return SQLITE_NOMEM;
    }
#else
    store->sqlite_heap = s_host_sqlite_heap;
#endif
    // A 4 KiB page plus its header rounds up to 8 KiB in memsys5. Give
    // the page cache exact-size slots within the existing PSRAM reservation.
    int page_header = 0;
    int rc = sqlite3_config(SQLITE_CONFIG_PCACHE_HDRSZ, &page_header);
    const int slot_bytes = (4096 + page_header + 7) & ~7;
    const int slots = static_cast<int>((kSqliteHeapBytes * 2 / 5) / slot_bytes);
    const int cache_bytes = slots * slot_bytes;
    auto *memory = static_cast<unsigned char *>(store->sqlite_heap);
    if (rc == SQLITE_OK)
        rc = sqlite3_config(SQLITE_CONFIG_PAGECACHE, memory, slot_bytes, slots);
    if (rc == SQLITE_OK)
        rc = sqlite3_config(SQLITE_CONFIG_HEAP, memory + cache_bytes,
                            static_cast<int>(kSqliteHeapBytes) - cache_bytes, 8);
    if (rc == SQLITE_OK) rc = sqlite3_config(SQLITE_CONFIG_MEMSTATUS, 0);
    if (rc == SQLITE_OK) rc = sqlite3_initialize();
    if (rc != SQLITE_OK) {
        copy_db_error(store, "initialize SQLite", nullptr, rc);
        stop_sqlite_runtime(store);
        return rc;
    }
    rc = coffee_sqlite_vfs_register();
    if (rc != SQLITE_OK) {
        copy_db_error(store, "register SQLite VFS", nullptr, rc);
        stop_sqlite_runtime(store);
        return rc;
    }
    int open_flags = SQLITE_OPEN_READWRITE | (existed ? 0 : SQLITE_OPEN_CREATE);
    sqlite3 *connection = nullptr;
    rc = sqlite3_open_v2(path, &connection, open_flags, "coffee");
    store->connection = connection;
    store->owns_sqlite_runtime = 1;
    if (rc != SQLITE_OK) {
        copy_db_error(store, "open SQLite database", connection, rc);
        invalidate_store(store);
        return rc;
    }
    s_active_store = store;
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
    if (rc == SQLITE_OK)
        rc = pragma_text_is(store, "PRAGMA locking_mode", "exclusive");
    int application_id = 0;
    int schema_version = 0;
    if (rc == SQLITE_OK)
        rc = pragma_integer(store, "PRAGMA application_id", &application_id);
    if (rc == SQLITE_OK) rc = pragma_integer(store, "PRAGMA user_version", &schema_version);
    if (rc != SQLITE_OK) {
        coffee_shot_store_close(store);
        return rc;
    }
    if (schema_version > kSchemaVersion) {
        copy_error(store, "database schema is newer than this firmware");
        coffee_shot_store_close(store);
        return SQLITE_SCHEMA;
    }
    bool recovered_empty_database = false;
    if (existed && schema_version == 0 && application_id == 0) {
        rc = check_quick_integrity(store);
        int object_count = -1;
        if (rc == SQLITE_OK) rc = schema_object_count(store, &object_count);
        if (rc != SQLITE_OK) {
            coffee_shot_store_close(store);
            return rc;
        }
        recovered_empty_database = object_count == 0;
    }
    const bool new_database =
        (!existed && schema_version == 0 && application_id == 0) ||
        recovered_empty_database;
    const bool supported_database = existed && application_id == kApplicationId &&
        schema_version >= 1 && schema_version <= kSchemaVersion;
    if (!new_database && !supported_database) {
        copy_error(store, "database is corrupt or has an unsupported schema");
        coffee_shot_store_close(store);
        return SQLITE_CORRUPT;
    }
    // SQLite recovers its journal while opening the database. Scanning every
    // historical sample here delays recipe restoration and the shot consumer
    // for tens of seconds on SD; ordinary reads still report corrupt pages.
    if (rc == SQLITE_OK) rc = configure_database(store);
    if (rc == SQLITE_OK && new_database) rc = migrate_new_database(store);
    if (rc == SQLITE_OK && supported_database && schema_version == 1)
        rc = migrate_schema_1_to_2(store);
    if (rc == SQLITE_OK && supported_database && schema_version <= 2)
        rc = migrate_schema_2_to_3(store);
    if (rc == SQLITE_OK && supported_database && schema_version <= 3)
        rc = migrate_schema_3_to_4(store);
    if (rc == SQLITE_OK && supported_database && schema_version <= 4)
        rc = migrate_schema_4_to_5(store);
    if (rc == SQLITE_OK && supported_database && schema_version <= 5)
        rc = migrate_schema_5_to_6(store);
    if (rc == SQLITE_OK && new_database)
        rc = migrate_schema_6_to_7(store);
    else if (rc == SQLITE_OK && supported_database && schema_version <= 6)
        rc = migrate_schema_6_to_7(store);
    if (rc == SQLITE_OK && new_database)
        rc = migrate_schema_7_to_8(store);
    else if (rc == SQLITE_OK && supported_database && schema_version <= 7)
        rc = migrate_schema_7_to_8(store);
    if (rc == SQLITE_OK && new_database)
        rc = migrate_schema_8_to_9(store);
    else if (rc == SQLITE_OK && supported_database && schema_version <= 8)
        rc = migrate_schema_8_to_9(store);
    if (rc == SQLITE_OK && new_database)
        rc = migrate_schema_9_to_10(store);
    else if (rc == SQLITE_OK && supported_database && schema_version <= 9)
        rc = migrate_schema_9_to_10(store);
    if (rc == SQLITE_OK && new_database)
        rc = migrate_schema_10_to_11(store);
    else if (rc == SQLITE_OK && supported_database && schema_version <= 10)
        rc = migrate_schema_10_to_11(store);
    if (rc == SQLITE_OK && new_database)
        rc = migrate_schema_11_to_12(store);
    else if (rc == SQLITE_OK && supported_database && schema_version <= 11)
        rc = migrate_schema_11_to_12(store);
    if (rc == SQLITE_OK && new_database)
        rc = migrate_schema_12_to_13(store);
    else if (rc == SQLITE_OK && supported_database && schema_version <= 12)
        rc = migrate_schema_12_to_13(store);
    if (rc == SQLITE_OK && new_database)
        rc = migrate_schema_13_to_14(store);
    else if (rc == SQLITE_OK && supported_database && schema_version <= 13)
        rc = migrate_schema_13_to_14(store);
    if (rc == SQLITE_OK && new_database)
        rc = migrate_schema_14_to_15(store);
    else if (rc == SQLITE_OK && supported_database && schema_version <= 14)
        rc = migrate_schema_14_to_15(store);
    if (rc == SQLITE_OK && new_database)
        rc = migrate_schema_15_to_16(store);
    else if (rc == SQLITE_OK && supported_database && schema_version <= 15)
        rc = migrate_schema_15_to_16(store);
    if (rc == SQLITE_OK && new_database)
        rc = migrate_schema_16_to_17(store);
    else if (rc == SQLITE_OK && supported_database && schema_version <= 16)
        rc = migrate_schema_16_to_17(store);
    if (rc == SQLITE_OK && new_database)
        rc = migrate_schema_17_to_18(store);
    else if (rc == SQLITE_OK && supported_database && schema_version <= 17)
        rc = migrate_schema_17_to_18(store);
    if (rc == SQLITE_OK && (new_database ||
        (supported_database && schema_version <= 18)))
        rc = migrate_schema_18_to_19(store);
    if (rc == SQLITE_OK && (new_database ||
        (supported_database && schema_version <= 19)))
        rc = migrate_schema_19_to_20(store);
    if (rc == SQLITE_OK && (new_database || schema_version <= 20))
        rc = migrate_schema_20_to_21(store);
    if (rc == SQLITE_OK && (new_database || schema_version <= 21))
        rc = migrate_schema_21_to_22(store);
    if (rc == SQLITE_OK && (new_database || schema_version <= 22))
        rc = migrate_schema_22_to_23(store);
    if (rc == SQLITE_OK && (new_database || schema_version <= 23))
        rc = migrate_schema_23_to_24(store);
    if (rc == SQLITE_OK) rc = ensure_pressure_i2c_columns(store);
    if (rc != SQLITE_OK) {
        if (store->error[0] == '\0')
            copy_db_error(store, "configure or migrate database", db(store), rc);
        coffee_shot_store_close(store);
        return rc;
    }
    if (rc == SQLITE_OK)
        rc = exec_sql(store,
            "DELETE FROM shot_thermal_samples WHERE NOT EXISTS("
            "SELECT 1 FROM shots WHERE shots.id=shot_thermal_samples.shot_id)",
            "remove interrupted provisional thermal traces");
    if (rc == SQLITE_OK && new_database) rc = check_quick_integrity(store);
    if (rc == SQLITE_OK) rc = mark_active_interrupted(store);
    if (rc != SQLITE_OK) {
        coffee_shot_store_close(store);
        return rc;
    }
    store->staging = allocate_admission_state();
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
    if (store == nullptr) return;
    const bool owned_store = s_active_store == store;
#if defined(COFFEE_SHOT_STORE_TESTING)
    if (owned_store) {
        s_test_insert_timing_hook = nullptr;
        s_test_insert_timing_context = nullptr;
    }
#endif
    if (db(store) != nullptr) (void)flush_admission_transaction(store);
    // A failed flush may already have closed the connection and heap.
    sqlite3 *connection = db(store);
    release_admission_state(store);
    store->connection = nullptr;
    store->ready = 0;
    if (connection != nullptr) {
        int rc = sqlite3_close(connection);
        if (rc != SQLITE_OK) sqlite3_close_v2(connection);
    }
    if (owned_store) s_active_store = nullptr;
    if (store->owns_sqlite_runtime) stop_sqlite_runtime(store);
    store->owns_sqlite_runtime = 0;
}

#ifdef COFFEE_SHOT_STORE_TESTING
extern "C" void coffee_shot_store_test_set_insert_timing_hook(
    coffee_shot_store_t *store,
    coffee_shot_store_test_insert_timing_fn callback, void *context) {
    if (store != s_active_store) return;
    s_test_insert_timing_hook = callback;
    s_test_insert_timing_context = context;
}
#endif
