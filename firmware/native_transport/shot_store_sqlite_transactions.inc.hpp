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
