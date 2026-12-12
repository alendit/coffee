bool CoffeeShotRecorder::thermal_cup_onset(uint64_t *at_us) const {
    if (!thermal_trace_active_ || !cup_.scale_metrics_.has_cup_onset ||
        cup_.scale_metrics_.cup_onset_us == 0) return false;
    if (at_us != nullptr) *at_us = cup_.scale_metrics_.cup_onset_us;
    return true;
}

__attribute__((noinline))
bool CoffeeShotRecorder::emit_thermal(
    const coffee_shot_start_t &start, uint64_t at_us,
    coffee_shot_thermal_sample_t sample) {
    if (emit_ == nullptr || start.id[0] == '\0' || at_us == 0 ||
        at_us > kMaximumSqliteTime) {
        if (thermal_lost_ != UINT32_MAX) ++thermal_lost_;
        return false;
    }
    sample.lost_before = thermal_lost_;
    coffee_shot_event_t &event = thermal_event_scratch_;
    memset(&event, 0, sizeof(event));
    event.type = COFFEE_SHOT_EVENT_THERMAL;
    event.sequence = thermal_trace_index_;
    event.event_at_us = at_us;
    event.start = start;
    event.thermal = sample;
    uint32_t ignored_generation = 0;
    if (!emit_(emit_context_, &event, &ignored_generation)) {
        if (thermal_lost_ != UINT32_MAX) ++thermal_lost_;
        return false;
    }
    ++thermal_trace_index_;
    thermal_lost_ = 0;
    return true;
}

void CoffeeShotRecorder::emit_thermal_pre_context(uint64_t at_us) {
    if (!owner_managed_ || at_us == 0) return;
    if (thermal_start_.id[0] == '\0') thermal_start_ = cup_.current_start_;
    thermal_trace_index_ = 0;
    thermal_lost_ = 0;
    thermal_trace_active_ = 1;
    thermal_recovery_active_ = 0;
    thermal_recovery_deadline_us_ = 0;
    const uint64_t request_us = thermal_start_.requested_monotonic_us != 0 ?
        thermal_start_.requested_monotonic_us : at_us;
    const uint64_t oldest_us = request_us > 30000000ULL ?
        request_us - 30000000ULL : 0;
    for (uint8_t i = 0; i < thermal_pre_context_count_; ++i) {
        const uint8_t slot = static_cast<uint8_t>(
            (thermal_pre_context_head_ + i) %
                COFFEE_SHOT_THERMAL_PRE_CONTEXT_CAPACITY);
        coffee_shot_thermal_observation_t observation =
            thermal_pre_context_[slot];
        if (observation.at_us < oldest_us || observation.at_us >= at_us) continue;
        coffee_shot_thermal_sample_t sample = observation.sample;
        sample.phase = observation.at_us < request_us ?
            COFFEE_SHOT_THERMAL_PRE_CONTEXT : COFFEE_SHOT_THERMAL_LOADING;
        (void)emit_thermal(thermal_start_, observation.at_us, sample);
    }
    thermal_context_emitted_ = 1;
}

void CoffeeShotRecorder::close_thermal(uint64_t at_us, uint8_t reason) {
    if ((!thermal_trace_active_ && !thermal_recovery_active_) ||
        reason == COFFEE_SHOT_THERMAL_CLOSE_NONE || at_us == 0) return;
    const uint8_t slot = thermal_close_next_;
    PendingThermalClose &pending = thermal_closes_[slot];
    if (pending.valid) {
        // Preserve the older close marker. Optional trace pressure is counted
        // and the next observation retries it; command handling never waits.
        if (thermal_lost_ != UINT32_MAX) ++thermal_lost_;
        thermal_trace_active_ = 0;
        thermal_recovery_active_ = 0;
        thermal_recovery_deadline_us_ = 0;
        return;
    }
    memset(&pending, 0, sizeof(pending));
    pending.start = thermal_start_;
    pending.trace_index = thermal_trace_index_;
    pending.at_us = at_us;
    pending.sample.lost_before = thermal_lost_;
    pending.sample.phase = COFFEE_SHOT_THERMAL_CLOSE;
    pending.sample.close_reason = reason;
    pending.valid = 1;
    thermal_close_next_ = static_cast<uint8_t>((slot + 1U) %
        (sizeof(thermal_closes_) / sizeof(thermal_closes_[0])));
    thermal_trace_active_ = 0;
    thermal_recovery_active_ = 0;
    thermal_recovery_deadline_us_ = 0;
}

__attribute__((noinline))
void CoffeeShotRecorder::flush_thermal_closes() {
    if (emit_ == nullptr) return;
    for (PendingThermalClose &pending : thermal_closes_) {
        if (!pending.valid) continue;
        coffee_shot_event_t &event = thermal_event_scratch_;
        memset(&event, 0, sizeof(event));
        event.type = COFFEE_SHOT_EVENT_THERMAL;
        event.sequence = pending.trace_index;
        event.event_at_us = pending.at_us;
        event.start = pending.start;
        event.thermal = pending.sample;
        uint32_t ignored_generation = 0;
        if (!emit_(emit_context_, &event, &ignored_generation)) {
            if (pending.sample.lost_before != UINT32_MAX)
                ++pending.sample.lost_before;
            continue;
        }
        memset(&pending, 0, sizeof(pending));
    }
}

void CoffeeShotRecorder::thermal_observation(
    const coffee_shot_thermal_observation_t &observation) {
    if (observation.at_us == 0 || observation.at_us > kMaximumSqliteTime)
        return;
    flush_thermal_closes();
    if (!thermal_request_context_frozen_) {
        const uint8_t append_at = static_cast<uint8_t>(
            (thermal_pre_context_head_ + thermal_pre_context_count_) %
                COFFEE_SHOT_THERMAL_PRE_CONTEXT_CAPACITY);
        if (thermal_pre_context_count_ < COFFEE_SHOT_THERMAL_PRE_CONTEXT_CAPACITY) {
            thermal_pre_context_[append_at] = observation;
            ++thermal_pre_context_count_;
        } else {
            thermal_pre_context_[thermal_pre_context_head_] = observation;
            thermal_pre_context_head_ = static_cast<uint8_t>(
                (thermal_pre_context_head_ + 1U) %
                    COFFEE_SHOT_THERMAL_PRE_CONTEXT_CAPACITY);
        }
    }
    if (thermal_trace_active_ && cup_.active_) {
        coffee_shot_thermal_sample_t sample = observation.sample;
        sample.phase = COFFEE_SHOT_THERMAL_EXTRACTION;
        (void)emit_thermal(cup_.current_start_, observation.at_us, sample);
    } else if (thermal_loading_active_) {
        coffee_shot_thermal_sample_t sample = observation.sample;
        sample.phase = COFFEE_SHOT_THERMAL_LOADING;
        (void)emit_thermal(thermal_start_, observation.at_us, sample);
    } else if (thermal_recovery_active_) {
        if (thermal_recovery_deadline_us_ != 0 &&
            observation.at_us > thermal_recovery_deadline_us_) {
            close_thermal(observation.at_us,
                COFFEE_SHOT_THERMAL_CLOSE_RECOVERY_COMPLETE);
            flush_thermal_closes();
            return;
        }
        coffee_shot_thermal_sample_t sample = observation.sample;
        sample.phase = COFFEE_SHOT_THERMAL_RECOVERY;
        (void)emit_thermal(thermal_start_, observation.at_us, sample);
    }
}
