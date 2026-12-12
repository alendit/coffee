bool CoffeeShotRecorder::emit_current_quality(uint64_t at_us,
                                               uint32_t quality_flags) {
    if (!cup_.active_ || blocked_) return false;
    current_quality_flags_ |= quality_flags;
    coffee_shot_event_t event = {};
    event.type = COFFEE_SHOT_EVENT_QUALITY;
    event.sequence = current_sequence_ + 1;
    event.event_at_us = at_us;
    event.start = cup_.current_start_;
    event.quality_flags = quality_flags;
    return deliver(&event, &current_sequence_);
}

bool CoffeeShotRecorder::emit_span_quality(RecentSpan *span, uint64_t at_us,
                                             uint32_t quality_flags) {
    if (span == nullptr || !span->valid || span->persistence_frozen ||
        blocked_) return false;
    coffee_shot_event_t event = {};
    event.type = COFFEE_SHOT_EVENT_QUALITY;
    event.sequence = span->last_sequence + 1;
    event.event_at_us = at_us;
    event.start = span->start;
    event.quality_flags = quality_flags;
    if (!deliver(&event, &span->last_sequence)) return false;
    span->status = COFFEE_SHOT_INCOMPLETE;
    return true;
}

void CoffeeShotRecorder::remember_current(uint64_t end_us, uint8_t status) {
    RecentSpan *span = &recent_[recent_next_];
    span->start = cup_.current_start_;
    span->end_us = end_us;
    span->last_sequence = current_sequence_;
    span->status = status;
    span->valid = 1;
    span->persistence_frozen = current_persistence_frozen_;
    span->scale_device_known = cup_.scale_device_known_;
    span->scale_address_type = cup_.scale_address_type_;
    memcpy(span->scale_address, cup_.scale_address_, sizeof(span->scale_address));
    span->scale_eligible = cup_.current_scale_eligible_;
    span->scale_device_changed = cup_.scale_device_changed_;
    span->scale_generation_known = cup_.scale_generation_known_;
    span->scale_generation = cup_.scale_generation_;
    span->previous_scale_generation = cup_.previous_scale_generation_;
    span->scale_device_change_us = cup_.scale_device_change_us_;
    span->scale_generation_change_us = cup_.scale_generation_change_us_;
    span->machine_end_us = cup_.machine_end_us_;
    span->tail_reason = cup_.tail_reason_;
    snapshot_cup(span);
    recent_next_ = static_cast<uint8_t>((recent_next_ + 1) %
                                        COFFEE_SHOT_RECENT_SPANS);
}

void CoffeeShotRecorder::snapshot_cup(RecentSpan *span) const {
    span->scale_quality_flags = cup_.scale_quality_flags_;
    span->scale_metrics = metrics_.scale_metrics_snapshot(cup_.tail_reason_, true);
    span->scale_onset_prefix_valid = cup_.scale_onset_prefix_valid_;
    span->scale_onset_confirmed = cup_.scale_onset_confirmed_;
    span->scale_complete = cup_.scale_complete_;
    span->scale_baseline_valid = cup_.scale_baseline_valid_;
    span->onset_candidate_count = cup_.onset_candidate_count_;
    span->onset_candidate_start_us = cup_.onset_candidate_start_us_;
    span->onset_candidate_last_us = cup_.onset_candidate_last_us_;
    span->scale_last_sample_us = cup_.scale_last_sample_us_;
    span->scale_last_filtered_weight_cg = cup_.scale_last_filtered_weight_cg_;
}

void CoffeeShotRecorder::reset_interval(uint64_t next_start_us) {
    cycle_count_ = 0;
    temperature_observations_ = 0;
    signed_temperature_sum_milli_c_ = 0;
    signed_display_offset_sum_milli_c_ = 0;
    sample_interval_start_us_ = next_start_us;
}

void CoffeeShotRecorder::reset_output_parser() {
    output_length_ = 0;
    memset(output_bytes_, 0, sizeof(output_bytes_));
    memset(output_times_, 0, sizeof(output_times_));
}

bool CoffeeShotRecorder::insert_pending(
    const PendingObservation &observation) {
    if (pending_count_ >= COFFEE_SHOT_PENDING_OBSERVATIONS) return false;
    uint8_t position = pending_count_;
    while (position > 0 && pending_[position - 1].at_us > observation.at_us) {
        pending_[position] = pending_[position - 1];
        --position;
    }
    pending_[position] = observation;
    ++pending_count_;
    return true;
}

