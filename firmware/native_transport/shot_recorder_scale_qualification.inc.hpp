void CoffeeShotRecorder::reset_scale_policy() {
    advance_scale_flow_epoch();
    scale_last_flow_epoch_ = 0;
    scale_shot_epoch_ = scale_flow_epoch_;
    scale_cup_onset_epoch_ = 0;
    memset(&scale_metrics_, 0, sizeof(scale_metrics_));
    memset(tail_window_, 0, sizeof(tail_window_));
    tail_window_count_ = tail_window_next_ = 0;
    scale_baseline_valid_ = 0;
    scale_onset_prefix_valid_ = 0;
    scale_onset_confirmed_ = 0;
    scale_complete_ = 1;
    scale_seen_without_baseline_ = 0;
    tail_active_ = 0;
    tail_reason_ = COFFEE_SHOT_SCALE_TAIL_NONE;
    onset_candidate_count_ = 0;
    onset_candidate_start_us_ = onset_candidate_last_us_ = 0;
    scale_last_sample_us_ = 0;
    scale_last_filtered_weight_cg_ = 0;
    scale_last_reported_flow_cg_s_ = 0;
    scale_last_reported_flow_valid_ = 0;
    scale_last_generation_known_ = 0;
    scale_last_generation_ = 0;
    scale_last_sequence_ = 0;
    scale_quality_flags_ = 0;
    shot_start_tare_id_ = 0;
    machine_end_us_ = tail_deadline_us_ = 0;
    if (current_scale_eligible_) {
        scale_metrics_.has_scale_policy_revision = 1;
        scale_metrics_.scale_policy_revision = kScalePolicyRevision;
        if (compute_scale_baseline(current_start_.start_monotonic_us)) {
            scale_onset_prefix_valid_ = 1;
            if (prebrew_count_ != 0) {
                const ScalePoint &baseline = prebrew_[prebrew_count_ - 1];
                scale_last_sample_us_ = baseline.received_us;
                scale_last_filtered_weight_cg_ =
                    baseline.filtered_weight_cg;
                scale_last_generation_ = baseline.generation;
                scale_last_generation_known_ = 1;
                scale_generation_ = baseline.generation;
                scale_generation_known_ = 1;
            }
        }
    }
}

void CoffeeShotRecorder::advance_scale_flow_epoch() {
    ++scale_flow_epoch_;
    if (scale_flow_epoch_ == 0) scale_flow_epoch_ = 1;
    scale_last_reported_flow_valid_ = 0;
}

coffee_shot_scale_metrics_t CoffeeShotRecorder::scale_metrics_snapshot(
    uint8_t tail_reason, bool has_tail_reason) const {
    coffee_shot_scale_metrics_t result = scale_metrics_;
    result.has_scale_tail_reason = has_tail_reason ? 1 : 0;
    result.scale_tail_reason = has_tail_reason ? tail_reason :
        COFFEE_SHOT_SCALE_TAIL_NONE;
    result.scale_quality_flags = scale_quality_flags_;
    return result;
}

void CoffeeShotRecorder::emit_scale_update(uint64_t at_us) {
    if (blocked_ || current_persistence_frozen_ ||
        (!active_ && !tail_active_ &&
        tail_reason_ == COFFEE_SHOT_SCALE_TAIL_NONE) || at_us == 0) return;
    coffee_shot_event_t event = {};
    event.type = COFFEE_SHOT_EVENT_SCALE_UPDATE;
    event.sequence = current_sequence_ + 1;
    event.event_at_us = at_us;
    event.start = current_start_;
    event.terminal_status = current_terminal_status_;
    event.quality_flags = current_quality_flags_;
    event.scale_quality_flags = scale_quality_flags_;
    event.scale_metrics = scale_metrics_snapshot(tail_reason_, tail_active_ ||
        tail_reason_ != COFFEE_SHOT_SCALE_TAIL_NONE);
    (void)deliver(&event, &current_sequence_);
}

