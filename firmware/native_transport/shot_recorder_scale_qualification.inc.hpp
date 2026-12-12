void CoffeeShotRecorder::emit_scale_update(uint64_t at_us) {
    if (blocked_ || current_persistence_frozen_ ||
        (!cup_.active_ && !cup_.tail_active_ &&
        cup_.tail_reason_ == COFFEE_SHOT_SCALE_TAIL_NONE) || at_us == 0) return;
    coffee_shot_event_t event = {};
    event.type = COFFEE_SHOT_EVENT_SCALE_UPDATE;
    event.sequence = current_sequence_ + 1;
    event.event_at_us = at_us;
    event.start = cup_.current_start_;
    event.terminal_status = current_terminal_status_;
    event.quality_flags = current_quality_flags_;
    event.scale_quality_flags = cup_.scale_quality_flags_;
    event.scale_metrics = metrics_.scale_metrics_snapshot(cup_.tail_reason_, cup_.tail_active_ ||
        cup_.tail_reason_ != COFFEE_SHOT_SCALE_TAIL_NONE);
    (void)deliver(&event, &current_sequence_);
}

void CoffeeShotRecorder::close_scale_tail(uint64_t at_us, uint8_t reason,
                                          bool stable) {
    if (!cup_.tail_active_ || at_us == 0) return;
    metrics_.close_tail(at_us, reason, stable);
    RecentSpan *current_span = nullptr;
    for (size_t i = 0; i < COFFEE_SHOT_RECENT_SPANS; ++i) {
        if (recent_[i].valid &&
            strcmp(recent_[i].start.id, cup_.current_start_.id) == 0) {
            current_span = &recent_[i];
            if (current_span->last_sequence > current_sequence_)
                current_sequence_ = current_span->last_sequence;
            recent_[i].end_us = at_us;
            recent_[i].machine_end_us = cup_.machine_end_us_;
            recent_[i].tail_reason = reason;
            snapshot_cup(current_span);
        }
    }
    emit_scale_update(at_us);
    current_persistence_frozen_ = 1;
    if (current_span != nullptr) {
        current_span->last_sequence = current_sequence_;
        current_span->persistence_frozen = 1;
    }
    if (!cup_.active_) capture_completed_summary(at_us);
}
