bool CoffeeShotRecorder::insert_pending_pressure(
    const coffee_pressure_event_t &event) {
    if (pending_pressure_count_ >= COFFEE_SHOT_PENDING_PRESSURE_EVENTS) {
        if (pending_pressure_dropped_ != UINT32_MAX)
            ++pending_pressure_dropped_;
        return false;
    }
    uint8_t position = pending_pressure_count_;
    while (position > 0 && pending_pressure_[position - 1].event.received_us >
            event.received_us) {
        pending_pressure_[position] = pending_pressure_[position - 1];
        --position;
    }
    pending_pressure_[position].event = event;
    ++pending_pressure_count_;
    if (pending_pressure_count_ > pending_pressure_high_water_)
        pending_pressure_high_water_ = pending_pressure_count_;
    return true;
}

void CoffeeShotRecorder::route_pressure_event(
    const coffee_pressure_event_t &event) {
    if (event.kind == COFFEE_PRESSURE_EVENT_SAMPLE) {
        if (active_ && event.received_us >= current_start_.start_monotonic_us &&
            event.received_us <= latest_cycle_us_) {
            (void)emit_pressure_event(current_start_, &current_sequence_, event);
            return;
        }
        RecentSpan *best = nullptr;
        for (size_t index = 0; index < COFFEE_SHOT_RECENT_SPANS; ++index) {
            RecentSpan *span = &recent_[index];
            uint64_t span_end_us = span->machine_end_us;
            if (span->tail_reason == COFFEE_SHOT_SCALE_TAIL_OPEN) {
                if (last_machine_event_us_ > span_end_us)
                    span_end_us = last_machine_event_us_;
            } else if (span->scale_metrics.has_scale_tail_end &&
                       span->scale_metrics.scale_tail_end_us > span_end_us) {
                span_end_us = span->scale_metrics.scale_tail_end_us;
            }
            if (!span->valid || span->machine_end_us == 0 ||
                event.received_us < span->start.start_monotonic_us ||
                event.received_us > span_end_us) continue;
            if (best == nullptr || span->start.start_monotonic_us >
                                   best->start.start_monotonic_us)
                best = span;
        }
        if (best != nullptr)
            (void)emit_pressure_event(best->start, &best->last_sequence, event);
        return;
    }

    const uint64_t first = event.loss_first_us != 0 ?
        event.loss_first_us : event.received_us;
    const uint64_t last = event.loss_last_us >= first ?
        event.loss_last_us : first;
    auto emit_range = [this, &event, first, last](
            const coffee_shot_start_t &start, uint64_t end_us,
            uint64_t *sequence) {
        if (sequence == nullptr || end_us < start.start_monotonic_us) return;
        const uint64_t clipped_first = first < start.start_monotonic_us ?
            start.start_monotonic_us : first;
        const uint64_t clipped_last = last > end_us ? end_us : last;
        if (clipped_first > clipped_last) return;
        coffee_pressure_event_t clipped = event;
        clipped.received_us = clipped_first;
        clipped.loss_first_us = clipped_first;
        clipped.loss_last_us = clipped_last;
        if (clipped.count == 0) clipped.count = 1;
        (void)emit_pressure_event(start, sequence, clipped);
    };

    if (active_) {
        const uint64_t end_us = latest_cycle_us_;
        emit_range(current_start_, end_us, &current_sequence_);
    }
    for (size_t index = 0; index < COFFEE_SHOT_RECENT_SPANS; ++index) {
        RecentSpan *span = &recent_[index];
        if (!span->valid || span->machine_end_us == 0) continue;
        uint64_t span_end_us = span->machine_end_us;
        if (span->tail_reason == COFFEE_SHOT_SCALE_TAIL_OPEN) {
            if (last_machine_event_us_ > span_end_us)
                span_end_us = last_machine_event_us_;
        } else if (span->scale_metrics.has_scale_tail_end &&
                   span->scale_metrics.scale_tail_end_us > span_end_us) {
            span_end_us = span->scale_metrics.scale_tail_end_us;
        }
        emit_range(span->start, span_end_us, &span->last_sequence);
    }
}

