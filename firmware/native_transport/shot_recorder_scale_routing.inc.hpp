void CoffeeShotRecorder::capture_completed_summary(uint64_t at_us) {
    if (cup_.current_start_.id[0] == '\0') return;
    memset(&completed_summary_, 0, sizeof(completed_summary_));
    ++completed_sequence_;
    if (completed_sequence_ == 0) ++completed_sequence_;
    completed_summary_.available = 1;
    completed_summary_.terminal_status = current_terminal_status_;
    memcpy(completed_summary_.stop_reason, current_stop_reason_, sizeof(current_stop_reason_));
    completed_summary_.scale_tail_reason = cup_.tail_reason_;
    completed_summary_.has_final_yield = cup_.scale_metrics_.has_final_yield;
    completed_summary_.sequence = completed_sequence_;
    completed_summary_.quality_flags = current_quality_flags_;
    completed_summary_.scale_quality_flags = cup_.scale_quality_flags_;
    completed_summary_.scale_generation = cup_.scale_generation_;
    completed_summary_.scale_address_type = cup_.scale_address_type_;
    memcpy(completed_summary_.scale_address, cup_.scale_address_,
           sizeof(completed_summary_.scale_address));
    completed_summary_.machine_end_us = cup_.machine_end_us_;
    completed_summary_.tail_end_us = cup_.scale_metrics_.has_scale_tail_end ?
        cup_.scale_metrics_.scale_tail_end_us : at_us;
    completed_summary_.final_yield_cg = cup_.scale_metrics_.has_final_yield ?
        cup_.scale_metrics_.final_yield_cg : 0;
    coffee_text_copy(completed_summary_.shot_id, sizeof(completed_summary_.shot_id),
        cup_.current_start_.id);
    completed_summary_.recipe_identity_hash =
        cup_.current_recipe_identity_hash_;
    completed_summary_.recipe_revision = cup_.current_start_.recipe_revision;
    completed_summary_.preinfusion = cup_.current_preinfusion_;
    completed_summary_.review = review_stats_;
}

void CoffeeShotRecorder::add_history(coffee_shot_live_summary_t *summary) const {
    summary->completed = completed_summary_;
    if (summary->phase != COFFEE_SHOT_LIVE_IDLE) summary->review = review_stats_;
}

void CoffeeShotRecorder::live_summary(coffee_shot_live_summary_t *summary) const {
    if (summary == nullptr) return;
    metrics_.live_summary(summary);
    add_history(summary);
}

void CoffeeShotRecorder::stop_input_scale_sample(
    coffee_shot_stop_scale_sample_t *sample) const {
    metrics_.stop_input_scale_sample(sample);
}

void CoffeeShotRecorder::uart_run_boundary(uint64_t at_us) {
    owner_managed_ = 0;
    native_request_pending_ = 0;
    if (cup_.active_ || cup_.tail_active_) {
        transport_gap(at_us, COFFEE_SHOT_QUALITY_TELEMETRY_GAP |
            COFFEE_SHOT_QUALITY_HEAT_LOSS |
            COFFEE_SHOT_QUALITY_HEAT_UNKNOWN_ALL);
    } else {
        reset_output_parser();
    }
    current_persistence_frozen_ = 1;
    machine_state_known_ = 0;
    machine_brew_running_ = 0;
    last_machine_event_us_ = 0;
    metrics_.reset();
}

bool CoffeeShotRecorder::emit_scale_event(
    const coffee_shot_start_t &start, uint64_t *sequence,
    const coffee_shot_scale_event_t &scale_event) {
    if (sequence == nullptr || scale_event.received_us == 0 ||
        scale_event.received_us > kMaximumSqliteTime) return false;
    coffee_shot_event_t event = {};
    event.type = COFFEE_SHOT_EVENT_SCALE;
    event.sequence = *sequence + 1;
    event.event_at_us = scale_event.received_us;
    event.start = start;
    event.scale = scale_event;
    if (event.scale.kind == COFFEE_SHOT_SCALE_QUALITY &&
        event.scale.quality_flags == 0) {
        event.scale.quality_flags = scale_quality_flags(event.scale.reason);
    }
    return deliver(&event, sequence);
}

