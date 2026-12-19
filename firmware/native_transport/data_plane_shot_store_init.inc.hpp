extern "C" __attribute__((noinline))
bool initialize_shot_store(ShotStorage &storage, bool startup_attempt) {
    return coffee_db_start(&storage.db, &storage.query, &storage.retry_at_us,
                           kShotDatabasePath, startup_attempt);
}

extern "C" int coffee_storage_directory() {
    return mkdir(kShotDataDirectory, 0775) == 0 || errno == EEXIST ? 0 : errno;
}

extern "C" __attribute__((noinline))
bool initialize_storage(ShotStorage &storage, bool startup_attempt) {
    if (startup_attempt) {
        coffee_startup_diagnostics_checkpoint(
            "storage_mount_enter", "storage", "enter", nullptr);
    }
    const bool mounted = mount_storage();
    __atomic_store_n(&s_storage_probe_completed, true, __ATOMIC_RELEASE);
    if (startup_attempt) {
        coffee_startup_diagnostics_checkpoint(
            "storage_mount_returned", "storage",
            mounted ? "ok" : "degraded",
            mounted ? nullptr : "storage mount failed");
    }
    if (!mounted) {
        return false;
    }
    if (const char *error = coffee_update_mount(storage.files.bytes)) {
        status_error(error);
    }
    refresh_catalog();
    while (s_total_log_bytes > kMaxLogBytes && remove_oldest_log_file()) {
    }
    refresh_catalog();
    if (startup_attempt) {
        coffee_startup_diagnostics_checkpoint(
            "capture_log_open_enter", "storage", "enter", nullptr);
    }
    const bool log_open = open_current_log();
    if (startup_attempt) {
        coffee_startup_diagnostics_checkpoint(
            "capture_log_open_returned", "storage",
            log_open ? "ok" : "degraded",
            log_open ? nullptr : "capture log open failed");
    }
    if (!log_open) {
        status_error("cannot open capture log");
    }
    initialize_shot_store(storage, startup_attempt);
    return true;
}