void CoffeeShotRecorder::observe_prebrew_scale(
    const coffee_shot_scale_event_t &event) {
    if (!selected_scale_device_known_ || !scale_stream_ready_ ||
        event.kind != COFFEE_SHOT_SCALE_SAMPLE ||
        !same_scale_device(selected_scale_address_type_, selected_scale_address_,
                           event.address_type, event.address)) return;
    if (prebrew_invalidated_) {
        if (active_) return;
        prebrew_count_ = 0;
        prebrew_invalidated_ = 0;
    }
    if (prebrew_count_ != 0) {
        const ScalePoint &last = prebrew_[prebrew_count_ - 1];
        if (event.generation != last.generation ||
            event.received_us < last.received_us ||
            event.received_us - last.received_us >
                kScaleContinuityMaximumGapUs) {
            prebrew_count_ = 0;
            if (active_) {
                prebrew_invalidated_ = 1;
                return;
            }
        }
    }
    if (prebrew_count_ == COFFEE_SHOT_SCALE_PREBREW_CAPACITY) {
        memmove(prebrew_, prebrew_ + 1,
            (COFFEE_SHOT_SCALE_PREBREW_CAPACITY - 1) * sizeof(prebrew_[0]));
        --prebrew_count_;
    }
    ScalePoint &point = prebrew_[prebrew_count_++];
    point.received_us = event.received_us;
    point.filtered_weight_cg = event.filtered_weight_cg;
    point.generation = event.generation;
    last_selected_scale_us_ = event.received_us;
    last_selected_scale_address_type_ = event.address_type;
    memcpy(last_selected_scale_address_, event.address,
           sizeof(last_selected_scale_address_));
}

bool CoffeeShotRecorder::compute_scale_baseline(uint64_t at_us) {
    if (prebrew_invalidated_ || !current_scale_eligible_ || prebrew_count_ <
            kScaleBaselineMinimumReadings) return false;
    const ScalePoint &latest = prebrew_[prebrew_count_ - 1];
    if (latest.received_us > at_us || at_us - latest.received_us >
            kScaleBaselineMaximumAgeUs) return false;
    size_t first = prebrew_count_;
    for (size_t i = 0; i < prebrew_count_; ++i) {
        if (prebrew_[i].received_us <= at_us &&
            at_us - prebrew_[i].received_us <= kScaleBaselineWindowUs) {
            first = i;
            break;
        }
    }
    if (first == prebrew_count_ || prebrew_count_ - first <
            kScaleBaselineMinimumReadings) return false;
    const uint64_t span = latest.received_us - prebrew_[first].received_us;
    if (span < kScaleBaselineMinimumSpanUs ||
        span > kScaleBaselineWindowUs) return false;
    int32_t values[COFFEE_SHOT_SCALE_PREBREW_CAPACITY];
    int32_t minimum = INT32_MAX, maximum = INT32_MIN;
    size_t count = 0;
    for (size_t i = first; i < prebrew_count_; ++i) {
        const int32_t value = prebrew_[i].filtered_weight_cg;
        values[count++] = value;
        if (value < minimum) minimum = value;
        if (value > maximum) maximum = value;
    }
    if (maximum - minimum > kScaleBaselineMaximumRangeCg) return false;
    for (size_t i = 1; i < count; ++i) {
        const int32_t value = values[i];
        size_t j = i;
        while (j > 0 && values[j - 1] > value) {
            values[j] = values[j - 1];
            --j;
        }
        values[j] = value;
    }
    scale_metrics_.has_scale_policy_revision = 1;
    scale_metrics_.scale_policy_revision = kScalePolicyRevision;
    scale_metrics_.has_scale_baseline = 1;
    scale_metrics_.scale_baseline_weight_cg = values[count / 2];
    scale_metrics_.scale_baseline_start_us = prebrew_[first].received_us;
    scale_metrics_.scale_baseline_end_us = latest.received_us;
    scale_baseline_valid_ = 1;
    if (!scale_seen_without_baseline_) scale_onset_prefix_valid_ = 1;
    return true;
}

