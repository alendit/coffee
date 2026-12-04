CoffeeShotRecorder::CoffeeShotRecorder()
    : emit_(nullptr), emit_context_(nullptr), make_start_(nullptr),
      start_context_(nullptr), current_recipe_identity_hash_(0),
      current_sequence_(0),
      sample_interval_start_us_(0), last_closed_end_us_(0), latest_cycle_us_(0),
      signed_temperature_sum_milli_c_(0),
      signed_display_offset_sum_milli_c_(0), cycle_count_(0),
      temperature_observations_(0), sample_index_(0), machine_state_known_(0),
      machine_brew_running_(0), owner_managed_(0),
      native_request_pending_(0), native_request_us_(0),
      native_admission_us_(0),
      current_terminal_status_(0), thermal_trace_index_(0),
      thermal_lost_(0), thermal_recovery_deadline_us_(0),
      thermal_trace_active_(0), thermal_recovery_active_(0),
      thermal_loading_active_(0), thermal_context_emitted_(0),
      thermal_request_context_frozen_(0),
      thermal_pre_context_head_(0), thermal_pre_context_count_(0),
      thermal_close_next_(0), active_(0), blocked_(0),
      all_heat_unknown_(0), current_quality_flags_(0),
      pending_count_(0), recent_next_(0), pending_scale_count_(0),
      pending_pressure_count_(0), pending_pressure_high_water_(0),
      pending_pressure_dropped_(0),
      selected_scale_address_type_(0), selected_scale_device_known_(0),
      scale_stream_ready_(0),
      scale_address_type_(0), scale_device_known_(0),
      current_scale_eligible_(0),
      scale_device_changed_(0), scale_sample_seen_(0),
      scale_device_change_us_(0), scale_generation_(0),
      previous_scale_generation_(0), scale_generation_known_(0),
      scale_generation_change_us_(0),
      pending_scale_high_water_(0), pending_scale_dropped_(0),
      pending_scale_unreported_(0),
      pending_scale_drop_first_us_(0), pending_scale_drop_last_us_(0),
      last_machine_event_us_(0), prebrew_count_(0), prebrew_invalidated_(0),
      tail_window_count_(0),
      tail_window_next_(0), scale_baseline_valid_(0),
      scale_onset_prefix_valid_(0), scale_onset_confirmed_(0),
      scale_complete_(0), scale_seen_without_baseline_(0), tail_active_(0),
      current_persistence_frozen_(0),
      tail_reason_(COFFEE_SHOT_SCALE_TAIL_NONE), onset_candidate_count_(0),
      scale_last_generation_known_(0), scale_quality_flags_(0),
      scale_last_generation_(0), scale_last_sequence_(0),
      onset_candidate_start_us_(0),
      onset_candidate_last_us_(0), scale_last_sample_us_(0),
      scale_last_filtered_weight_cg_(0), scale_last_reported_flow_cg_s_(0),
      scale_flow_epoch_(0), scale_last_flow_epoch_(0), scale_shot_epoch_(0),
      scale_cup_onset_epoch_(0),
      scale_last_reported_flow_valid_(0),
      last_selected_scale_us_(0),
      last_selected_scale_address_type_(0),
      machine_end_us_(0), tail_deadline_us_(0), completed_sequence_(0),
      output_length_(0) {
    memset(&current_start_, 0, sizeof(current_start_));
    memset(&thermal_start_, 0, sizeof(thermal_start_));
    memset(thermal_pre_context_, 0, sizeof(thermal_pre_context_));
    memset(thermal_closes_, 0, sizeof(thermal_closes_));
    memset(&current_preinfusion_, 0, sizeof(current_preinfusion_));
    memset(&completed_summary_, 0, sizeof(completed_summary_));
    memset(&review_stats_, 0, sizeof(review_stats_));
    memset(pending_, 0, sizeof(pending_));
    memset(recent_, 0, sizeof(recent_));
    memset(pending_scale_, 0, sizeof(pending_scale_));
    memset(pending_pressure_, 0, sizeof(pending_pressure_));
    memset(prebrew_, 0, sizeof(prebrew_));
    memset(tail_window_, 0, sizeof(tail_window_));
    memset(&scale_metrics_, 0, sizeof(scale_metrics_));
    memset(selected_scale_address_, 0, sizeof(selected_scale_address_));
    memset(scale_address_, 0, sizeof(scale_address_));
    memset(last_selected_scale_address_, 0,
           sizeof(last_selected_scale_address_));
    memset(output_bytes_, 0, sizeof(output_bytes_));
    memset(output_times_, 0, sizeof(output_times_));
}

void CoffeeShotRecorder::configure(coffee_shot_emit_fn emit,
                                   void *emit_context,
                                   coffee_shot_start_fn make_start,
                                   void *start_context) {
    emit_ = emit;
    emit_context_ = emit_context;
    make_start_ = make_start;
    start_context_ = start_context;
}

