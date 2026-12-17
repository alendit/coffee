// Borrow a snapshot of the reset fence. The storage owner yields between
// pages. Only a committed receipt may replace the live learning state.
static void __attribute__((noinline)) temperature_fit_after_close(ShotStorage &storage) {
    portENTER_CRITICAL(&s_lock);
    const bool reset_unresolved = s_temperature_learning_reset_unresolved;
    const bool loaded = s_temperature_learning_loaded;
    portEXIT_CRITICAL(&s_lock);
    const int rc = coffee_db_fit_next(&storage.db, &storage.query, reset_unresolved);
    if (rc == SQLITE_OK) {
        set_temperature_learning_status(&storage.query.temperature_learning, true, nullptr);
    } else if (rc > 0) {
        set_temperature_learning_status(nullptr, loaded,
            storage.db.error[0] != '\0' ? storage.db.error :
                "thermal response fit state could not be written");
    }
}
