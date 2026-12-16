__attribute__((noinline))
bool process_shot_loss_snapshot(ShotStorage &storage, coffee_shot_loss_t &loss) {
    int rc = coffee_shot_store_apply_loss(&storage.db, &loss);
    if ((rc == SQLITE_OK || rc == COFFEE_SHOT_STORE_ADMISSION_DROPPED) &&
        loss.has_secondary) {
        // The first synchronous call is complete. Reuse its detached
        // buffer. Both identity counters still refer to the snapshot
        // taken under the lock and must match before acknowledging.
        loss.has_secondary = 0;
        loss.start = loss.secondary_start;
        loss.failed_sequence = loss.secondary_failed_sequence;
        loss.failed_at_us = loss.secondary_failed_at_us;
        loss.quality_flags = loss.secondary_quality_flags;
        loss.minimum_duration_observed =
            loss.secondary_minimum_duration_observed;
        const int secondary_rc = coffee_shot_store_apply_loss(
            &storage.db, &loss);
        if (secondary_rc != COFFEE_SHOT_STORE_ADMISSION_DROPPED)
            rc = secondary_rc;
    }
    if (rc == SQLITE_OK || rc == COFFEE_SHOT_STORE_ADMISSION_DROPPED)
        return acknowledge_shot_loss(loss.generation, loss.revision);
    if (!storage.db.ready) {
        set_shot_store_health(2, storage.db.error[0] == '\0' ?
            "SQLite loss recovery failed" : storage.db.error);
        storage.retry_at_us = now_us() + 5000000ULL;
    } else {
        set_shot_store_health(2, storage.db.error[0] == '\0' ?
            "shot loss discard failed" : storage.db.error);
    }
    return false;
}

void shot_store_failed(ShotStorage &storage, const coffee_shot_event_t &event, int result) {
    int extended_result = result;
    if (storage.db.connection != nullptr) {
        const int connection_result =
            sqlite3_extended_errcode(static_cast<sqlite3 *>(
                storage.db.connection));
        if (connection_result != SQLITE_OK) extended_result = connection_result;
    }
    record_first_shot_store_failure(result, extended_result);
    latch_shot_loss(&event, COFFEE_SHOT_QUALITY_STORAGE_LOSS, false);
    if (!storage.db.ready) {
        const char *error = storage.db.error[0] == '\0' ?
            "SQLite transaction failed" : storage.db.error;
        set_shot_store_health(2, error);
        storage.retry_at_us = now_us() + 5000000ULL;
    } else if (result != SQLITE_OK) {
        set_shot_store_health(2, storage.db.error[0] == '\0' ?
            "shot event transaction failed" : storage.db.error);
    }
}