bool CoffeeShotRecorder::emit_pressure_event(
    const coffee_shot_start_t &start, uint64_t *sequence,
    const coffee_pressure_event_t &pressure) {
    if (sequence == nullptr || pressure.received_us == 0 ||
        pressure.received_us > kMaximumSqliteTime ||
        (pressure.kind != COFFEE_PRESSURE_EVENT_SAMPLE &&
         pressure.kind != COFFEE_PRESSURE_EVENT_QUALITY)) return false;
    coffee_shot_event_t event = {};
    event.type = COFFEE_SHOT_EVENT_PRESSURE;
    event.sequence = *sequence + 1;
    event.event_at_us = pressure.received_us;
    event.start = start;
    event.pressure = pressure;
    return deliver(&event, sequence);
}

bool CoffeeShotRecorder::insert_pending_scale(
    const coffee_shot_scale_event_t &event) {
    if (pending_scale_count_ >= COFFEE_SHOT_PENDING_SCALE_EVENTS) {
        if (pending_scale_dropped_ != UINT32_MAX) ++pending_scale_dropped_;
        const uint32_t lost_count = event.kind == COFFEE_SHOT_SCALE_QUALITY &&
            event.loss_first_us != 0 && event.count != 0 ? event.count : 1;
        if (UINT32_MAX - pending_scale_unreported_ < lost_count)
            pending_scale_unreported_ = UINT32_MAX;
        else
            pending_scale_unreported_ += lost_count;
        const uint64_t first_us = event.loss_first_us != 0 ?
            event.loss_first_us : event.received_us;
        const uint64_t last_us = event.loss_last_us >= first_us ?
            event.loss_last_us : first_us;
        if (pending_scale_drop_first_us_ == 0 ||
            first_us < pending_scale_drop_first_us_)
            pending_scale_drop_first_us_ = first_us;
        if (last_us > pending_scale_drop_last_us_)
            pending_scale_drop_last_us_ = last_us;
        return false;
    }
    uint8_t position = pending_scale_count_;
    while (position > 0 &&
           pending_scale_[position - 1].event.received_us > event.received_us) {
        pending_scale_[position] = pending_scale_[position - 1];
        --position;
    }
    pending_scale_[position].event = event;
    ++pending_scale_count_;
    if (pending_scale_count_ > pending_scale_high_water_)
        pending_scale_high_water_ = pending_scale_count_;
    return true;
}

void CoffeeShotRecorder::record_scale_device_change(
    const coffee_shot_scale_event_t &event,
    const coffee_shot_start_t &start, uint64_t *sequence) {
    coffee_shot_scale_event_t quality = event;
    quality.kind = COFFEE_SHOT_SCALE_QUALITY;
    quality.reason = COFFEE_SHOT_SCALE_REASON_DEVICE_SELECTION;
    quality.quality_flags = COFFEE_SHOT_SCALE_QUALITY_DEVICE_SELECTION;
    if (quality.count == 0) quality.count = 1;
    (void)emit_scale_event(start, sequence, quality);
}

