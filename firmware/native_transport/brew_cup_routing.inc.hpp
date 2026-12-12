void BrewCupMetrics::observe(
    const coffee_shot_scale_event_t &event, Update &update) {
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
    if (active_ && event.received_us < current_start_.start_monotonic_us) {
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
                update.metrics_us = current_start_.start_monotonic_us;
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
            update.metrics_us = event.received_us;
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
                    update.device_changed = true;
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
                update.record = true;
            }
            return;
        }
        if (stream_lost) {
            if (current_scale_eligible_)
                update.record = true;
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
                    update.device_changed = true;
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
                    update.generation_changed = true;
                    update.metrics_us = event.received_us;
                    previous_scale_generation_ = scale_generation_;
                    scale_generation_ = event.generation;
                    scale_generation_change_us_ = event.received_us;
                }
            }
            scale_sample_seen_ = 1;
            update.record = true;
            if (!shot_start_tare_id_) process_scale_sample(event, false, update);
            return;
        }
        update.record = true;
        if (event.reason == COFFEE_SHOT_SCALE_REASON_TARE_VERIFIED &&
            shot_start_tare_id_ != 0 && event.request_id == shot_start_tare_id_ &&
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
            update.metrics_us = event.received_us;
        }
        return;
    }

    if (tail_active_ && event.received_us >= machine_end_us_) {
        if (event.received_us > tail_deadline_us_) {
            update.tail_reason = COFFEE_SHOT_SCALE_TAIL_TIMEOUT;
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
                update.generation_changed = true;
                update.metrics_us = event.received_us;
            }
            update.record = true;
            process_scale_sample(event, true, update);
        } else {
            if (policy_boundary) {
                invalidate_scale_derivation(event);
                update.metrics_us = event.received_us;
            }
            update.record = true;
        }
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