void CoffeeShotRecorder::invalidate_scale_derivation(
    const coffee_shot_scale_event_t &event) {
    shot_start_tare_id_ = 0;
    uint32_t flags = event.quality_flags;
    if (flags == 0) flags = scale_quality_flags(event.reason);
    scale_quality_flags_ |= flags;
    scale_last_reported_flow_cg_s_ = 0;
    scale_last_reported_flow_valid_ = 0;
    if (event.reason == COFFEE_SHOT_SCALE_REASON_DEVICE_SELECTION ||
        event.reason == COFFEE_SHOT_SCALE_REASON_TARE_SUBMITTED ||
        event.reason == COFFEE_SHOT_SCALE_REASON_TARE_UNKNOWN ||
        event.reason == COFFEE_SHOT_SCALE_REASON_STALE_GENERATION ||
        event.reason == COFFEE_SHOT_SCALE_REASON_DISCONNECT ||
        event.reason == COFFEE_SHOT_SCALE_REASON_HOST_FAILURE ||
        event.reason == COFFEE_SHOT_SCALE_REASON_GENERATION_CHANGE)
        advance_scale_flow_epoch();
    scale_complete_ = 0;
    onset_candidate_count_ = 0;
    onset_candidate_start_us_ = onset_candidate_last_us_ = 0;
    tail_window_count_ = tail_window_next_ = 0;
    if (!scale_onset_confirmed_) scale_onset_prefix_valid_ = 0;
    if (event.reason == COFFEE_SHOT_SCALE_REASON_TARE_SUBMITTED ||
        event.reason == COFFEE_SHOT_SCALE_REASON_TARE_UNKNOWN ||
        event.reason == COFFEE_SHOT_SCALE_REASON_DEVICE_SELECTION) {
        scale_baseline_valid_ = 0;
    }
    scale_metrics_.has_final_yield = 0;
    scale_metrics_.has_cup_duration = 0;
}

