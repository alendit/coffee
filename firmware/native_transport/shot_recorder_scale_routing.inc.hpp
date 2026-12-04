void CoffeeShotRecorder::capture_completed_summary(uint64_t at_us) {
    if (current_start_.id[0] == '\0') return;
    memset(&completed_summary_, 0, sizeof(completed_summary_));
    ++completed_sequence_;
    if (completed_sequence_ == 0) ++completed_sequence_;
    completed_summary_.available = 1;
    completed_summary_.terminal_status = current_terminal_status_;
    completed_summary_.scale_tail_reason = tail_reason_;
    completed_summary_.has_final_yield = scale_metrics_.has_final_yield;
    completed_summary_.sequence = completed_sequence_;
    completed_summary_.quality_flags = current_quality_flags_;
    completed_summary_.scale_quality_flags = scale_quality_flags_;
    completed_summary_.scale_generation = scale_generation_;
    completed_summary_.scale_address_type = scale_address_type_;
    memcpy(completed_summary_.scale_address, scale_address_,
           sizeof(completed_summary_.scale_address));
    completed_summary_.machine_end_us = machine_end_us_;
    completed_summary_.tail_end_us = scale_metrics_.has_scale_tail_end ?
        scale_metrics_.scale_tail_end_us : at_us;
    completed_summary_.final_yield_cg = scale_metrics_.has_final_yield ?
        scale_metrics_.final_yield_cg : 0;
    coffee_text_copy(completed_summary_.shot_id, sizeof(completed_summary_.shot_id),
        current_start_.id);
    completed_summary_.recipe_identity_hash =
        current_recipe_identity_hash_;
    completed_summary_.recipe_revision = current_start_.recipe_revision;
    completed_summary_.preinfusion = current_preinfusion_;
    completed_summary_.review = review_stats_;
}

void CoffeeShotRecorder::live_summary(
    coffee_shot_live_summary_t *summary) const {
    if (summary == nullptr) return;
    memset(summary, 0, sizeof(*summary));
    summary->completed = completed_summary_;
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
    summary->review = review_stats_;
}

