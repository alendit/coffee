

void shot_history_revision_advance() {
    portENTER_CRITICAL(&s_lock);
    ++s_status.shot_history_revision;
    if (s_status.shot_history_revision == 0)
        ++s_status.shot_history_revision;
    s_snapshot.shot_history_revision = s_status.shot_history_revision;
    portEXIT_CRITICAL(&s_lock);
    coffee_data_plane_control_owner_wake_ui();
}

__attribute__((noinline))
bool process_shot_store_event(ShotStorage &storage, coffee_shot_event_t &event) {
    if (!storage.db.ready) return false;
    coffee_shot_loss_t loss = {};
    const bool has_loss = shot_loss_snapshot(&loss);
    if (has_loss && shot_store_event_closes_history(event) &&
        shot_loss_matches_event(loss, event)) {
        const bool stored = process_shot_loss_snapshot(storage, loss);
        if (stored) shot_history_revision_advance();
        return stored;
    }
    int rc = coffee_shot_store_apply_event(&storage.db, &event);
    if (rc == COFFEE_SHOT_STORE_ADMISSION_DROPPED) {
        portENTER_CRITICAL(&s_lock);
        if (s_shot_admission_dropped != UINT32_MAX)
            ++s_shot_admission_dropped;
        s_status.shot_admission_dropped = s_shot_admission_dropped;
        portEXIT_CRITICAL(&s_lock);
        return true;
    }
    if (rc != SQLITE_OK) {
        shot_store_failed(storage, event, rc);
        return false;
    }
    const bool completed_history = shot_store_event_closes_history(event) &&
        (event.type == COFFEE_SHOT_EVENT_TERMINAL ||
         event.type == COFFEE_SHOT_EVENT_SCALE_UPDATE) &&
        (event.terminal_status == COFFEE_SHOT_COMPLETE ||
         event.terminal_status == COFFEE_SHOT_INCOMPLETE);
    if (completed_history) shot_history_revision_advance();
    if (event.type == COFFEE_SHOT_EVENT_THERMAL &&
        event.thermal.phase == COFFEE_SHOT_THERMAL_CLOSE) {
        auto &fit = storage.query.temperature_fit;
        fit.start = event.start;
        fit.close_reason = event.thermal.close_reason;
        fit.next_index = 0;
        storage.fit_pending = true;
    }
    return true;
}

__attribute__((noinline))
bool process_shot_loss_latch(ShotStorage &storage) {
    if (!storage.db.ready ||
        s_shot_event_queue == nullptr ||
        uxQueueMessagesWaiting(s_shot_event_queue) != 0) return false;
    coffee_shot_loss_t loss = {};
    if (!shot_loss_snapshot(&loss)) return false;
    return process_shot_loss_snapshot(storage, loss);
}
