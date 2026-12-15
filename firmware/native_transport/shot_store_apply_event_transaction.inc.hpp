namespace {

int begin_pending_transaction(coffee_shot_store_t *store,
                              ShotAdmissionState *state) {
    if (state == nullptr) return SQLITE_MISUSE;
    if (state->transaction_batch != 0) return SQLITE_OK;
    const int rc = exec_sql(store, "BEGIN", "begin TEMP shot readings");
    if (rc == SQLITE_OK) state->transaction_batch = 1;
    return rc;
}

static bool valid_pressure_event(const coffee_shot_event_t *event) {
    const coffee_pressure_event_t &pressure = event->pressure;
    const bool invalid_loss_range =
        ((pressure.loss_first_us == 0) != (pressure.loss_last_us == 0)) ||
        (pressure.loss_first_us != 0 &&
         pressure.loss_last_us < pressure.loss_first_us);
    const bool invalid_sample =
        pressure.kind == COFFEE_PRESSURE_EVENT_SAMPLE &&
        (pressure.reason != COFFEE_PRESSURE_REASON_NONE ||
         !pressure.has_sample || pressure.sequence == 0 ||
         pressure.calibration_version == 0 ||
         (pressure.pressure_valid && !pressure.has_filtered_pressure) ||
         (!pressure.pressure_valid && pressure.has_filtered_pressure));
    const bool invalid_quality =
        pressure.kind == COFFEE_PRESSURE_EVENT_QUALITY &&
        (pressure.reason == COFFEE_PRESSURE_REASON_NONE ||
         pressure.reason > COFFEE_PRESSURE_REASON_RECORDER_OVERFLOW ||
         pressure.count == 0 || pressure.has_sample ||
         pressure.pressure_valid || pressure.has_filtered_pressure);
    const bool invalid_i2c = pressure.i2c_operation == COFFEE_PRESSURE_I2C_NONE ?
        pressure.i2c_error_code != 0 :
        pressure.reason != COFFEE_PRESSURE_REASON_I2C_ERROR ||
        pressure.i2c_operation > COFFEE_PRESSURE_I2C_READ || pressure.i2c_error_code == 0;
    return !((pressure.kind != COFFEE_PRESSURE_EVENT_SAMPLE &&
         pressure.kind != COFFEE_PRESSURE_EVENT_QUALITY) ||
        pressure.received_us != event->event_at_us ||
        pressure.received_us == 0 || pressure.received_us > INT64_MAX ||
        invalid_sample || invalid_quality || invalid_loss_range || invalid_i2c);
}

static bool valid_scale_event(const coffee_shot_event_t *event) {
    const coffee_shot_scale_event_t &scale = event->scale;
    const bool loss_reason =
        scale.reason == COFFEE_SHOT_SCALE_REASON_HANDOFF_LOSS ||
        scale.reason == COFFEE_SHOT_SCALE_REASON_CALLBACK_LOSS ||
        scale.reason == COFFEE_SHOT_SCALE_REASON_INGRESS_LOSS;
    const bool invalid_loss_range =
        ((scale.loss_first_us == 0) != (scale.loss_last_us == 0)) ||
        (scale.loss_first_us != 0 &&
         (scale.loss_last_us < scale.loss_first_us || !loss_reason));
    const bool invalid_sample =
        scale.kind == COFFEE_SHOT_SCALE_SAMPLE &&
        (scale.reason != COFFEE_SHOT_SCALE_REASON_NONE ||
         scale.quality_flags != 0 || scale.count != 0 ||
         scale.request_id != 0 || scale.battery_percent > 100 ||
         scale.loss_first_us != 0 || scale.loss_last_us != 0);
    const bool invalid_quality =
        scale.kind == COFFEE_SHOT_SCALE_QUALITY &&
        (scale.reason == COFFEE_SHOT_SCALE_REASON_NONE ||
         scale.reason > COFFEE_SHOT_SCALE_REASON_GAP ||
         scale.count == 0 ||
         (scale.reason != COFFEE_SHOT_SCALE_REASON_STREAM_READY &&
          scale.reason != COFFEE_SHOT_SCALE_REASON_TARE_REQUEST &&
          scale.quality_flags == 0));
    return !((scale.kind != COFFEE_SHOT_SCALE_SAMPLE &&
         scale.kind != COFFEE_SHOT_SCALE_QUALITY) ||
        scale.received_us != event->event_at_us ||
        scale.address_type > 1 || scale.received_us == 0 ||
        invalid_sample || invalid_quality || invalid_loss_range);
}

static bool observation_in_shot(const ShotAdmissionState &state, uint64_t at_us) {
    const coffee_shot_scale_metrics_t &scale = state.scale_metrics;
    return at_us >= state.start.start_monotonic_us &&
        (!state.has_end ? state.status != COFFEE_SHOT_INTERRUPTED :
         at_us <= state.end_us ||
         (scale.has_scale_tail_reason &&
          scale.scale_tail_reason == COFFEE_SHOT_SCALE_TAIL_OPEN) ||
         (scale.has_scale_tail_end && at_us <= scale.scale_tail_end_us));
}

static int apply_scale_summary(coffee_shot_store_t *store,
                               ShotAdmissionState &state,
                               const coffee_shot_event_t *event,
                               uint32_t gap_flags) {
    const coffee_shot_scale_metrics_t &metrics = event->scale_metrics;
    if ((metrics.has_scale_tail_reason &&
         metrics.scale_tail_reason > COFFEE_SHOT_SCALE_TAIL_STORAGE_LOSS) ||
        (metrics.has_scale_tail_end && !metrics.has_scale_tail_reason) ||
        (metrics.has_final_yield && !metrics.has_scale_tail_end) ||
        (metrics.has_cup_duration && !metrics.has_cup_onset))
        return SQLITE_MISUSE;

    const auto &previous = state.scale_metrics;
    const uint8_t previous_reason = previous.has_scale_tail_reason ?
        previous.scale_tail_reason : static_cast<uint8_t>(COFFEE_SHOT_SCALE_TAIL_NONE);
    if (state.has_end) {
        if (previous_reason == COFFEE_SHOT_SCALE_TAIL_OPEN) {
            if (metrics.has_scale_tail_reason &&
                metrics.scale_tail_reason != COFFEE_SHOT_SCALE_TAIL_OPEN &&
                (!metrics.has_scale_tail_end ||
                 metrics.scale_tail_end_us < state.end_us)) {
                copy_error(store, "closed scale tail lacks an observed end");
                return SQLITE_MISUSE;
            }
        } else if (!metrics.has_scale_tail_reason ||
                   metrics.scale_tail_reason != previous_reason ||
                   (previous.has_scale_tail_end && previous.scale_tail_end_us != 0 &&
                    metrics.has_scale_tail_end &&
                    metrics.scale_tail_end_us != previous.scale_tail_end_us)) {
            copy_error(store, "closed scale tail state mismatch");
            return SQLITE_CONSTRAINT;
        }
    } else if (metrics.has_scale_tail_reason &&
               metrics.scale_tail_reason != COFFEE_SHOT_SCALE_TAIL_NONE &&
               metrics.scale_tail_reason != COFFEE_SHOT_SCALE_TAIL_NO_STREAM) {
        copy_error(store, "scale tail cannot precede machine end");
        return SQLITE_MISUSE;
    }
    state.scale_metrics = metrics;
    state.scale_quality_flags |= event->scale_quality_flags | gap_flags;
    return SQLITE_OK;
}

static int append_machine_event(coffee_shot_store_t *store,
                                ShotAdmissionState &state,
                                const coffee_shot_event_t *event,
                                bool expected, bool contiguous) {
    uint32_t quality = event->quality_flags;
    if (!expected) quality |= COFFEE_SHOT_QUALITY_SEQUENCE_GAP;
    uint8_t requested_status = COFFEE_SHOT_INCOMPLETE;
    switch (event->type) {
    case COFFEE_SHOT_EVENT_SAMPLE: {
        if (event->cycle_count == 0 || event->cycle_count > 5 ||
            event->temperature_observations > event->cycle_count ||
            event->interval_end_us < event->interval_start_us ||
            event->interval_end_us > static_cast<uint64_t>(INT64_MAX) ||
            (event->temperature_valid && (!isfinite(event->temperature_mean_c) ||
                 !isfinite(event->display_offset_mean_c))) ||
            (event->heat_valid && (!isfinite(event->heater_percent) ||
                 event->heater_percent < 0.0f || event->heater_percent > 100.0f)))
            return SQLITE_MISUSE;
        if (state.has_end || (state.status != COFFEE_SHOT_ACTIVE &&
                              state.status != COFFEE_SHOT_INCOMPLETE)) {
            copy_error(store, "sample arrived after shot terminal state");
            return SQLITE_CONSTRAINT;
        }
        const int rc = insert_sample(store, event);
        if (rc != SQLITE_OK) return rc;
        if (event->quality_flags == 0) requested_status = state.status;
        break;
    }
    case COFFEE_SHOT_EVENT_QUALITY: {
        if (quality == 0) quality = COFFEE_SHOT_QUALITY_LATE_OBSERVATION;
        const int rc = stage_heat_correction(store, event);
        if (rc != SQLITE_OK) return rc;
        break;
    }
    case COFFEE_SHOT_EVENT_TERMINAL:
        if (event->terminal_status < COFFEE_SHOT_COMPLETE ||
            event->terminal_status > COFFEE_SHOT_INTERRUPTED ||
            event->expected_sequence != event->sequence ||
            strnlen(event->stop_reason, sizeof(event->stop_reason)) == sizeof(event->stop_reason) ||
            !valid_preinfusion_event(event)) return SQLITE_MISUSE;
        requested_status = event->terminal_status;
        if (requested_status == COFFEE_SHOT_COMPLETE && !contiguous)
            quality |= COFFEE_SHOT_QUALITY_SEQUENCE_GAP;
        state.has_end = true;
        state.end_us = event->event_at_us;
        state.scale_metrics = event->scale_metrics;
        state.scale_quality_flags |= event->scale_quality_flags;
        state.preinfusion = event->preinfusion;
        memcpy(state.stop_reason, event->stop_reason, sizeof(state.stop_reason));
        break;
    default:
        return SQLITE_MISUSE;
    }
    state.status = worsened_status(state.status, requested_status, quality, contiguous);
    state.quality_flags |= quality;
    return SQLITE_OK;
}

int apply_pending_event(coffee_shot_store_t *store, ShotAdmissionState *state,
                        const coffee_shot_event_t *event) {
    if (event->sequence == 0 || event->sequence > static_cast<uint64_t>(INT64_MAX))
        return SQLITE_MISUSE;
    if (event->sequence <= state->last_sequence) {
        copy_error(store, "duplicate or reordered shot event");
        return SQLITE_CONSTRAINT;
    }
    const bool expected = event->sequence == state->last_sequence + 1;
    const bool contiguous = state->sequence_contiguous && expected;
    const uint32_t scale_gap = expected ? 0 : COFFEE_SHOT_SCALE_QUALITY_INGRESS_LOSS;
    int rc = begin_pending_transaction(store, state);
    if (rc != SQLITE_OK) return rc;
    switch (event->type) {
    case COFFEE_SHOT_EVENT_SCALE_UPDATE:
        rc = apply_scale_summary(store, *state, event, scale_gap);
        break;
    case COFFEE_SHOT_EVENT_SCALE:
    case COFFEE_SHOT_EVENT_PRESSURE:
        if (event->type == COFFEE_SHOT_EVENT_SCALE ?
                !valid_scale_event(event) : !valid_pressure_event(event)) {
            rc = SQLITE_MISUSE;
        } else if (!observation_in_shot(*state, event->event_at_us)) {
            copy_error(store, "sensor event is outside its shot interval");
            rc = SQLITE_CONSTRAINT;
        } else if (event->type == COFFEE_SHOT_EVENT_PRESSURE) {
            rc = insert_pressure_event(store, event,
                expected ? 0 : COFFEE_PRESSURE_QUALITY_INGRESS_LOSS);
        } else {
            const auto &scale = event->scale;
            const uint32_t flags = scale.quality_flags | scale_gap;
            rc = insert_scale_event(store, event, flags);
            if (rc == SQLITE_OK) state->scale_quality_flags |= flags;
        }
        break;
    default:
        rc = append_machine_event(store, *state, event, expected, contiguous);
        break;
    }
    if (rc == SQLITE_OK) {
        state->last_sequence = event->sequence;
        state->sequence_contiguous = contiguous;
    } else if (state->transaction_batch != 0 && db(store) != nullptr) {
        (void)rollback_transaction(store, rc, "stage shot reading");
    }
    return rc;
}

}  // namespace
