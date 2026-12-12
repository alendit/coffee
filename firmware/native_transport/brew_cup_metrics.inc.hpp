void BrewCupMetrics::reset() {
    active_ = 0;
    current_scale_eligible_ = 0;
    current_start_ = {};
    current_preinfusion_ = {};
    current_recipe_identity_hash_ = 0;
    prebrew_count_ = 0;
    prebrew_invalidated_ = 0;
    last_selected_scale_us_ = 0;
    scale_last_reported_flow_cg_s_ = 0;
    memset(last_selected_scale_address_, 0,
           sizeof(last_selected_scale_address_));
    reset_scale_policy();
}

void BrewCupMetrics::normal_start(uint64_t at_us) {
    if (!active_ || at_us == 0 ||
        at_us < current_start_.start_monotonic_us) return;
    current_preinfusion_.has_normal_brew_start_us = 1;
    current_preinfusion_.normal_brew_start_us = at_us;
}

void BrewCupMetrics::begin(const coffee_shot_start_t &start) {
    current_start_ = start;
    current_preinfusion_ = {};
    current_recipe_identity_hash_ = recipe_identity_hash64(start.recipe_id);
    const uint64_t at_us = start.start_monotonic_us;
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
    active_ = 1;
}

void BrewCupMetrics::preinfusion_update(
    const coffee_shot_preinfusion_t &preinfusion) {
    if (!active_ ||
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

void BrewCupMetrics::end(uint64_t at_us, uint8_t status) {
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
    active_ = 0;
    prebrew_count_ = 0;
}

void BrewCupMetrics::close_tail(uint64_t at_us, uint8_t reason, bool stable) {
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
}

void BrewCupMetrics::live_summary(
    coffee_shot_live_summary_t *summary) const {
    if (summary == nullptr) return;
    memset(summary, 0, sizeof(*summary));
    if (!active_ && !tail_active_) return;
    summary->phase = tail_active_ ? COFFEE_SHOT_LIVE_TAIL :
        COFFEE_SHOT_LIVE_MACHINE;
    summary->scale_eligible = current_scale_eligible_;
    summary->has_machine_end = machine_end_us_ != 0;
    summary->has_cup_onset = scale_metrics_.has_cup_onset;
    summary->has_last_weight_delta = scale_metrics_.has_last_weight_delta;
    summary->scale_tail_reason = tail_active_ ? COFFEE_SHOT_SCALE_TAIL_OPEN :
        tail_reason_;
    summary->scale_policy_revision = scale_metrics_.scale_policy_revision;
    summary->scale_quality_flags = scale_quality_flags_;
    summary->scale_flow_epoch = scale_flow_epoch_;
    summary->shot_scale_epoch = scale_shot_epoch_;
    summary->cup_onset_epoch = scale_cup_onset_epoch_;
    coffee_text_copy(summary->shot_id, sizeof(summary->shot_id), current_start_.id);
    summary->recipe_identity_hash = current_recipe_identity_hash_;
    summary->recipe_revision = current_start_.recipe_revision;
    summary->start_monotonic_us = current_start_.start_monotonic_us;
    summary->machine_end_us = machine_end_us_;
    summary->cup_onset_us = scale_metrics_.cup_onset_us;
    summary->tail_deadline_us = tail_deadline_us_;
    summary->last_weight_delta_cg = scale_metrics_.last_weight_delta_cg;
    summary->preinfusion = current_preinfusion_;
}

void BrewCupMetrics::stop_input_scale_sample(
    coffee_shot_stop_scale_sample_t *sample) const {
    if (sample == nullptr) return;
    memset(sample, 0, sizeof(*sample));
    if (!scale_baseline_valid_ || scale_device_changed_ ||
        !scale_metrics_.has_last_weight_delta || scale_last_sample_us_ == 0 ||
        !scale_last_generation_known_ || scale_last_sequence_ == 0 ||
        last_selected_scale_us_ != scale_last_sample_us_) return;
    sample->valid = 1;
    sample->flow_valid = scale_last_reported_flow_valid_;
    sample->address_type = last_selected_scale_address_type_;
    memcpy(sample->address, last_selected_scale_address_,
           sizeof(sample->address));
    sample->generation = scale_last_generation_;
    sample->sequence = scale_last_sequence_;
    sample->flow_epoch = scale_last_flow_epoch_;
    sample->received_us = scale_last_sample_us_;
    sample->filtered_weight_cg = scale_last_filtered_weight_cg_;
    sample->reported_flow_cg_s = scale_last_reported_flow_cg_s_;
}

void BrewCupMetrics::reset_scale_policy() {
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

void BrewCupMetrics::advance_scale_flow_epoch() {
    ++scale_flow_epoch_;
    if (scale_flow_epoch_ == 0) scale_flow_epoch_ = 1;
    scale_last_reported_flow_valid_ = 0;
}

coffee_shot_scale_metrics_t BrewCupMetrics::scale_metrics_snapshot(
    uint8_t tail_reason, bool has_tail_reason) const {
    coffee_shot_scale_metrics_t result = scale_metrics_;
    result.has_scale_tail_reason = has_tail_reason ? 1 : 0;
    result.scale_tail_reason = has_tail_reason ? tail_reason :
        COFFEE_SHOT_SCALE_TAIL_NONE;
    result.scale_quality_flags = scale_quality_flags_;
    return result;
}

void BrewCupMetrics::observe_prebrew_scale(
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

bool BrewCupMetrics::compute_scale_baseline(uint64_t at_us) {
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

void BrewCupMetrics::invalidate_scale_derivation(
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

void BrewCupMetrics::process_scale_sample(
    const coffee_shot_scale_event_t &event, bool tail_sample, Update &update) {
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
            update.sample_quality = gap.reason;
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
            update.sample_quality = gap.reason;
        } else if (scale_last_filtered_weight_cg_ -
                       event.filtered_weight_cg > kScaleDiscontinuityFallCg) {
            coffee_shot_scale_event_t discontinuity = event;
            discontinuity.kind = COFFEE_SHOT_SCALE_QUALITY;
            discontinuity.reason = COFFEE_SHOT_SCALE_REASON_DISCONTINUITY;
            discontinuity.quality_flags =
                COFFEE_SHOT_SCALE_QUALITY_DISCONTINUITY;
            discontinuity.count = 1;
            invalidate_scale_derivation(discontinuity);
            update.sample_quality = discontinuity.reason;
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
                update.tail_reason = COFFEE_SHOT_SCALE_TAIL_STABLE;
            }
        }
    }
    if (onset_changed) update.metrics_us = event.received_us;
}
