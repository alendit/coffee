extern "C" void coffee_sql_discard(coffee_shot_store_t *store) {
    if (!store->error[0]) copy_error(store, "transaction failed; SQLite connection closed");
    invalidate_store(store);
}
extern "C" void coffee_sql_error(coffee_shot_store_t *store, const char *message) {
    copy_error(store, message);
}
extern "C" int coffee_sql_file(const char *path) {
    struct stat info = {};
    if (stat(path, &info) == 0) return info.st_size == 0 ? 2 : 1;
    return errno == ENOENT ? 0 : -1;
}

extern "C" void *coffee_sql_heap(int *bytes) {
    *bytes = static_cast<int>(kSqliteHeapBytes);
#if defined(ESP_PLATFORM)
    return heap_caps_malloc(kSqliteHeapBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
    return s_host_sqlite_heap;
#endif
}

extern "C" int coffee_shot_store_open(coffee_shot_store_t *store, const char *path) {
    return coffee_db_open(storage_task_id(), store, path, path ? strnlen(path, 512) : 0);
}

extern "C" void coffee_shot_store_close(coffee_shot_store_t *store) {
    coffee_db_close(storage_task_id(), store);
}

extern "C" int coffee_shot_store_extended_error(coffee_shot_store_t *store, int fallback) {
    return coffee_db_extended_error(storage_task_id(), store, fallback);
}

#ifndef ESP_PLATFORM
extern "C" void *coffee_db_test_connection(void *, coffee_shot_store_t *);
extern "C" void *coffee_shot_store_test_db(coffee_shot_store_t *store) {
    return coffee_db_test_connection(storage_task_id(), store);
}
#endif

#ifdef COFFEE_SHOT_STORE_TESTING
extern "C" void coffee_shot_store_test_set_insert_timing_hook(
    coffee_shot_store_t *store,
    coffee_shot_store_test_insert_timing_fn callback, void *context) {
    if (!coffee_db_current(storage_task_id(), store)) return;
    s_test_insert_timing_hook = callback;
    s_test_insert_timing_context = context;
}
#endif
