

bool initialize_shot_store(bool startup_attempt) {
    if (s_shot_store_ready) return true;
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
        s_shot_store_ready = false;
        set_shot_store_health(2, error);
        set_stop_learning_status(nullptr, false, error);
        set_temperature_learning_status(nullptr, false, error);
        s_shot_store_retry_at_us = now_us() + 5000000ULL;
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
    int rc = coffee_shot_store_open(&s_shot_store, kShotDatabasePath);
    if (startup_attempt) {
        coffee_startup_diagnostics_checkpoint(
            "sqlite_open_migration_returned", "storage",
            rc == SQLITE_OK ? "ok" : "degraded",
            rc == SQLITE_OK ? nullptr : s_shot_store.error);
    }
    if (rc != SQLITE_OK) {
        s_shot_store_ready = false;
        const char *open_error = s_shot_store.error[0] == '\0' ?
            "SQLite database open failed" : s_shot_store.error;
        set_shot_store_health(2, open_error);
        set_stop_learning_status(nullptr, false, open_error);
        set_temperature_learning_status(nullptr, false, open_error);
        s_shot_store_retry_at_us = now_us() + 5000000ULL;
        return false;
    }
    // These loads run sequentially. End each snapshot's lifetime after it is
    // published so their stack storage can be reused.
    {
        coffee_shot_recipe_t selected = {};
        if (startup_attempt) {
            coffee_startup_diagnostics_checkpoint(
                "sqlite_selected_recipe_enter", "storage", "enter", nullptr);
        }
        rc = coffee_shot_store_selected_recipe(&s_shot_store, &selected);
        if (rc == SQLITE_OK) rc = coffee_shot_store_recipe_program(
            &s_shot_store, &selected, &s_storage_recipe_program);
        if (rc != SQLITE_OK) {
            {
                coffee_text_t output_text = coffee_text_begin(s_shot_store.error, sizeof(s_shot_store.error));
                coffee_text_append(&output_text, "selected recipe read failed (");
                coffee_text_signed(&output_text, rc);
                coffee_text_append(&output_text, ")");
            }
            coffee_shot_store_close(&s_shot_store);
            s_shot_store_ready = false;
            set_shot_store_health(2, s_shot_store.error);
            set_stop_learning_status(nullptr, false, s_shot_store.error);
            set_temperature_learning_status(nullptr, false, s_shot_store.error);
            s_shot_store_retry_at_us = now_us() + 5000000ULL;
            if (startup_attempt) {
                coffee_startup_diagnostics_checkpoint(
                    "sqlite_selected_recipe_returned", "storage", "degraded",
                    s_shot_store.error);
            }
            return false;
        }
        // Publish shot control inputs before loading optional learned corrections.
        publish_selected_recipe(selected, s_storage_recipe_program);
    }
    {
        coffee_stop_learning_state_t stop_learning = {};
        const int learning_rc = coffee_shot_store_stop_learning_load(
            &s_shot_store, &stop_learning);
        set_stop_learning_status(learning_rc == SQLITE_OK ? &stop_learning : nullptr,
            learning_rc == SQLITE_OK,
            learning_rc == SQLITE_OK ? nullptr :
                (s_shot_store.error[0] != '\0' ? s_shot_store.error :
                 "stop learning state could not be loaded"));
    }
    {
        coffee_temperature_learning_state_t temperature_learning = {};
        const int temperature_learning_rc =
            coffee_shot_store_temperature_learning_load(
                &s_shot_store, &temperature_learning);
        set_temperature_learning_status(
            temperature_learning_rc == SQLITE_OK ? &temperature_learning : nullptr,
            temperature_learning_rc == SQLITE_OK,
            temperature_learning_rc == SQLITE_OK ? nullptr :
                (s_shot_store.error[0] != '\0' ? s_shot_store.error :
                 "temperature learning state could not be loaded"));
    }
    s_shot_store_ready = true;
    s_shot_store_retry_at_us = 0;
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

bool initialize_storage(bool startup_attempt) {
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
        load_ota_record();
    } else {
        // A prototype record is the sole OTA authority once present. Corrupt
        // or unavailable authority fails closed instead of falling through to
        // the legacy transaction journal.
        s_have_ota_record = false;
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
    initialize_shot_store(startup_attempt);
    return true;
}