void CoffeeShotRecorder::process_scale_sample(
    const coffee_shot_scale_event_t &event, bool tail_sample) {
    if (event.received_us == 0) return;
    if (!scale_baseline_valid_) scale_seen_without_baseline_ = 1;
    if (scale_last_sample_us_ != 0) {
        if (event.received_us <= scale_last_sample_us_) {
            coffee_shot_scale_event_t gap = event;
            gap.kind = COFFEE_SHOT_SCALE_QUALITY;
            gap.reason = COFFEE_SHOT_SCALE_REASON_GAP;
            gap.quality_flags = COFFEE_SHOT_SCALE_QUALITY_GAP;
            gap.count = 1;
            invalidate_scale_derivation(gap);
            (void)emit_scale_event(current_start_, &current_sequence_, gap);
            return;
        }
        const uint64_t interval = event.received_us - scale_last_sample_us_;
        if (interval > kScaleContinuityMaximumGapUs) {
            coffee_shot_scale_event_t gap = event;
            gap.kind = COFFEE_SHOT_SCALE_QUALITY;
            gap.reason = COFFEE_SHOT_SCALE_REASON_GAP;
            gap.quality_flags = COFFEE_SHOT_SCALE_QUALITY_GAP;
            gap.count = 1;
            invalidate_scale_derivation(gap);
            (void)emit_scale_event(current_start_, &current_sequence_, gap);
        } else if (scale_last_filtered_weight_cg_ -
                       event.filtered_weight_cg > kScaleDiscontinuityFallCg) {
            coffee_shot_scale_event_t discontinuity = event;
            discontinuity.kind = COFFEE_SHOT_SCALE_QUALITY;
            discontinuity.reason = COFFEE_SHOT_SCALE_REASON_DISCONTINUITY;
            discontinuity.quality_flags =
                COFFEE_SHOT_SCALE_QUALITY_DISCONTINUITY;
            discontinuity.count = 1;
            invalidate_scale_derivation(discontinuity);
            (void)emit_scale_event(current_start_, &current_sequence_,
                                   discontinuity);
        }
    }
    scale_last_sample_us_ = event.received_us;
    scale_last_filtered_weight_cg_ = event.filtered_weight_cg;
    scale_last_reported_flow_cg_s_ = event.reported_flow_cg_s;
    scale_last_flow_epoch_ = scale_flow_epoch_;
    scale_last_reported_flow_valid_ = current_scale_eligible_ &&
        scale_baseline_valid_ && !scale_device_changed_ &&
        event.quality_flags == 0 &&
        event.reported_flow_cg_s >= 0 &&
        event.reported_flow_cg_s <= kScaleMaximumReportedFlowCgS;
    scale_last_generation_ = event.generation;
    scale_last_generation_known_ = 1;
    scale_last_sequence_ = event.scale_sequence;
    last_selected_scale_us_ = event.received_us;
    last_selected_scale_address_type_ = event.address_type;
    memcpy(last_selected_scale_address_, event.address,
           sizeof(last_selected_scale_address_));

    if (scale_baseline_valid_) {
        scale_metrics_.has_last_weight_delta = 1;
        scale_metrics_.last_weight_delta_cg = event.filtered_weight_cg -
            scale_metrics_.scale_baseline_weight_cg;
    }

    bool onset_changed = false;
    const bool onset_allowed = current_start_.preinfusion_enabled == 0 ||
        (current_preinfusion_.has_normal_brew_start_us &&
         event.received_us >= current_preinfusion_.normal_brew_start_us);
    if (current_start_.preinfusion_enabled && !onset_allowed) {
        onset_candidate_count_ = 0;
        onset_candidate_start_us_ = onset_candidate_last_us_ = 0;
    } else if (scale_baseline_valid_ && scale_onset_prefix_valid_ &&
        !scale_onset_confirmed_) {
        if (event.filtered_weight_cg -
                scale_metrics_.scale_baseline_weight_cg >=
                kScaleOnsetThresholdCg) {
            if (onset_candidate_count_ == 0 ||
                event.received_us < onset_candidate_last_us_ ||
                event.received_us - onset_candidate_last_us_ >
                    kScaleContinuityMaximumGapUs) {
                onset_candidate_count_ = 1;
                onset_candidate_start_us_ = event.received_us;
            } else if (onset_candidate_count_ != UINT8_MAX) {
                ++onset_candidate_count_;
            }
            onset_candidate_last_us_ = event.received_us;
            if (onset_candidate_count_ >= kScaleOnsetRequiredReadings &&
                event.received_us - onset_candidate_start_us_ >=
                    kScaleOnsetMinimumSpanUs) {
                scale_onset_confirmed_ = 1;
                scale_metrics_.has_cup_onset = 1;
                scale_metrics_.cup_onset_us = onset_candidate_start_us_;
                scale_cup_onset_epoch_ = scale_flow_epoch_;
                onset_changed = true;
            }
        } else {
            onset_candidate_count_ = 0;
            onset_candidate_start_us_ = onset_candidate_last_us_ = 0;
        }
    }

    if (tail_sample && tail_active_) {
        if (tail_window_count_ == COFFEE_SHOT_SCALE_TAIL_WINDOW_CAPACITY) {
            memmove(tail_window_, tail_window_ + 1,
                (COFFEE_SHOT_SCALE_TAIL_WINDOW_CAPACITY - 1) *
                    sizeof(tail_window_[0]));
            --tail_window_count_;
        }
        ScalePoint &point = tail_window_[tail_window_count_++];
        point.received_us = event.received_us;
        point.filtered_weight_cg = event.filtered_weight_cg;
        point.generation = event.generation;
        if (tail_window_count_ >= 2 &&
            tail_window_[tail_window_count_ - 1].received_us >=
                tail_window_[0].received_us + kScaleStableTailSpanUs) {
            const uint64_t cutoff = event.received_us - kScaleStableTailSpanUs;
            size_t first = 0;
            while (first + 1 < tail_window_count_ &&
                   tail_window_[first + 1].received_us <= cutoff) ++first;
            int32_t minimum = INT32_MAX, maximum = INT32_MIN;
            bool continuous = event.received_us - tail_window_[first].received_us >=
                kScaleStableTailSpanUs;
            for (size_t i = first; i < tail_window_count_; ++i) {
                const int32_t weight = tail_window_[i].filtered_weight_cg;
                if (weight < minimum) minimum = weight;
                if (weight > maximum) maximum = weight;
                if (i != first && tail_window_[i].received_us -
                        tail_window_[i - 1].received_us >
                        kScaleContinuityMaximumGapUs) continuous = false;
            }
            if (continuous && maximum - minimum <=
                    kScaleStableTailMaximumRangeCg) {
                close_scale_tail(event.received_us,
                    COFFEE_SHOT_SCALE_TAIL_STABLE, true);
            }
        }
    }
    if (onset_changed) emit_scale_update(event.received_us);
}

