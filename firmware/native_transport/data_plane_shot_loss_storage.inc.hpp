

bool shot_store_event_closes_history(const coffee_shot_event_t &event) {
    if (event.type == COFFEE_SHOT_EVENT_DISCARD) return true;
    if (event.type == COFFEE_SHOT_EVENT_TERMINAL) {
        return !event.scale_metrics.has_scale_tail_reason ||
            event.scale_metrics.scale_tail_reason !=
                COFFEE_SHOT_SCALE_TAIL_OPEN;
    }
    return event.type == COFFEE_SHOT_EVENT_SCALE_UPDATE &&
        event.scale_metrics.has_scale_tail_reason &&
        event.scale_metrics.has_scale_tail_end &&
        event.scale_metrics.scale_tail_reason != COFFEE_SHOT_SCALE_TAIL_OPEN;
}

bool shot_loss_matches_event(const coffee_shot_loss_t &loss,
                             const coffee_shot_event_t &event) {
    return strcmp(loss.start.id, event.start.id) == 0 ||
        (loss.has_secondary &&
         strcmp(loss.secondary_start.id, event.start.id) == 0);
}

__attribute__((noinline))
bool process_shot_loss_snapshot(const coffee_shot_loss_t &loss) {
    int rc = coffee_shot_store_apply_loss(&s_shot_store, &loss);
    if ((rc == SQLITE_OK || rc == COFFEE_SHOT_STORE_ADMISSION_DROPPED) &&
        loss.has_secondary) {
        coffee_shot_loss_t secondary = {};
        secondary.start = loss.secondary_start;
        secondary.failed_sequence = loss.secondary_failed_sequence;
        secondary.failed_at_us = loss.secondary_failed_at_us;
        secondary.quality_flags = loss.secondary_quality_flags;
        secondary.minimum_duration_observed =
            loss.secondary_minimum_duration_observed;
        secondary.generation = loss.generation;
        const int secondary_rc = coffee_shot_store_apply_loss(
            &s_shot_store, &secondary);
        if (secondary_rc != COFFEE_SHOT_STORE_ADMISSION_DROPPED)
            rc = secondary_rc;
    }
    if (rc == SQLITE_OK || rc == COFFEE_SHOT_STORE_ADMISSION_DROPPED)
        return acknowledge_shot_loss(loss.generation, loss.revision);
    if (!s_shot_store.ready) {
        s_shot_store_ready = false;
        set_shot_store_health(2, s_shot_store.error[0] == '\0' ?
            "SQLite loss recovery failed" : s_shot_store.error);
        s_shot_store_retry_at_us = now_us() + 5000000ULL;
    } else {
        set_shot_store_health(2, s_shot_store.error[0] == '\0' ?
            "shot loss discard failed" : s_shot_store.error);
    }
    return false;
}

void shot_store_failed(const coffee_shot_event_t &event, int result) {
    int extended_result = result;
    if (s_shot_store.connection != nullptr) {
        const int connection_result =
            sqlite3_extended_errcode(static_cast<sqlite3 *>(
                s_shot_store.connection));
        if (connection_result != SQLITE_OK) extended_result = connection_result;
    }
    record_first_shot_store_failure(result, extended_result);
    latch_shot_loss(&event, COFFEE_SHOT_QUALITY_STORAGE_LOSS, false);
    if (!s_shot_store.ready) {
        s_shot_store_ready = false;
        const char *error = s_shot_store.error[0] == '\0' ?
            "SQLite transaction failed" : s_shot_store.error;
        set_shot_store_health(2, error);
        s_shot_store_retry_at_us = now_us() + 5000000ULL;
    } else if (result != SQLITE_OK) {
        set_shot_store_health(2, s_shot_store.error[0] == '\0' ?
            "shot event transaction failed" : s_shot_store.error);
    }
}