bool CoffeeShotRecorder::collect_pending(uint64_t interval_start_us,
                                         uint64_t interval_end_us,
                                         bool first_interval,
                                         uint32_t *heater_count,
                                         uint32_t *heater_on,
                                         bool *heat_invalid,
                                         uint32_t *quality_flags) {
    uint8_t consumed = 0;
    bool valid = true;
    while (consumed < pending_count_ &&
           pending_[consumed].at_us <= interval_end_us) {
        const PendingObservation &observation = pending_[consumed];
        const bool inside = first_interval ?
            observation.at_us >= interval_start_us :
            observation.at_us > interval_start_us;
        if (!inside) {
            *heat_invalid = true;
            *quality_flags |= COFFEE_SHOT_QUALITY_HEAT_LOSS |
                              COFFEE_SHOT_QUALITY_LATE_OBSERVATION;
            valid = false;
        } else if (observation.invalid) {
            *heat_invalid = true;
            *quality_flags |= observation.quality_flags |
                              COFFEE_SHOT_QUALITY_HEAT_LOSS;
            valid = false;
        } else {
            ++*heater_count;
            if (observation.heater_on) ++*heater_on;
        }
        ++consumed;
    }
    if (consumed != 0) {
        memmove(pending_, pending_ + consumed,
                (pending_count_ - consumed) * sizeof(pending_[0]));
        pending_count_ = static_cast<uint8_t>(pending_count_ - consumed);
    }
    return valid;
}

CoffeeShotRecorder::RecentSpan *CoffeeShotRecorder::find_recent(uint64_t at_us) {
    RecentSpan *best = nullptr;
    for (size_t i = 0; i < COFFEE_SHOT_RECENT_SPANS; ++i) {
        RecentSpan *candidate = &recent_[i];
        if (!candidate->valid || at_us < candidate->start.start_monotonic_us ||
            at_us > candidate->end_us) continue;
        if (best == nullptr || candidate->start.start_monotonic_us >
                               best->start.start_monotonic_us) best = candidate;
    }
    return best;
}

void CoffeeShotRecorder::route_late_quality(uint64_t at_us,
                                             uint32_t quality_flags) {
    if (cup_.active_ && at_us >= cup_.current_start_.start_monotonic_us) {
        emit_current_quality(at_us, quality_flags |
            COFFEE_SHOT_QUALITY_LATE_OBSERVATION);
        return;
    }
    RecentSpan *span = find_recent(at_us);
    if (span != nullptr) emit_span_quality(span, at_us, quality_flags |
        COFFEE_SHOT_QUALITY_LATE_OBSERVATION);
}

void CoffeeShotRecorder::report_all_heat_unknown(uint64_t at_us,
                                                  uint32_t quality_flags) {
    const uint32_t flags = quality_flags | COFFEE_SHOT_QUALITY_HEAT_LOSS |
                           COFFEE_SHOT_QUALITY_HEAT_UNKNOWN_ALL;
    pending_count_ = 0;
    pending_scale_count_ = 0;
    pending_scale_unreported_ = 0;
    if (cup_.active_) {
        all_heat_unknown_ = 1;
        emit_current_quality(at_us, flags);
        return;
    }
    RecentSpan *newest = nullptr;
    for (size_t i = 0; i < COFFEE_SHOT_RECENT_SPANS; ++i) {
        RecentSpan *candidate = &recent_[i];
        if (candidate->valid && (newest == nullptr ||
            candidate->start.start_monotonic_us >
            newest->start.start_monotonic_us)) newest = candidate;
    }
    if (newest != nullptr) emit_span_quality(newest,
        at_us == 0 ? newest->end_us : at_us, flags);
}

void CoffeeShotRecorder::output_failure(uint64_t at_us,
                                        uint32_t quality_flags) {
    if (blocked_) return;
    if (at_us == 0 || at_us > kMaximumSqliteTime) {
        report_all_heat_unknown(latest_cycle_us_, quality_flags);
        return;
    }
    if (cup_.active_ && at_us >= cup_.current_start_.start_monotonic_us) {
        const uint32_t flags = quality_flags | COFFEE_SHOT_QUALITY_HEAT_LOSS;
        if (at_us <= last_closed_end_us_ ||
            (at_us < sample_interval_start_us_ && at_us > last_closed_end_us_)) {
            route_late_quality(at_us, flags);
            return;
        }
        PendingObservation observation = {};
        observation.at_us = at_us;
        observation.quality_flags = flags;
        observation.invalid = 1;
        if (!insert_pending(observation)) {
            report_all_heat_unknown(latest_cycle_us_, flags);
            return;
        }
        emit_current_quality(at_us, flags);
        return;
    }
    RecentSpan *span = find_recent(at_us);
    if (span != nullptr) emit_span_quality(span, at_us,
        quality_flags | COFFEE_SHOT_QUALITY_HEAT_LOSS |
        COFFEE_SHOT_QUALITY_LATE_OBSERVATION);
}