void CoffeeShotRecorder::route_scale_event(
    const coffee_shot_scale_event_t &event) {
    const bool loss_range = event.kind == COFFEE_SHOT_SCALE_QUALITY &&
        event.loss_first_us != 0 && event.loss_last_us >= event.loss_first_us &&
        (event.reason == COFFEE_SHOT_SCALE_REASON_HANDOFF_LOSS ||
         event.reason == COFFEE_SHOT_SCALE_REASON_CALLBACK_LOSS ||
         event.reason == COFFEE_SHOT_SCALE_REASON_INGRESS_LOSS);
    if (loss_range) {
        route_scale_loss_range(event);
        return;
    }

    if (cup_.active_ && event.received_us < cup_.current_start_.start_monotonic_us) {
        RecentSpan *previous = find_recent(event.received_us);
        if (previous != nullptr) {
            route_recent_scale_event(previous, event);
            return;
        }
        uint64_t oldest_recent_start = UINT64_MAX;
        for (size_t i = 0; i < COFFEE_SHOT_RECENT_SPANS; ++i) {
            if (recent_[i].valid && recent_[i].start.start_monotonic_us <
                    oldest_recent_start)
                oldest_recent_start = recent_[i].start.start_monotonic_us;
        }
        if (oldest_recent_start != UINT64_MAX &&
            event.received_us < oldest_recent_start) return;
    } else if (!cup_.active_ && (!cup_.tail_active_ || event.received_us < cup_.machine_end_us_)) {
        RecentSpan *span = find_recent(event.received_us);
        if (span != nullptr) {
            route_recent_scale_event(span, event);
            return;
        }
    }

    BrewCupMetrics::Update update{};
    metrics_.observe(event, update);
    // Persist only after the cup owner has consumed the input. No delivery
    // outcome can suppress a sample, a tare or an epoch change.
    auto quality = [&](uint8_t reason) {
        coffee_shot_scale_event_t gap = event;
        gap.kind = COFFEE_SHOT_SCALE_QUALITY;
        gap.reason = reason;
        gap.quality_flags = scale_quality_flags(reason);
        gap.count = 1;
        (void)emit_scale_event(cup_.current_start_, &current_sequence_, gap);
    };
    if (update.device_changed)
        record_scale_device_change(event, cup_.current_start_, &current_sequence_);
    if (update.generation_changed) quality(COFFEE_SHOT_SCALE_REASON_GENERATION_CHANGE);
    if (update.record) (void)emit_scale_event(cup_.current_start_, &current_sequence_, event);
    if (update.sample_quality) quality(update.sample_quality);
    if (update.metrics_us) emit_scale_update(update.metrics_us);
    if (update.tail_reason == COFFEE_SHOT_SCALE_TAIL_STABLE)
        close_scale_tail(event.received_us, update.tail_reason, true);
    else if (update.tail_reason == COFFEE_SHOT_SCALE_TAIL_TIMEOUT)
        close_scale_tail(cup_.tail_deadline_us_, update.tail_reason, false);
}

void CoffeeShotRecorder::route_scale_loss_range(
    const coffee_shot_scale_event_t &event) {
    for (size_t i = 0; i < COFFEE_SHOT_RECENT_SPANS; ++i) {
        RecentSpan *span = &recent_[i];
        const bool current_open_tail = cup_.tail_active_ &&
            strcmp(span->start.id, cup_.current_start_.id) == 0 &&
            span->tail_reason == COFFEE_SHOT_SCALE_TAIL_OPEN;
        const uint64_t span_end_us = current_open_tail ? cup_.tail_deadline_us_ :
            span->end_us;
        if (!span->valid || event.loss_first_us > span_end_us ||
            event.loss_last_us < span->start.start_monotonic_us ||
            !span->scale_eligible) continue;
        coffee_shot_scale_event_t copy = event;
        copy.received_us = event.loss_first_us < span->start.start_monotonic_us ?
            span->start.start_monotonic_us : event.loss_first_us;
        if (current_open_tail) {
            metrics_.invalidate_scale_derivation(copy);
            if (emit_scale_event(cup_.current_start_, &current_sequence_, copy))
                emit_scale_update(copy.received_us);
            span->last_sequence = current_sequence_;
            snapshot_cup(span);
        } else {
            route_recent_scale_event(span, copy);
        }
    }
    if (cup_.active_ && cup_.current_scale_eligible_ &&
        event.loss_last_us >= cup_.current_start_.start_monotonic_us) {
        coffee_shot_scale_event_t copy = event;
        copy.received_us = event.loss_first_us < cup_.current_start_.start_monotonic_us ?
            cup_.current_start_.start_monotonic_us : event.loss_first_us;
        if (copy.received_us <= event.loss_last_us) {
            metrics_.invalidate_scale_derivation(event);
            (void)emit_scale_event(cup_.current_start_, &current_sequence_, copy);
            emit_scale_update(copy.received_us);
        }
    }
}