void CoffeeShotRecorder::stop_input_scale_sample(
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

void CoffeeShotRecorder::uart_run_boundary(uint64_t at_us) {
    if (active_ || tail_active_) {
        transport_gap(at_us, COFFEE_SHOT_QUALITY_TELEMETRY_GAP |
            COFFEE_SHOT_QUALITY_HEAT_LOSS |
            COFFEE_SHOT_QUALITY_HEAT_UNKNOWN_ALL);
    } else {
        reset_output_parser();
    }
    active_ = 0;
    tail_active_ = 0;
    current_persistence_frozen_ = 1;
    machine_state_known_ = 0;
    machine_brew_running_ = 0;
    last_machine_event_us_ = 0;
    prebrew_count_ = 0;
    prebrew_invalidated_ = 0;
    last_selected_scale_us_ = 0;
    scale_last_reported_flow_cg_s_ = 0;
    memset(last_selected_scale_address_, 0,
           sizeof(last_selected_scale_address_));
    reset_scale_policy();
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
    const bool selection = event.kind == COFFEE_SHOT_SCALE_QUALITY &&
        event.reason == COFFEE_SHOT_SCALE_REASON_DEVICE_SELECTION;
    const bool stream_ready = event.kind == COFFEE_SHOT_SCALE_QUALITY &&
        event.reason == COFFEE_SHOT_SCALE_REASON_STREAM_READY;
    const bool stream_lost = event.kind == COFFEE_SHOT_SCALE_QUALITY &&
        (event.reason == COFFEE_SHOT_SCALE_REASON_DISCONNECT ||
         event.reason == COFFEE_SHOT_SCALE_REASON_HOST_FAILURE);
    const bool flow_epoch_boundary = event.kind == COFFEE_SHOT_SCALE_QUALITY &&
        (event.reason == COFFEE_SHOT_SCALE_REASON_TARE_REQUEST ||
         event.reason == COFFEE_SHOT_SCALE_REASON_TARE_TRANSPORT_COMPLETE ||
         event.reason == COFFEE_SHOT_SCALE_REASON_TARE_VERIFIED);
    const bool policy_boundary = event.kind == COFFEE_SHOT_SCALE_QUALITY &&
        (event.reason == COFFEE_SHOT_SCALE_REASON_MALFORMED ||
         event.reason == COFFEE_SHOT_SCALE_REASON_STALE_GENERATION ||
         event.reason == COFFEE_SHOT_SCALE_REASON_HANDOFF_LOSS ||
         event.reason == COFFEE_SHOT_SCALE_REASON_CALLBACK_LOSS ||
         event.reason == COFFEE_SHOT_SCALE_REASON_DISCONNECT ||
         event.reason == COFFEE_SHOT_SCALE_REASON_HOST_FAILURE ||
         event.reason == COFFEE_SHOT_SCALE_REASON_DEVICE_SELECTION ||
         event.reason == COFFEE_SHOT_SCALE_REASON_TARE_SUBMITTED ||
         event.reason == COFFEE_SHOT_SCALE_REASON_TARE_UNKNOWN ||
         event.reason == COFFEE_SHOT_SCALE_REASON_INGRESS_LOSS ||
         event.reason == COFFEE_SHOT_SCALE_REASON_GENERATION_CHANGE ||
         event.reason == COFFEE_SHOT_SCALE_REASON_DISCONTINUITY ||
         event.reason == COFFEE_SHOT_SCALE_REASON_GAP);
    const bool loss_range = event.kind == COFFEE_SHOT_SCALE_QUALITY &&
        event.loss_first_us != 0 && event.loss_last_us >= event.loss_first_us &&
        (event.reason == COFFEE_SHOT_SCALE_REASON_HANDOFF_LOSS ||
         event.reason == COFFEE_SHOT_SCALE_REASON_CALLBACK_LOSS ||
         event.reason == COFFEE_SHOT_SCALE_REASON_INGRESS_LOSS);
    if (loss_range) {
        route_scale_loss_range(event);
        return;
    }

    if (active_ && event.received_us < current_start_.start_monotonic_us) {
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
        // A late manager delivery can describe state immediately before this
        // shot. Use it to correct initial eligibility, but never persist an
        // out-of-interval row or let an older shot mutate this shot's state.
        if (selection) {
            const bool changed = !selected_scale_device_known_ ||
                !same_scale_device(selected_scale_address_type_,
                    selected_scale_address_, event.address_type, event.address);
            if (changed) scale_stream_ready_ = 0;
            prebrew_count_ = 0;
            prebrew_invalidated_ = 0;
            last_selected_scale_us_ = 0;
            scale_last_reported_flow_cg_s_ = 0;
            scale_last_reported_flow_valid_ = 0;
            selected_scale_device_known_ = 1;
            selected_scale_address_type_ = event.address_type;
            memcpy(selected_scale_address_, event.address,
                   sizeof(selected_scale_address_));
            if (!scale_sample_seen_ && current_scale_eligible_) {
                scale_address_type_ = event.address_type;
                memcpy(scale_address_, event.address, sizeof(scale_address_));
                scale_device_known_ = 1;
                current_scale_eligible_ = scale_stream_ready_ != 0;
            }
        } else if (stream_ready) {
            scale_stream_ready_ = 1;
            if (!selected_scale_device_known_) {
                selected_scale_device_known_ = 1;
                selected_scale_address_type_ = event.address_type;
                memcpy(selected_scale_address_, event.address,
                       sizeof(selected_scale_address_));
            }
            if (!scale_sample_seen_ && current_scale_eligible_) {
                if (!scale_device_known_) {
                    scale_address_type_ = event.address_type;
                    memcpy(scale_address_, event.address, sizeof(scale_address_));
                    scale_device_known_ = 1;
                }
                current_scale_eligible_ = selected_scale_device_known_ &&
                    same_scale_device(selected_scale_address_type_,
                        selected_scale_address_, event.address_type,
                        event.address);
            }
        } else if (stream_lost) {
            scale_stream_ready_ = 0;
            prebrew_count_ = 0;
            prebrew_invalidated_ = 1;
            last_selected_scale_us_ = 0;
            scale_last_reported_flow_cg_s_ = 0;
            scale_last_reported_flow_valid_ = 0;
            if (!scale_sample_seen_) current_scale_eligible_ = 0;
        } else if (policy_boundary) {
            prebrew_count_ = 0;
            prebrew_invalidated_ = 1;
        }
        if (event.kind == COFFEE_SHOT_SCALE_SAMPLE) {
            observe_prebrew_scale(event);
            if (!scale_baseline_valid_ && !scale_seen_without_baseline_ &&
                compute_scale_baseline(current_start_.start_monotonic_us)) {
                scale_baseline_valid_ = 1;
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
                emit_scale_update(current_start_.start_monotonic_us);
            }
        }
        return;
    }

    if (selection) {
        const bool changed = !selected_scale_device_known_ ||
            !same_scale_device(selected_scale_address_type_,
                               selected_scale_address_, event.address_type,
                               event.address);
        if (changed) scale_stream_ready_ = 0;
        selected_scale_device_known_ = 1;
        selected_scale_address_type_ = event.address_type;
        memcpy(selected_scale_address_, event.address,
               sizeof(selected_scale_address_));
        if (active_) {
            prebrew_count_ = 0;
            prebrew_invalidated_ = 0;
            last_selected_scale_us_ = 0;
            scale_last_reported_flow_cg_s_ = 0;
            scale_last_reported_flow_valid_ = 0;
        }
    }
    if (stream_ready) {
        scale_stream_ready_ = 1;
        if (!selected_scale_device_known_) {
            selected_scale_device_known_ = 1;
            selected_scale_address_type_ = event.address_type;
            memcpy(selected_scale_address_, event.address,
                   sizeof(selected_scale_address_));
        }
    } else if (stream_lost) {
        scale_stream_ready_ = 0;
    }

    if (!active_ && !tail_active_) {
        if (selection) {
            prebrew_count_ = 0;
            prebrew_invalidated_ = 0;
            last_selected_scale_us_ = 0;
            scale_last_reported_flow_cg_s_ = 0;
            scale_last_reported_flow_valid_ = 0;
        } else if (stream_lost || policy_boundary) {
            prebrew_count_ = 0;
            prebrew_invalidated_ = 1;
            if (stream_lost) {
                last_selected_scale_us_ = 0;
                scale_last_reported_flow_cg_s_ = 0;
                scale_last_reported_flow_valid_ = 0;
            }
        }
    }

    if (active_ && event.received_us >= current_start_.start_monotonic_us) {
        if (flow_epoch_boundary) {
            advance_scale_flow_epoch();
            scale_last_reported_flow_cg_s_ = 0;
        }
        if (policy_boundary && !(selection && event.received_us ==
                current_start_.start_monotonic_us && !scale_sample_seen_)) {
            if (event.reason == COFFEE_SHOT_SCALE_REASON_TARE_SUBMITTED &&
                event.detail_status == COFFEE_SHOT_SCALE_TARE_AT_SHOT_START &&
                current_scale_eligible_ && scale_complete_ &&
                !scale_onset_confirmed_ && scale_device_known_ &&
                same_scale_device(scale_address_type_, scale_address_,
                                  event.address_type, event.address)) {
                shot_start_tare_id_ = event.request_id;
                scale_baseline_valid_ = 0;
                scale_onset_prefix_valid_ = 0;
                scale_metrics_.has_scale_baseline = 0;
                scale_metrics_.has_last_weight_delta = 0;
                scale_last_sample_us_ = 0;
                onset_candidate_count_ = 0;
            } else {
                invalidate_scale_derivation(event);
            }
            emit_scale_update(event.received_us);
        }
        if (selection) {
            if (event.received_us == current_start_.start_monotonic_us &&
                !scale_sample_seen_) {
                scale_address_type_ = event.address_type;
                memcpy(scale_address_, event.address, sizeof(scale_address_));
                scale_device_known_ = 1;
                scale_device_changed_ = 0;
                scale_device_change_us_ = 0;
                current_scale_eligible_ = scale_stream_ready_ != 0;
                return;
            }
            if (!current_scale_eligible_) return;
            if (!scale_device_known_ ||
                !same_scale_device(scale_address_type_, scale_address_,
                                   event.address_type, event.address)) {
                if (!scale_device_changed_) {
                    record_scale_device_change(event, current_start_,
                                               &current_sequence_);
                }
                scale_device_changed_ = 1;
                if (scale_device_change_us_ == 0 ||
                    event.received_us < scale_device_change_us_)
                    scale_device_change_us_ = event.received_us;
            }
            return;
        }
        if (stream_ready) {
            if (current_scale_eligible_ &&
                (!scale_device_known_ ||
                 same_scale_device(scale_address_type_, scale_address_,
                                   event.address_type, event.address))) {
                (void)emit_scale_event(current_start_, &current_sequence_, event);
            }
            return;
        }
        if (stream_lost) {
            if (current_scale_eligible_)
                (void)emit_scale_event(current_start_, &current_sequence_, event);
            return;
        }
        if (event.kind == COFFEE_SHOT_SCALE_SAMPLE) {
            if (!current_scale_eligible_) return;
            if (!scale_device_known_) {
                scale_device_known_ = 1;
                scale_address_type_ = event.address_type;
                memcpy(scale_address_, event.address, sizeof(scale_address_));
            } else if (!same_scale_device(scale_address_type_, scale_address_,
                                          event.address_type, event.address)) {
                if (!scale_device_changed_) {
                    record_scale_device_change(event, current_start_,
                                               &current_sequence_);
                    scale_device_change_us_ = event.received_us;
                }
                scale_device_changed_ = 1;
                return;
            }
            if (scale_device_changed_ &&
                event.received_us >= scale_device_change_us_) return;
            if (!scale_generation_known_) {
                scale_generation_known_ = 1;
                scale_generation_ = event.generation;
            } else if (event.generation != scale_generation_) {
                const bool late_previous = event.generation ==
                    previous_scale_generation_ &&
                    event.received_us < scale_generation_change_us_;
                if (!late_previous) {
                    coffee_shot_scale_event_t gap = event;
                    gap.kind = COFFEE_SHOT_SCALE_QUALITY;
                    gap.reason = COFFEE_SHOT_SCALE_REASON_GENERATION_CHANGE;
                    gap.quality_flags = COFFEE_SHOT_SCALE_QUALITY_GENERATION_GAP;
                    gap.count = 1;
                    invalidate_scale_derivation(gap);
                    if (!emit_scale_event(current_start_, &current_sequence_, gap))
                        return;
                    emit_scale_update(event.received_us);
                    previous_scale_generation_ = scale_generation_;
                    scale_generation_ = event.generation;
                    scale_generation_change_us_ = event.received_us;
                }
            }
            scale_sample_seen_ = 1;
            if (emit_scale_event(current_start_, &current_sequence_, event) &&
                shot_start_tare_id_ == 0)
                process_scale_sample(event, false);
        } else if (emit_scale_event(current_start_, &current_sequence_, event) &&
                   event.reason == COFFEE_SHOT_SCALE_REASON_TARE_VERIFIED &&
                   shot_start_tare_id_ != 0 &&
                   event.request_id == shot_start_tare_id_ &&
                   (!scale_generation_known_ || event.generation == scale_generation_) &&
                   same_scale_device(scale_address_type_, scale_address_,
                                     event.address_type, event.address)) {
            shot_start_tare_id_ = 0;
            scale_baseline_valid_ = 1;
            scale_onset_prefix_valid_ = 1;
            scale_shot_epoch_ = scale_flow_epoch_;
            scale_metrics_.has_scale_baseline = 1;
            scale_metrics_.scale_baseline_weight_cg = 0;
            scale_metrics_.scale_baseline_start_us = event.received_us;
            scale_metrics_.scale_baseline_end_us = event.received_us;
            emit_scale_update(event.received_us);
        }
        return;
    }

    if (tail_active_ && event.received_us >= machine_end_us_) {
        if (event.received_us > tail_deadline_us_) {
            close_scale_tail(tail_deadline_us_,
                COFFEE_SHOT_SCALE_TAIL_TIMEOUT, false);
            return;
        }
        if (event.kind == COFFEE_SHOT_SCALE_SAMPLE) {
            if (!current_scale_eligible_ || scale_device_changed_ ||
                !scale_device_known_ ||
                !same_scale_device(scale_address_type_, scale_address_,
                                  event.address_type, event.address)) {
                if (selected_scale_device_known_ && scale_stream_ready_ &&
                    same_scale_device(selected_scale_address_type_,
                        selected_scale_address_, event.address_type,
                        event.address))
                    observe_prebrew_scale(event);
                return;
            }
            if (scale_last_generation_known_ &&
                event.generation != scale_last_generation_) {
                coffee_shot_scale_event_t gap = event;
                gap.kind = COFFEE_SHOT_SCALE_QUALITY;
                gap.reason = COFFEE_SHOT_SCALE_REASON_GENERATION_CHANGE;
                gap.quality_flags = COFFEE_SHOT_SCALE_QUALITY_GENERATION_GAP;
                gap.count = 1;
                invalidate_scale_derivation(gap);
                (void)emit_scale_event(current_start_, &current_sequence_, gap);
                emit_scale_update(event.received_us);
            }
            if (emit_scale_event(current_start_, &current_sequence_, event))
                process_scale_sample(event, true);
        } else {
            if (policy_boundary) {
                invalidate_scale_derivation(event);
                emit_scale_update(event.received_us);
            }
            (void)emit_scale_event(current_start_, &current_sequence_, event);
        }
        return;
    }

    RecentSpan *span = find_recent(event.received_us);
    if (span != nullptr) {
        route_recent_scale_event(span, event);
        return;
    }

    if (!active_ && selection) {
        prebrew_count_ = 0;
        prebrew_invalidated_ = 0;
        selected_scale_device_known_ = 1;
        selected_scale_address_type_ = event.address_type;
        memcpy(selected_scale_address_, event.address,
               sizeof(selected_scale_address_));
    }
    if (!active_ && !tail_active_ && event.kind == COFFEE_SHOT_SCALE_SAMPLE)
        observe_prebrew_scale(event);
}

void CoffeeShotRecorder::route_scale_loss_range(
    const coffee_shot_scale_event_t &event) {
    for (size_t i = 0; i < COFFEE_SHOT_RECENT_SPANS; ++i) {
        RecentSpan *span = &recent_[i];
        const bool current_open_tail = tail_active_ &&
            strcmp(span->start.id, current_start_.id) == 0 &&
            span->tail_reason == COFFEE_SHOT_SCALE_TAIL_OPEN;
        const uint64_t span_end_us = current_open_tail ? tail_deadline_us_ :
            span->end_us;
        if (!span->valid || event.loss_first_us > span_end_us ||
            event.loss_last_us < span->start.start_monotonic_us ||
            !span->scale_eligible) continue;
        coffee_shot_scale_event_t copy = event;
        copy.received_us = event.loss_first_us < span->start.start_monotonic_us ?
            span->start.start_monotonic_us : event.loss_first_us;
        if (current_open_tail) {
            invalidate_scale_derivation(copy);
            if (emit_scale_event(current_start_, &current_sequence_, copy))
                emit_scale_update(copy.received_us);
            span->last_sequence = current_sequence_;
            span->scale_quality_flags = scale_quality_flags_;
            span->scale_metrics = scale_metrics_;
            span->scale_onset_prefix_valid = scale_onset_prefix_valid_;
            span->scale_onset_confirmed = scale_onset_confirmed_;
            span->scale_complete = scale_complete_;
            span->scale_baseline_valid = scale_baseline_valid_;
            span->onset_candidate_count = onset_candidate_count_;
            span->onset_candidate_start_us = onset_candidate_start_us_;
            span->onset_candidate_last_us = onset_candidate_last_us_;
            span->scale_last_sample_us = scale_last_sample_us_;
            span->scale_last_filtered_weight_cg =
                scale_last_filtered_weight_cg_;
        } else {
            route_recent_scale_event(span, copy);
        }
    }
    if (active_ && current_scale_eligible_ &&
        event.loss_last_us >= current_start_.start_monotonic_us) {
        coffee_shot_scale_event_t copy = event;
        copy.received_us = event.loss_first_us < current_start_.start_monotonic_us ?
            current_start_.start_monotonic_us : event.loss_first_us;
        if (copy.received_us <= event.loss_last_us) {
            invalidate_scale_derivation(event);
            (void)emit_scale_event(current_start_, &current_sequence_, copy);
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
        loss.generation = scale_generation_;
        if (scale_device_known_) {
            loss.address_type = scale_address_type_;
            memcpy(loss.address, scale_address_, sizeof(loss.address));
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