void CoffeeShotRecorder::flush_pending_pressure(uint64_t watermark_us) {
    if (blocked_ || watermark_us == 0) return;
    uint8_t consumed = 0;
    while (consumed < pending_pressure_count_ &&
           pending_pressure_[consumed].event.received_us <= watermark_us) {
        const coffee_pressure_event_t &event =
            pending_pressure_[consumed].event;
        if (active_ && event.received_us > latest_cycle_us_) break;
        if (!active_ && tail_active_ &&
            event.received_us > last_machine_event_us_) break;
        route_pressure_event(event);
        ++consumed;
    }
    if (consumed != 0) {
        memmove(pending_pressure_, pending_pressure_ + consumed,
            (pending_pressure_count_ - consumed) * sizeof(pending_pressure_[0]));
        pending_pressure_count_ = static_cast<uint8_t>(
            pending_pressure_count_ - consumed);
    }
}

void CoffeeShotRecorder::pressure_event(const coffee_pressure_event_t &event) {
    if (blocked_ || event.received_us == 0 ||
        event.received_us > kMaximumSqliteTime ||
        (event.kind != COFFEE_PRESSURE_EVENT_SAMPLE &&
         event.kind != COFFEE_PRESSURE_EVENT_QUALITY) ||
        (event.kind == COFFEE_PRESSURE_EVENT_SAMPLE && !event.has_sample) ||
        (event.kind == COFFEE_PRESSURE_EVENT_QUALITY &&
         event.reason == COFFEE_PRESSURE_REASON_NONE)) return;
    if (!insert_pending_pressure(event)) {
        coffee_pressure_event_t lost = {};
        lost.kind = COFFEE_PRESSURE_EVENT_QUALITY;
        lost.reason = COFFEE_PRESSURE_REASON_RECORDER_OVERFLOW;
        lost.quality_flags = COFFEE_PRESSURE_QUALITY_RECORDER_OVERFLOW;
        lost.count = event.kind == COFFEE_PRESSURE_EVENT_QUALITY &&
            event.count != 0 ? event.count : 1;
        lost.generation = event.generation;
        lost.sequence = event.sequence;
        lost.received_us = event.loss_first_us != 0 ?
            event.loss_first_us : event.received_us;
        lost.loss_first_us = lost.received_us;
        lost.loss_last_us = event.loss_last_us >= lost.loss_first_us ?
            event.loss_last_us : lost.loss_first_us;
        route_pressure_event(lost);
        return;
    }
    flush_pending_pressure(last_machine_event_us_);
}

void CoffeeShotRecorder::preinfusion_update(
    const coffee_shot_preinfusion_t &preinfusion) {
    if (!active_ || blocked_ ||
        (preinfusion.has_bloom_start_us &&
         (preinfusion.bloom_start_us < current_start_.start_monotonic_us ||
          preinfusion.bloom_start_us > kMaximumSqliteTime)) ||
        (preinfusion.has_bloom_end_us &&
         (!preinfusion.has_bloom_start_us ||
          preinfusion.bloom_end_us < preinfusion.bloom_start_us ||
          preinfusion.bloom_end_us > kMaximumSqliteTime)) ||
        (preinfusion.has_normal_brew_start_us &&
         (!preinfusion.has_bloom_end_us ||
          preinfusion.normal_brew_start_us < preinfusion.bloom_end_us ||
          preinfusion.normal_brew_start_us > kMaximumSqliteTime)) ||
        preinfusion.failure_reason >
            COFFEE_SHOT_PREINFUSION_FAILURE_CONTROL_CONFLICT) return;
    const bool normal_start_changed =
        !current_preinfusion_.has_normal_brew_start_us &&
        preinfusion.has_normal_brew_start_us;
    current_preinfusion_ = preinfusion;
    if (!normal_start_changed || scale_onset_confirmed_) return;
    onset_candidate_count_ = 0;
    onset_candidate_start_us_ = onset_candidate_last_us_ = 0;
    const uint64_t normal_start_us = preinfusion.normal_brew_start_us;
    const bool fresh_weight = scale_last_sample_us_ != 0 &&
        scale_last_sample_us_ <= normal_start_us &&
        normal_start_us - scale_last_sample_us_ <=
            kScaleContinuityMaximumGapUs;
    if (current_scale_eligible_ && scale_baseline_valid_ &&
        scale_onset_prefix_valid_ && fresh_weight &&
        scale_last_filtered_weight_cg_ -
            scale_metrics_.scale_baseline_weight_cg >=
                kScaleOnsetThresholdCg) {
        // Use the normal-brew boundary as the first-drop timestamp when
        // weight already crossed the threshold during preinfusion or bloom.
        // Retain the existing consecutive-reading/span confirmation.
        onset_candidate_count_ = 1;
        onset_candidate_start_us_ = normal_start_us;
        onset_candidate_last_us_ = normal_start_us;
    }
}

