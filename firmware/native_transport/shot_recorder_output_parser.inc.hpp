void CoffeeShotRecorder::acknowledge_loss(uint32_t generation) {
    (void)generation;
}

extern "C" uint8_t coffee_record_heat(uint8_t *state, const coffee_capture_record_t *record,
                                       uint8_t *observations);

void CoffeeShotRecorder::record_heater(bool heater_on, uint64_t at_us) {
    if (cup_.active_ && at_us >= cup_.current_start_.start_monotonic_us) {
        if (at_us <= last_closed_end_us_ ||
            (at_us < sample_interval_start_us_ && at_us > last_closed_end_us_)) {
            route_late_quality(at_us,
                COFFEE_SHOT_QUALITY_LATE_OBSERVATION);
            return;
        }
        PendingObservation observation = {};
        observation.at_us = at_us;
        observation.heater_on = heater_on;
        if (!insert_pending(observation)) {
            report_all_heat_unknown(latest_cycle_us_, 0);
            return;
        }
        return;
    }
    RecentSpan *span = find_recent(at_us);
    if (span != nullptr) emit_span_quality(span, at_us,
        COFFEE_SHOT_QUALITY_LATE_OBSERVATION);
}

void CoffeeShotRecorder::capture_output(const coffee_capture_record_t &record) {
    if (blocked_) return;
    const uint8_t count = coffee_record_heat(output_parser_, &record, heat_observations_);
    for (uint8_t i = 0; i < count && !blocked_; ++i) {
        const auto observation = heat_observations_[i];
        if (observation > 1)
            output_failure(record.tx_fifo_enqueued_us, COFFEE_SHOT_QUALITY_HEAT_LOSS);
        else
            record_heater(observation != 0, record.tx_fifo_enqueued_us);
    }
}