void CoffeeShotRecorder::native_request(uint64_t at_us,
                                       const char *provisional_shot_id,
                                       const coffee_shot_start_t *provisional_start) {
    if (at_us == 0 || blocked_ || active_) return;
    if (native_request_pending_ && native_request_us_ == at_us &&
        owns_native_lifecycle(provisional_shot_id)) return;
    if (thermal_recovery_active_)
        close_thermal(at_us, COFFEE_SHOT_THERMAL_CLOSE_NEW_SHOT);
    flush_thermal_closes();
    owner_managed_ = 1;
    native_request_pending_ = 1;
    native_request_us_ = at_us;
    native_admission_us_ = 0;
    memset(&thermal_start_, 0, sizeof(thermal_start_));
    if (provisional_start != nullptr) thermal_start_ = *provisional_start;
    if (provisional_shot_id != nullptr &&
        strnlen(provisional_shot_id, sizeof(thermal_start_.id)) <
            sizeof(thermal_start_.id)) {
        coffee_text_copy(thermal_start_.id, sizeof(thermal_start_.id),
            provisional_shot_id);
        thermal_start_.requested_monotonic_us = at_us;
        thermal_start_.admission_monotonic_us = at_us;
        thermal_start_.start_monotonic_us = at_us;
    }
    thermal_loading_active_ = 0;
    thermal_context_emitted_ = 0;
    thermal_request_context_frozen_ = 1;
}

void CoffeeShotRecorder::native_admission(uint64_t at_us) {
    if (!native_request_pending_ || at_us < native_request_us_ || at_us == native_admission_us_) return;
    native_admission_us_ = at_us;
    if (thermal_start_.id[0] != '\0') {
        thermal_start_.admission_monotonic_us = at_us;
        /* Loading events precede an unknown actual pump timestamp. The
         * provisional start bound keeps the existing event validator strict
         * without inventing an actual-start time. START later carries the
         * actual pump timestamp under this same identity. */
        thermal_start_.start_monotonic_us = static_cast<uint64_t>(INT64_MAX);
        emit_thermal_pre_context(at_us);
        thermal_loading_active_ = 1;
        thermal_trace_active_ = 1;
        thermal_context_emitted_ = 1;
    }
    thermal_request_context_frozen_ = 0;
}

void CoffeeShotRecorder::native_start(uint64_t at_us) {
    if (at_us == 0 || blocked_ || active_ || !native_request_pending_) return;
    if (at_us < native_request_us_) {
        native_cancel(at_us);
        return;
    }
    if (at_us != 0) flush_pending_scale(at_us - 1U);
    if (tail_active_)
        close_scale_tail(at_us, COFFEE_SHOT_SCALE_TAIL_NEW_BREW, false);
    (void)start_shot(at_us);
}

void CoffeeShotRecorder::native_normal_brew_start(uint64_t at_us) {
    if (!active_ || at_us == 0 ||
        at_us < current_start_.start_monotonic_us) return;
    current_preinfusion_.has_normal_brew_start_us = 1;
    current_preinfusion_.normal_brew_start_us = at_us;
}

void CoffeeShotRecorder::native_stop(uint64_t at_us, uint8_t status,
                                     uint8_t thermal_close_reason) {
    if (!active_ || blocked_) {
        native_cancel(at_us);
        return;
    }
    const bool native_owner = owner_managed_ != 0;
    (void)finish_shot(at_us, status, thermal_close_reason);
    if (!native_owner || active_) return;
    thermal_start_ = current_start_;
    thermal_trace_active_ = 1;
    if (thermal_close_reason == COFFEE_SHOT_THERMAL_CLOSE_NONE) {
        thermal_recovery_active_ = 1;
        thermal_recovery_deadline_us_ = at_us >
            kMaximumSqliteTime - COFFEE_SHOT_THERMAL_RECOVERY_US ?
            kMaximumSqliteTime : at_us + COFFEE_SHOT_THERMAL_RECOVERY_US;
    } else {
        close_thermal(at_us, thermal_close_reason);
        flush_thermal_closes();
    }
}

void CoffeeShotRecorder::native_cancel(uint64_t at_us) {
    if (active_) return;
    if (thermal_context_emitted_ && thermal_start_.id[0] != '\0' &&
        at_us >= native_request_us_) {
        coffee_shot_event_t discard = {};
        discard.type = COFFEE_SHOT_EVENT_DISCARD;
        discard.event_at_us = at_us;
        discard.start = thermal_start_;
        discard.start.start_monotonic_us = at_us;
        uint32_t ignored_generation = 0;
        if (emit_ != nullptr)
            (void)emit_(emit_context_, &discard, &ignored_generation);
    }
    native_request_pending_ = 0;
    native_request_us_ = 0;
    native_admission_us_ = 0;
    thermal_loading_active_ = 0;
    thermal_trace_active_ = 0;
    thermal_context_emitted_ = 0;
    thermal_request_context_frozen_ = 0;
    memset(&thermal_start_, 0, sizeof(thermal_start_));
}

void CoffeeShotRecorder::native_close_thermal_recovery(uint64_t at_us,
                                                        uint8_t reason) {
    if (active_ || blocked_ || !thermal_recovery_active_) return;
    close_thermal(at_us, reason);
    flush_thermal_closes();
}