void CoffeeShotRecorder::advance_pressure_watermark(uint64_t watermark_us) {
    flush_pending_pressure(watermark_us);
}

void CoffeeShotRecorder::advance_scale_watermark(uint64_t watermark_us) {
    if (blocked_ || watermark_us == 0) return;
    flush_pending_scale(watermark_us);
    if (tail_active_ && tail_deadline_us_ != 0 &&
        watermark_us >= tail_deadline_us_)
        close_scale_tail(tail_deadline_us_,
            COFFEE_SHOT_SCALE_TAIL_TIMEOUT, false);
    flush_pending_pressure(watermark_us);
}

bool CoffeeShotRecorder::deliver(coffee_shot_event_t *event,
                                 uint64_t *sequence) {
    uint32_t generation = 0;
    if (event == nullptr) return false;
    // The recent-span route also receives late sensor readings during the
    // current shot's drip tail. Its cached prefix must use the same counter
    // as current scale updates, rather than issuing duplicate sequence IDs.
    const bool current_alias = sequence != nullptr &&
        sequence != &current_sequence_ &&
        strcmp(event->start.id, current_start_.id) == 0;
    if (current_alias) {
        event->sequence = current_sequence_ + 1;
        if (event->expected_sequence != 0)
            event->expected_sequence = event->sequence;
    }
    if (emit_ != nullptr)
        (void)emit_(emit_context_, event, &generation);
    if (sequence != nullptr) *sequence = event->sequence;
    if (current_alias) current_sequence_ = event->sequence;
    return true;
}

bool CoffeeShotRecorder::start_shot(uint64_t at_us) {
    if (blocked_ || make_start_ == nullptr || at_us > kMaximumSqliteTime)
        return false;
    coffee_shot_start_t start = {};
    if (!make_start_(start_context_, at_us, &start) || start.id[0] == '\0' ||
        start.recipe_id[0] == '\0' || start.recipe_revision == 0) return false;
    if (owner_managed_ && thermal_start_.id[0] != '\0')
        coffee_text_copy(start.id, sizeof(start.id), thermal_start_.id);
    start.start_monotonic_us = at_us;
    start.requested_monotonic_us = native_request_pending_ ?
        native_request_us_ : at_us;
    start.admission_monotonic_us = owner_managed_ ?
        native_admission_us_ : 0;
    current_start_ = start;
    memset(&review_stats_, 0, sizeof(review_stats_));
    memset(&current_preinfusion_, 0, sizeof(current_preinfusion_));
    current_recipe_identity_hash_ =
        recipe_identity_hash64(current_start_.recipe_id);
    current_sequence_ = 0;
    sample_index_ = 0;
    current_quality_flags_ = 0;
    all_heat_unknown_ = 0;
    last_closed_end_us_ = 0;
    latest_cycle_us_ = at_us;
    pending_count_ = 0;
    scale_address_type_ = selected_scale_address_type_;
    memcpy(scale_address_, selected_scale_address_, sizeof(scale_address_));
    scale_device_known_ = selected_scale_device_known_;
    // Native START arrives after the observed pump edge. Newer callbacks may
    // already be in this baseline-only history; they must not hide fresh
    // readings from before that edge or enter its baseline.
    while (prebrew_count_ != 0 &&
           prebrew_[prebrew_count_ - 1].received_us > at_us)
        --prebrew_count_;
    current_scale_eligible_ = scale_stream_ready_ && scale_device_known_;
    scale_device_changed_ = 0;
    scale_sample_seen_ = 0;
    scale_device_change_us_ = 0;
    scale_generation_ = 0;
    previous_scale_generation_ = 0;
    scale_generation_known_ = 0;
    scale_generation_change_us_ = 0;
    reset_scale_policy();
    if (scale_baseline_valid_) prebrew_count_ = 0;
    reset_interval(at_us);
    current_persistence_frozen_ = 0;
    current_terminal_status_ = COFFEE_SHOT_ACTIVE;
    active_ = 1;
    native_request_pending_ = 0;
    coffee_shot_event_t event = {};
    event.type = COFFEE_SHOT_EVENT_START;
    event.sequence = 1;
    event.event_at_us = at_us;
    event.start = current_start_;
    if (!deliver(&event, &current_sequence_)) return false;
    if (!thermal_context_emitted_ && thermal_start_.id[0] == '\0') {
        /* Legacy/direct recorder starts have no request identity to stage. */
        thermal_start_ = current_start_;
        thermal_trace_active_ = 1;
        thermal_loading_active_ = 0;
        thermal_recovery_active_ = 0;
        thermal_recovery_deadline_us_ = 0;
    } else if (!thermal_context_emitted_) {
        emit_thermal_pre_context(at_us);
    } else {
        thermal_start_ = current_start_;
        thermal_trace_active_ = 1;
        thermal_loading_active_ = 0;
        thermal_recovery_active_ = 0;
        thermal_recovery_deadline_us_ = 0;
    }
    if (current_scale_eligible_) emit_scale_update(at_us);
    return !blocked_;
}