void CoffeeShotRecorder::route_recent_scale_event(
    RecentSpan *span, const coffee_shot_scale_event_t &event) {
    if (span == nullptr || !span->scale_eligible ||
        span->persistence_frozen) return;
    if (event.kind == COFFEE_SHOT_SCALE_SAMPLE && span->scale_device_changed &&
        event.received_us >= span->scale_device_change_us) return;
    const bool selection = event.kind == COFFEE_SHOT_SCALE_QUALITY &&
        event.reason == COFFEE_SHOT_SCALE_REASON_DEVICE_SELECTION;
    if (selection) {
        if (!span->scale_device_known ||
            !same_scale_device(span->scale_address_type, span->scale_address,
                               event.address_type, event.address)) {
            record_scale_device_change(event, span->start,
                                       &span->last_sequence);
            span->scale_device_changed = 1;
            span->scale_device_change_us = event.received_us;
            span->scale_baseline_valid = 0;
            span->scale_complete = 0;
            span->onset_candidate_count = 0;
            span->onset_candidate_start_us = 0;
            span->onset_candidate_last_us = 0;
            if (!span->scale_onset_confirmed)
                span->scale_onset_prefix_valid = 0;
            span->scale_metrics.has_final_yield = 0;
            span->scale_metrics.has_cup_duration = 0;
            span->scale_quality_flags |=
                COFFEE_SHOT_SCALE_QUALITY_DEVICE_SELECTION;
            emit_recent_scale_update(span, event.received_us);
        }
        return;
    }
    if (event.kind == COFFEE_SHOT_SCALE_SAMPLE && span->scale_device_known &&
        !same_scale_device(span->scale_address_type, span->scale_address,
                           event.address_type, event.address)) {
        coffee_shot_scale_event_t quality = event;
        quality.kind = COFFEE_SHOT_SCALE_QUALITY;
        quality.reason = COFFEE_SHOT_SCALE_REASON_DEVICE_SELECTION;
        quality.quality_flags = COFFEE_SHOT_SCALE_QUALITY_DEVICE_SELECTION;
        quality.count = 1;
        (void)emit_scale_event(span->start, &span->last_sequence, quality);
        return;
    }
    if (event.kind == COFFEE_SHOT_SCALE_SAMPLE && !span->scale_device_known) {
        span->scale_device_known = 1;
        span->scale_address_type = event.address_type;
        memcpy(span->scale_address, event.address, sizeof(span->scale_address));
    }
    if (emit_scale_event(span->start, &span->last_sequence, event)) {
        if (event.kind == COFFEE_SHOT_SCALE_SAMPLE)
            process_recent_scale_sample(span, event);
        else if (event.kind == COFFEE_SHOT_SCALE_QUALITY &&
                 (event.reason == COFFEE_SHOT_SCALE_REASON_MALFORMED ||
                  event.reason == COFFEE_SHOT_SCALE_REASON_STALE_GENERATION ||
                  event.reason == COFFEE_SHOT_SCALE_REASON_HANDOFF_LOSS ||
                  event.reason == COFFEE_SHOT_SCALE_REASON_CALLBACK_LOSS ||
                  event.reason == COFFEE_SHOT_SCALE_REASON_DISCONNECT ||
                  event.reason == COFFEE_SHOT_SCALE_REASON_HOST_FAILURE ||
                  event.reason == COFFEE_SHOT_SCALE_REASON_TARE_SUBMITTED ||
                  event.reason == COFFEE_SHOT_SCALE_REASON_TARE_UNKNOWN ||
                  event.reason == COFFEE_SHOT_SCALE_REASON_INGRESS_LOSS ||
                  event.reason == COFFEE_SHOT_SCALE_REASON_GENERATION_CHANGE ||
                  event.reason == COFFEE_SHOT_SCALE_REASON_DISCONTINUITY ||
                  event.reason == COFFEE_SHOT_SCALE_REASON_GAP)) {
            span->scale_complete = 0;
            span->onset_candidate_count = 0;
            if (!span->scale_onset_confirmed)
                span->scale_onset_prefix_valid = 0;
            span->scale_metrics.has_final_yield = 0;
            span->scale_metrics.has_cup_duration = 0;
            span->scale_quality_flags |= event.quality_flags != 0 ?
                event.quality_flags : scale_quality_flags(event.reason);
            if (event.reason == COFFEE_SHOT_SCALE_REASON_TARE_SUBMITTED ||
                event.reason == COFFEE_SHOT_SCALE_REASON_TARE_UNKNOWN) {
                span->scale_baseline_valid = 0;
            }
            emit_recent_scale_update(span, event.received_us);
        }
    }
}

