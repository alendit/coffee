void CoffeeShotRecorder::acknowledge_loss(uint32_t generation) {
    (void)generation;
}

bool CoffeeShotRecorder::parse_output_frame(const uint8_t *frame,
                                            uint64_t at_us) {
    if (!coffee_builtin_frame_validate(COFFEE_BUILTIN_FRAME_LCC_COMMAND,
                                      frame,
                                      COFFEE_BUILTIN_FRAME_LCC_COMMAND_LENGTH))
        return false;
    if (cup_.active_ && at_us >= cup_.current_start_.start_monotonic_us) {
        if (at_us <= last_closed_end_us_ ||
            (at_us < sample_interval_start_us_ && at_us > last_closed_end_us_)) {
            route_late_quality(at_us,
                COFFEE_SHOT_QUALITY_LATE_OBSERVATION);
            return true;
        }
        PendingObservation observation = {};
        observation.at_us = at_us;
        observation.heater_on = coffee_builtin_signal_extract(
            COFFEE_BUILTIN_SIGNAL_HEATER_REQUEST, frame) != 0;
        if (!insert_pending(observation)) {
            report_all_heat_unknown(latest_cycle_us_, 0);
            return true;
        }
        return true;
    }
    RecentSpan *span = find_recent(at_us);
    if (span != nullptr) emit_span_quality(span, at_us,
        COFFEE_SHOT_QUALITY_LATE_OBSERVATION);
    return true;
}

void CoffeeShotRecorder::feed_output_bytes(const uint8_t *bytes,
                                           size_t length,
                                           uint64_t chunk_at_us) {
    const coffee_builtin_frame_descriptor_t *frame_descriptor =
        coffee_builtin_frame_descriptor(COFFEE_BUILTIN_FRAME_LCC_COMMAND);
    const size_t frame_length = frame_descriptor->length;
    for (size_t i = 0; i < length && !blocked_; ++i) {
        if (output_length_ == sizeof(output_bytes_)) {
            memmove(output_bytes_, output_bytes_ + 1, --output_length_);
            memmove(output_times_, output_times_ + 1,
                    output_length_ * sizeof(output_times_[0]));
        }
        output_bytes_[output_length_] = bytes[i];
        output_times_[output_length_++] = chunk_at_us;
        for (;;) {
            while (output_length_ != 0 &&
                   output_bytes_[0] != frame_descriptor->header) {
                memmove(output_bytes_, output_bytes_ + 1, --output_length_);
                memmove(output_times_, output_times_ + 1,
                        output_length_ * sizeof(output_times_[0]));
            }
            if (output_length_ < frame_length || blocked_) break;
            const uint64_t frame_at = output_times_[frame_length - 1];
            if (parse_output_frame(output_bytes_, frame_at)) {
                if (blocked_) break;
                memmove(output_bytes_, output_bytes_ + frame_length,
                        output_length_ - frame_length);
                output_length_ = static_cast<uint8_t>(
                    output_length_ - frame_length);
                memmove(output_times_, output_times_ + frame_length,
                        output_length_ * sizeof(output_times_[0]));
            } else {
                output_failure(frame_at, COFFEE_SHOT_QUALITY_HEAT_LOSS);
                if (blocked_) break;
                memmove(output_bytes_, output_bytes_ + 1, --output_length_);
                memmove(output_times_, output_times_ + 1,
                        output_length_ * sizeof(output_times_[0]));
            }
        }
    }
}

void CoffeeShotRecorder::capture_output(const coffee_capture_record_t &record) {
    if (blocked_ || record.direction != kLccToGicar) return;
    const uint8_t *bytes = nullptr;
    size_t length = 0;
    switch (record.origin) {
        case COFFEE_ORIGIN_MIRRORED:
            bytes = record.bytes;
            length = record.length;
            break;
        case COFFEE_ORIGIN_CONTROL:
            bytes = record.output_bytes;
            length = record.output_length;
            break;
        case COFFEE_ORIGIN_GENERATED:
            bytes = record.bytes;
            length = record.length;
            break;
        default:
            return;
    }
    const uint64_t at_us = record.tx_fifo_enqueued_us;
    const bool valid = length != 0 && length <= COFFEE_TRANSPORT_CHUNK_BYTES &&
        record.flags == COFFEE_CAPTURE_COMPLETE && at_us != 0 &&
        (record.timing_flags & COFFEE_TIMING_TX_ENQUEUE) != 0 &&
        record.tx_fifo_enqueued == length;
    if (!valid) {
        reset_output_parser();
        output_failure(at_us, COFFEE_SHOT_QUALITY_HEAT_LOSS);
        return;
    }
    feed_output_bytes(bytes, length, at_us);
}