void CoffeeShotRecorder::qualified_cycle(uint64_t at_us,
                                         float display_temperature_c,
                                         float display_offset_c,
                                         bool machine_brew_running) {
    if (!machine_state_known_) {
        machine_state_known_ = 1;
        machine_brew_running_ = machine_brew_running ? 1 : 0;
        last_machine_event_us_ = at_us;
        flush_pending_scale(at_us);
        return;
    }
    const bool started = !owner_managed_ && !machine_brew_running_ &&
        machine_brew_running;
    const bool stopped = !owner_managed_ && machine_brew_running_ &&
        !machine_brew_running;
    machine_brew_running_ = machine_brew_running ? 1 : 0;
    last_machine_event_us_ = at_us;

    if (blocked_) return;
    if (started) {
        if (at_us != 0) flush_pending_scale(at_us - 1);
        if (tail_active_)
            close_scale_tail(at_us, COFFEE_SHOT_SCALE_TAIL_NEW_BREW, false);
        if (!start_shot(at_us)) {
            flush_pending_scale(at_us);
            return;
        }
        if (isfinite(display_temperature_c) && isfinite(display_offset_c)) {
            append_cycle(at_us, display_temperature_c, display_offset_c);
        } else {
            transport_gap(at_us, COFFEE_SHOT_QUALITY_TEMPERATURE_MISSING |
                                  COFFEE_SHOT_QUALITY_TELEMETRY_GAP);
        }
        flush_pending_scale(at_us);
        return;
    }
    if (!active_) {
        flush_pending_scale(at_us);
        flush_pending_pressure(at_us);
        return;
    }
    if (!isfinite(display_temperature_c) || !isfinite(display_offset_c)) {
        transport_gap(at_us, COFFEE_SHOT_QUALITY_TEMPERATURE_MISSING |
                              COFFEE_SHOT_QUALITY_TELEMETRY_GAP);
    } else {
        append_cycle(at_us, display_temperature_c, display_offset_c);
    }
    flush_pending_scale(at_us);
    if (stopped && active_ && !blocked_)
        finish_shot(at_us, COFFEE_SHOT_COMPLETE);
}

bool CoffeeShotRecorder::append_cycle(uint64_t at_us, float temperature_c,
                                      float display_offset_c) {
    if (!active_ || blocked_) return false;
    if (!isfinite(temperature_c) || !isfinite(display_offset_c) ||
        at_us > kMaximumSqliteTime ||
        at_us < sample_interval_start_us_) {
        transport_gap(at_us, COFFEE_SHOT_QUALITY_TELEMETRY_GAP |
                             COFFEE_SHOT_QUALITY_TEMPERATURE_MISSING);
        return false;
    }
    if (latest_cycle_us_ != 0 && at_us < latest_cycle_us_) {
        transport_gap(latest_cycle_us_, COFFEE_SHOT_QUALITY_TELEMETRY_GAP);
        return false;
    }
    latest_cycle_us_ = at_us;
    const double scaled = static_cast<double>(temperature_c) * 1000.0;
    signed_temperature_sum_milli_c_ += static_cast<int64_t>(llround(scaled));
    const double offset_scaled = static_cast<double>(display_offset_c) * 1000.0;
    signed_display_offset_sum_milli_c_ +=
        static_cast<int64_t>(llround(offset_scaled));
    ++temperature_observations_;
    ++cycle_count_;
    if (cycle_count_ == 5) return close_interval(at_us, false);
    return true;
}