void CoffeeShotRecorder::transport_gap(uint64_t at_us,
                                       uint32_t quality_flags) {
    reset_output_parser();
    if (blocked_) return;
    if (!cup_.active_) return;  // A stopped shot's scale tail has its own input.
    const uint64_t close_at_us = at_us < latest_cycle_us_ ?
        latest_cycle_us_ : at_us;
    flush_pending_scale(close_at_us);
    const uint32_t flags = quality_flags | COFFEE_SHOT_QUALITY_TELEMETRY_GAP;
    if ((flags & COFFEE_SHOT_QUALITY_HEAT_UNKNOWN_ALL) != 0)
        report_all_heat_unknown(close_at_us, flags);
    else if (!emit_current_quality(close_at_us, flags)) return;
    if (!cup_.active_ || blocked_) return;
    pending_count_ = 0;
    reset_interval(close_at_us);
    latest_cycle_us_ = close_at_us;
    // Stock shots rely on machine edges. A native shot has an explicit
    // terminal event, even when its machine history is incomplete.
    if (!owner_managed_) finish_shot(close_at_us, COFFEE_SHOT_INTERRUPTED);
}

void CoffeeShotRecorder::stale_machine(uint64_t at_us) {
    if (!cup_.active_ || blocked_) return;
    transport_gap(at_us, COFFEE_SHOT_QUALITY_STALE_MACHINE);
}

bool CoffeeShotRecorder::discard_current(uint64_t at_us,
                                         uint64_t expected_start_us,
                                         char *discarded_shot_id,
                                         size_t discarded_shot_id_capacity) {
    const bool current_start_valid = cup_.current_start_.id[0] != '\0' &&
        cup_.current_start_.start_monotonic_us != 0 &&
        expected_start_us != 0 &&
        cup_.current_start_.start_monotonic_us == expected_start_us;
    if (!current_start_valid) return false;
    const bool active_current = cup_.active_ || cup_.tail_active_;
    const bool completed_current = expected_start_us != 0 &&
        completed_summary_.available &&
        strcmp(completed_summary_.shot_id, cup_.current_start_.id) == 0;
    if (!active_current && !completed_current) return false;

    if (discarded_shot_id != nullptr && discarded_shot_id_capacity != 0)
        coffee_text_copy(discarded_shot_id, discarded_shot_id_capacity,
            cup_.current_start_.id);

    coffee_shot_event_t discard = {};
    discard.type = COFFEE_SHOT_EVENT_DISCARD;
    discard.sequence = current_sequence_ + 1;
    discard.event_at_us = at_us < cup_.current_start_.start_monotonic_us ?
        cup_.current_start_.start_monotonic_us : at_us;
    discard.start = cup_.current_start_;
    uint32_t ignored_loss_generation = 0;
    if (emit_ != nullptr)
        (void)emit_(emit_context_, &discard, &ignored_loss_generation);

    for (size_t i = 0; i < COFFEE_SHOT_RECENT_SPANS; ++i) {
        if (recent_[i].valid &&
            strcmp(recent_[i].start.id, cup_.current_start_.id) == 0)
            memset(&recent_[i], 0, sizeof(recent_[i]));
    }
    if (completed_current) memset(&completed_summary_, 0,
                                  sizeof(completed_summary_));

    current_terminal_status_ = 0;
    current_persistence_frozen_ = 1;
    current_sequence_ = 0;
    sample_interval_start_us_ = at_us;
    last_closed_end_us_ = 0;
    latest_cycle_us_ = at_us;
    signed_temperature_sum_milli_c_ = 0;
    signed_display_offset_sum_milli_c_ = 0;
    cycle_count_ = 0;
    temperature_observations_ = 0;
    sample_index_ = 0;
    machine_state_known_ = 1;
    machine_brew_running_ = 0;
    last_machine_event_us_ = at_us;
    all_heat_unknown_ = 0;
    current_quality_flags_ = 0;
    pending_count_ = 0;
    pending_scale_count_ = 0;
    pending_scale_unreported_ = 0;
    pending_scale_drop_first_us_ = 0;
    pending_scale_drop_last_us_ = 0;
    reset_output_parser();
    metrics_.reset();
    return true;
}
