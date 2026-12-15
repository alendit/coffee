

bool initialize_shot_store(ShotStorage &storage, bool startup_attempt) {
    if (storage.db.ready) return true;
    storage.fit_pending = false;  // Loading the selected recipe reuses query scratch.
    const auto unavailable = [&](const char *error) {
        set_shot_store_health(2, error);
        set_stop_learning_status(nullptr, false, error);
        set_temperature_learning_status(nullptr, false, error);
        storage.retry_at_us = now_us() + 5000000ULL;
    };
    if (startup_attempt) {
        coffee_startup_diagnostics_checkpoint(
            "sqlite_directory_enter", "storage", "enter", nullptr);
    }
    if (mkdir(kShotDataDirectory, 0775) != 0 && errno != EEXIST) {
        char error[64] = {};
        {
            coffee_text_t output_text = coffee_text_begin(error, sizeof(error));
            coffee_text_append(&output_text, "database directory: errno ");
            coffee_text_signed(&output_text, errno);
        }
        unavailable(error);
        if (startup_attempt) {
            coffee_startup_diagnostics_checkpoint(
                "sqlite_directory_returned", "storage", "degraded", error);
        }
        return false;
    }
    if (startup_attempt) {
        coffee_startup_diagnostics_checkpoint(
            "sqlite_open_migration_enter", "storage", "enter", nullptr);
    }
    int rc = coffee_shot_store_open(&storage.db, kShotDatabasePath);
    if (startup_attempt) {
        coffee_startup_diagnostics_checkpoint(
            "sqlite_open_migration_returned", "storage",
            rc == SQLITE_OK ? "ok" : "degraded",
            rc == SQLITE_OK ? nullptr : storage.db.error);
    }
    if (rc != SQLITE_OK) {
        const char *open_error = storage.db.error[0] == '\0' ?
            "SQLite database open failed" : storage.db.error;
        unavailable(open_error);
        return false;
    }
    // Each load publishes its value before the next reuses the query slot.
    {
        auto &selected = storage.query.selection;
        if (startup_attempt) {
            coffee_startup_diagnostics_checkpoint(
                "sqlite_selected_recipe_enter", "storage", "enter", nullptr);
        }
        rc = storage.read_selection();
        if (rc != SQLITE_OK) {
            {
                coffee_text_t output_text = coffee_text_begin(storage.db.error, sizeof(storage.db.error));
                coffee_text_append(&output_text, "selected recipe read failed (");
                coffee_text_signed(&output_text, rc);
                coffee_text_append(&output_text, ")");
            }
            coffee_shot_store_close(&storage.db);
            unavailable(storage.db.error);
            if (startup_attempt) {
                coffee_startup_diagnostics_checkpoint(
                    "sqlite_selected_recipe_returned", "storage", "degraded",
                    storage.db.error);
            }
            return false;
        }
        // Publish shot control inputs before loading optional learned corrections.
        publish_selected_recipe(selected.recipe, selected.program);
    }
    {
        auto &stop_learning = storage.query.stop_learning;
        const int learning_rc = coffee_shot_store_stop_learning_load(
            &storage.db, &stop_learning);
        set_stop_learning_status(learning_rc == SQLITE_OK ? &stop_learning : nullptr,
            learning_rc == SQLITE_OK,
            learning_rc == SQLITE_OK ? nullptr :
                (storage.db.error[0] != '\0' ? storage.db.error :
                 "stop learning state could not be loaded"));
    }
    {
        auto &temperature_learning = storage.query.temperature_learning;
        const int temperature_learning_rc =
            coffee_shot_store_temperature_learning_load(
                &storage.db, &temperature_learning);
        set_temperature_learning_status(
            temperature_learning_rc == SQLITE_OK ? &temperature_learning : nullptr,
            temperature_learning_rc == SQLITE_OK,
            temperature_learning_rc == SQLITE_OK ? nullptr :
                (storage.db.error[0] != '\0' ? storage.db.error :
                 "temperature learning state could not be loaded"));
    }
    storage.retry_at_us = 0;
    set_shot_store_health(1, nullptr);
    if (startup_attempt) {
        coffee_startup_diagnostics_checkpoint(
            "sqlite_store_ready", "storage", "ok", nullptr);
    }
    return true;
}

__attribute__((noinline))
coffee_usb_ota_poc_lookup_t load_usb_ota_poc_state_and_diagnostics() {
    coffee_usb_ota_poc_record_t poc_record = {};
    const coffee_usb_ota_poc_lookup_t poc_lookup =
        coffee_usb_ota_poc_nvs_load(&poc_record);
    publish_usb_ota_poc(poc_lookup,
        poc_lookup == COFFEE_USB_OTA_POC_LOOKUP_PRESENT ? &poc_record : nullptr);
    coffee_usb_ota_poc_diagnostics_t poc_diagnostics = {};
    coffee_usb_ota_poc_nvs_diagnostics_read(&poc_diagnostics);
    publish_usb_ota_poc_diagnostics(&poc_diagnostics);
    return poc_lookup;
}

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
    if (mkdir("/sd/coffee-ota", 0775) != 0 && errno != EEXIST) {
        status_error("cannot create OTA transaction directory");
    }
    const coffee_usb_ota_poc_lookup_t poc_lookup =
        load_usb_ota_poc_state_and_diagnostics();
    if (poc_lookup == COFFEE_USB_OTA_POC_LOOKUP_ABSENT) {
        load_ota_record(storage.files.journal);
    } else {
        // A prototype record is the sole OTA authority once present. Corrupt
        // or unavailable authority fails closed instead of falling through to
        // the legacy transaction journal.
        storage.files.journal.available = false;
        if (poc_lookup != COFFEE_USB_OTA_POC_LOOKUP_PRESENT) {
            status_error("USB OTA POC record is corrupt or unavailable");
        }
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