bool CoffeeShotRecorder::close_interval(uint64_t at_us, bool partial) {
    if (!active_ || cycle_count_ == 0 || at_us > kMaximumSqliteTime)
        return cycle_count_ == 0;
    uint32_t heater_count = 0;
    uint32_t heater_on = 0;
    bool heat_invalid = all_heat_unknown_ != 0;
    uint32_t sample_quality = all_heat_unknown_ ?
        COFFEE_SHOT_QUALITY_HEAT_LOSS |
        COFFEE_SHOT_QUALITY_HEAT_UNKNOWN_ALL : 0;
    if (!collect_pending(sample_interval_start_us_, at_us,
                         sample_index_ == 0, &heater_count, &heater_on,
                         &heat_invalid, &sample_quality)) {
        heat_invalid = true;
        sample_quality |= COFFEE_SHOT_QUALITY_HEAT_LOSS;
    }
    if (temperature_observations_ == 0)
        sample_quality |= COFFEE_SHOT_QUALITY_TEMPERATURE_MISSING;

    coffee_shot_event_t event = {};
    event.type = COFFEE_SHOT_EVENT_SAMPLE;
    event.sequence = current_sequence_ + 1;
    event.event_at_us = at_us;
    event.start = current_start_;
    event.sample_index = sample_index_;
    event.interval_start_us = sample_interval_start_us_;
    event.interval_end_us = at_us;
    event.cycle_count = cycle_count_;
    event.temperature_observations = temperature_observations_;
    event.temperature_valid = temperature_observations_ != 0;
    if (event.temperature_valid) {
        event.temperature_mean_c = static_cast<float>(
            static_cast<double>(signed_temperature_sum_milli_c_) /
            temperature_observations_ / 1000.0);
        event.display_offset_mean_c = static_cast<float>(
            static_cast<double>(signed_display_offset_sum_milli_c_) /
            temperature_observations_ / 1000.0);
    }
    event.heater_observations = static_cast<uint8_t>(heater_count);
    event.heat_valid = heater_count != 0 && !heat_invalid;
    if (event.heat_valid)
        event.heater_percent = static_cast<float>(heater_on * 100.0 / heater_count);
    event.quality_flags = sample_quality;
    if (partial && cycle_count_ >= 5) event.quality_flags |=
        COFFEE_SHOT_QUALITY_SEQUENCE_GAP;
    current_quality_flags_ |= event.quality_flags;
    if (!deliver(&event, &current_sequence_)) return false;
    // Match history: use closed, valid machine intervals, weighted by the
    // actual heater observations. Scale tail and thermal recovery never enter.
    if (event.quality_flags == 0) {
        if (event.temperature_valid && event.temperature_mean_c >= 0 &&
            event.temperature_mean_c <= 150) {
            if (review_stats_.temperature_intervals == 0) {
                review_stats_.temperature_min_c = event.temperature_mean_c;
                review_stats_.temperature_max_c = event.temperature_mean_c;
            } else {
                review_stats_.temperature_min_c = fminf(
                    review_stats_.temperature_min_c, event.temperature_mean_c);
                review_stats_.temperature_max_c = fmaxf(
                    review_stats_.temperature_max_c, event.temperature_mean_c);
            }
            ++review_stats_.temperature_intervals;
        }
        if (event.heat_valid && event.heater_percent >= 0 && event.heater_percent <= 100) {
            review_stats_.heat_sum += event.heater_percent * event.heater_observations;
            review_stats_.heater_observations += event.heater_observations;
        }
    }
    ++sample_index_;
    last_closed_end_us_ = at_us;
    reset_interval(at_us);
    return true;
}