void CoffeeShotRecorder::close_scale_tail(uint64_t at_us, uint8_t reason,
                                          bool stable) {
    if (!tail_active_ || at_us == 0) return;
    tail_active_ = 0;
    tail_reason_ = reason;
    scale_metrics_.has_scale_tail_reason = 1;
    scale_metrics_.scale_tail_reason = reason;
    scale_metrics_.has_scale_tail_end = 1;
    scale_metrics_.scale_tail_end_us = at_us;
    scale_metrics_.has_final_yield = 0;
    scale_metrics_.has_cup_duration = 0;
    if (reason == COFFEE_SHOT_SCALE_TAIL_TIMEOUT) {
        scale_quality_flags_ |= COFFEE_SHOT_SCALE_QUALITY_TAIL_TIMEOUT;
    } else if (reason == COFFEE_SHOT_SCALE_TAIL_NEW_BREW) {
        scale_quality_flags_ |= COFFEE_SHOT_SCALE_QUALITY_TAIL_INTERRUPTED;
    }
    if (stable && scale_complete_ && scale_baseline_valid_ &&
        scale_metrics_.has_last_weight_delta &&
        scale_metrics_.last_weight_delta_cg >= 0) {
        scale_metrics_.has_final_yield = 1;
        scale_metrics_.final_yield_cg =
            scale_metrics_.last_weight_delta_cg;
        if (scale_onset_confirmed_ && at_us >= scale_metrics_.cup_onset_us) {
            scale_metrics_.has_cup_duration = 1;
            scale_metrics_.cup_duration_us = at_us -
                scale_metrics_.cup_onset_us;
        }
    }
    RecentSpan *current_span = nullptr;
    for (size_t i = 0; i < COFFEE_SHOT_RECENT_SPANS; ++i) {
        if (recent_[i].valid &&
            strcmp(recent_[i].start.id, current_start_.id) == 0) {
            current_span = &recent_[i];
            if (current_span->last_sequence > current_sequence_)
                current_sequence_ = current_span->last_sequence;
            recent_[i].end_us = at_us;
            recent_[i].machine_end_us = machine_end_us_;
            recent_[i].tail_reason = reason;
            recent_[i].scale_quality_flags = scale_quality_flags_;
            recent_[i].scale_metrics = scale_metrics_;
            recent_[i].scale_onset_prefix_valid = scale_onset_prefix_valid_;
            recent_[i].scale_onset_confirmed = scale_onset_confirmed_;
            recent_[i].scale_complete = scale_complete_;
            recent_[i].scale_baseline_valid = scale_baseline_valid_;
            recent_[i].onset_candidate_count = onset_candidate_count_;
            recent_[i].onset_candidate_start_us = onset_candidate_start_us_;
            recent_[i].onset_candidate_last_us = onset_candidate_last_us_;
            recent_[i].scale_last_sample_us = scale_last_sample_us_;
            recent_[i].scale_last_filtered_weight_cg =
                scale_last_filtered_weight_cg_;
        }
    }
    emit_scale_update(at_us);
    current_persistence_frozen_ = 1;
    if (current_span != nullptr) {
        current_span->last_sequence = current_sequence_;
        current_span->persistence_frozen = 1;
    }
    if (!active_) capture_completed_summary(at_us);
}