void CoffeeShotRecorder::process_recent_scale_sample(
    RecentSpan *span, const coffee_shot_scale_event_t &event) {
    if (span == nullptr) return;
    if (span->scale_last_sample_us != 0) {
        if (event.received_us <= span->scale_last_sample_us ||
            event.received_us - span->scale_last_sample_us >
                kScaleContinuityMaximumGapUs) {
            span->scale_complete = 0;
            span->onset_candidate_count = 0;
            if (!span->scale_onset_confirmed)
                span->scale_onset_prefix_valid = 0;
            span->scale_metrics.has_final_yield = 0;
            span->scale_metrics.has_cup_duration = 0;
            span->scale_quality_flags |= COFFEE_SHOT_SCALE_QUALITY_GAP;
        } else if (span->scale_last_filtered_weight_cg -
                       event.filtered_weight_cg > kScaleDiscontinuityFallCg) {
            span->scale_complete = 0;
            span->onset_candidate_count = 0;
            if (!span->scale_onset_confirmed)
                span->scale_onset_prefix_valid = 0;
            span->scale_metrics.has_final_yield = 0;
            span->scale_metrics.has_cup_duration = 0;
            span->scale_quality_flags |=
                COFFEE_SHOT_SCALE_QUALITY_DISCONTINUITY;
        }
    }
    span->scale_last_sample_us = event.received_us;
    span->scale_last_filtered_weight_cg = event.filtered_weight_cg;
    if (span->scale_baseline_valid && span->scale_metrics.has_scale_baseline) {
        span->scale_metrics.has_last_weight_delta = 1;
        span->scale_metrics.last_weight_delta_cg = event.filtered_weight_cg -
            span->scale_metrics.scale_baseline_weight_cg;
    }
    if (!span->scale_onset_confirmed && span->scale_baseline_valid &&
        span->scale_onset_prefix_valid &&
        event.filtered_weight_cg - span->scale_metrics.scale_baseline_weight_cg >=
            kScaleOnsetThresholdCg) {
        if (span->onset_candidate_count == 0 ||
            event.received_us - span->onset_candidate_last_us >
                kScaleContinuityMaximumGapUs) {
            span->onset_candidate_count = 1;
            span->onset_candidate_start_us = event.received_us;
        } else if (span->onset_candidate_count != UINT8_MAX) {
            ++span->onset_candidate_count;
        }
        span->onset_candidate_last_us = event.received_us;
        if (span->onset_candidate_count >= kScaleOnsetRequiredReadings &&
            event.received_us - span->onset_candidate_start_us >=
                kScaleOnsetMinimumSpanUs) {
            span->scale_onset_confirmed = 1;
            span->scale_metrics.has_cup_onset = 1;
            span->scale_metrics.cup_onset_us = span->onset_candidate_start_us;
        }
    } else if (!span->scale_onset_confirmed) {
        span->onset_candidate_count = 0;
    }
    if (span->tail_reason != COFFEE_SHOT_SCALE_TAIL_OPEN &&
        span->machine_end_us != 0 && event.received_us > span->machine_end_us) {
        // A late row inside an already closed tail changes the last observation
        // but cannot retroactively prove the stable window that closed it.
        span->scale_complete = 0;
        span->scale_metrics.has_final_yield = 0;
        span->scale_metrics.has_cup_duration = 0;
        span->scale_quality_flags |= COFFEE_SHOT_SCALE_QUALITY_GAP;
    }
    emit_recent_scale_update(span, event.received_us);
}