void CoffeeShotRecorder::profile_transition(const char *shot_id, uint64_t at_us,
        const coffee_profile_trace_entry_t &entry) {
    if (!active_ || blocked_ || emit_ == nullptr ||
        strcmp(shot_id, current_start_.id) != 0 ||
        at_us < current_start_.start_monotonic_us) return;
    coffee_shot_event_t event = {};
    event.type = COFFEE_SHOT_EVENT_PROFILE;
    event.start = current_start_;
    event.event_at_us = at_us;
    event.profile = entry;
    event.profile.elapsed_ms = (at_us - current_start_.start_monotonic_us) / 1000U;
    uint32_t ignored_generation = 0;
    if (!emit_(emit_context_, &event, &ignored_generation))
        current_quality_flags_ |= COFFEE_SHOT_QUALITY_STORAGE_LOSS;
}

bool CoffeeShotRecorder::finish_shot(uint64_t at_us, uint8_t status,
                                    uint8_t thermal_close_reason) {
    if (!active_ || blocked_) return false;
    if (at_us >= current_start_.start_monotonic_us &&
        at_us <= kMaximumSqliteTime) {
        latest_cycle_us_ = at_us;
        flush_pending_pressure(at_us);
    }
    if (cycle_count_ != 0 && !close_interval(at_us, true)) return false;
    if (!active_ || blocked_) return false;
    if (current_quality_flags_ != 0 && status == COFFEE_SHOT_COMPLETE)
        status = COFFEE_SHOT_INCOMPLETE;
    current_terminal_status_ = status;
    coffee_shot_event_t event = {};
    event.type = COFFEE_SHOT_EVENT_TERMINAL;
    event.sequence = current_sequence_ + 1;
    event.expected_sequence = event.sequence;
    event.event_at_us = at_us;
    event.start = current_start_;
    event.terminal_status = status;
    event.thermal_close_reason = thermal_close_reason;
    event.quality_flags = current_quality_flags_;
    event.scale_quality_flags = scale_quality_flags_;
    // A queued machine stop uses its receive time, while phase transitions
    // use the control clock. Keep only boundaries reached before that stop;
    // otherwise valid shot history would be rejected for future phase times.
    if (current_preinfusion_.has_normal_brew_start_us &&
        current_preinfusion_.normal_brew_start_us > at_us) {
        current_preinfusion_.has_normal_brew_start_us = 0;
        current_preinfusion_.normal_brew_start_us = 0;
    }
    if (current_preinfusion_.has_bloom_start_us &&
        current_preinfusion_.bloom_start_us > at_us) {
        current_preinfusion_.has_bloom_start_us = 0;
        current_preinfusion_.bloom_start_us = 0;
        current_preinfusion_.has_bloom_end_us = 0;
        current_preinfusion_.bloom_end_us = 0;
    } else if (current_preinfusion_.has_bloom_start_us &&
        (!current_preinfusion_.has_bloom_end_us ||
         current_preinfusion_.bloom_end_us > at_us)) {
        current_preinfusion_.has_bloom_end_us = 1;
        current_preinfusion_.bloom_end_us = at_us;
    }
    event.preinfusion = current_preinfusion_;
    if (status != COFFEE_SHOT_INTERRUPTED && current_scale_eligible_) {
        machine_end_us_ = at_us;
        tail_active_ = 1;
        tail_reason_ = COFFEE_SHOT_SCALE_TAIL_OPEN;
        tail_deadline_us_ = at_us > kMaximumSqliteTime - kScaleTailMaximumUs ?
            kMaximumSqliteTime : at_us + kScaleTailMaximumUs;
        tail_window_count_ = tail_window_next_ = 0;
        memset(tail_window_, 0, sizeof(tail_window_));
    } else {
        machine_end_us_ = at_us;
        tail_active_ = 0;
        tail_deadline_us_ = 0;
        tail_reason_ = current_scale_eligible_ ?
            COFFEE_SHOT_SCALE_TAIL_MACHINE_INTERRUPTED :
            COFFEE_SHOT_SCALE_TAIL_NO_STREAM;
    }
    event.scale_metrics = scale_metrics_snapshot(tail_reason_, true);
    const bool stored = deliver(&event, &current_sequence_);
    current_persistence_frozen_ = tail_active_ ? 0 : 1;
    remember_current(at_us, stored ? status : COFFEE_SHOT_INCOMPLETE);
    active_ = 0;
    prebrew_count_ = 0;
    if (!tail_active_) capture_completed_summary(at_us);
    return stored;
}