void CoffeeShotRecorder::emit_recent_scale_update(RecentSpan *span,
                                                   uint64_t at_us) {
    if (span == nullptr || blocked_ || span->persistence_frozen || at_us == 0)
        return;
    coffee_shot_event_t update = {};
    update.type = COFFEE_SHOT_EVENT_SCALE_UPDATE;
    update.sequence = span->last_sequence + 1;
    update.event_at_us = at_us;
    update.start = span->start;
    update.scale_quality_flags = span->scale_quality_flags;
    update.scale_metrics = span->scale_metrics;
    update.scale_metrics.scale_quality_flags = span->scale_quality_flags;
    update.scale_metrics.has_scale_tail_reason = 1;
    update.scale_metrics.scale_tail_reason = span->tail_reason;
    if (!deliver(&update, &span->last_sequence)) return;
}

void CoffeeShotRecorder::flush_pending_scale(uint64_t watermark_us) {
    uint8_t consumed = 0;
    while (consumed < pending_scale_count_) {
        const coffee_shot_scale_event_t &pending =
            pending_scale_[consumed].event;
        const uint64_t ready_us = pending.loss_last_us != 0 ?
            pending.loss_last_us : pending.received_us;
        if (ready_us > watermark_us) break;
        coffee_shot_scale_event_t event = pending_scale_[consumed++].event;
        route_scale_event(event);
    }
    if (consumed != 0) {
        memmove(pending_scale_, pending_scale_ + consumed,
            (pending_scale_count_ - consumed) * sizeof(pending_scale_[0]));
        pending_scale_count_ = static_cast<uint8_t>(pending_scale_count_ - consumed);
    }
    if (pending_scale_unreported_ != 0 &&
        pending_scale_drop_last_us_ != 0 &&
        pending_scale_drop_last_us_ <= watermark_us) {
        coffee_shot_scale_event_t loss = {};
        loss.kind = COFFEE_SHOT_SCALE_QUALITY;
        loss.reason = COFFEE_SHOT_SCALE_REASON_INGRESS_LOSS;
        loss.quality_flags = COFFEE_SHOT_SCALE_QUALITY_INGRESS_LOSS;
        loss.count = pending_scale_unreported_;
        loss.received_us = pending_scale_drop_first_us_;
        loss.loss_first_us = pending_scale_drop_first_us_;
        loss.loss_last_us = pending_scale_drop_last_us_;
        loss.generation = cup_.scale_generation_;
        if (cup_.scale_device_known_) {
            loss.address_type = cup_.scale_address_type_;
            memcpy(loss.address, cup_.scale_address_, sizeof(loss.address));
        }
        route_scale_event(loss);
        pending_scale_unreported_ = 0;
        pending_scale_drop_first_us_ = 0;
        pending_scale_drop_last_us_ = 0;
    }
}

void CoffeeShotRecorder::scale_event(const coffee_shot_scale_event_t &event) {
    if (blocked_ || event.received_us == 0 ||
        event.received_us > kMaximumSqliteTime ||
        (event.kind != COFFEE_SHOT_SCALE_SAMPLE &&
         event.kind != COFFEE_SHOT_SCALE_QUALITY)) return;
    if (!insert_pending_scale(event)) {
        flush_pending_scale(last_machine_event_us_);
        return;
    }
    flush_pending_scale(last_machine_event_us_);
}
