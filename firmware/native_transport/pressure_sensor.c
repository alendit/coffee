#include "pressure_sensor.h"

#include <limits.h>
#include <string.h>

static int64_t divide_round_nearest(int64_t numerator, int64_t denominator) {
    if (numerator >= 0) return (numerator + denominator / 2) / denominator;
    return (numerator - denominator / 2) / denominator;
}

bool coffee_pressure_decode_conversion(const uint8_t bytes[3],
    int16_t *adc_code, int32_t *sensor_voltage_uv,
    int32_t *raw_pressure_millibar, bool *in_range) {
    if (bytes == NULL || adc_code == NULL || sensor_voltage_uv == NULL ||
        raw_pressure_millibar == NULL || in_range == NULL ||
        (bytes[2] & 0x80U) != 0) return false;

    const uint16_t encoded = ((uint16_t)bytes[0] << 8) | bytes[1];
    const int32_t signed_code = encoded >= 0x8000U ?
        (int32_t)encoded - 65536 : (int32_t)encoded;
    const int16_t code = (int16_t)signed_code;
    /* ADS1110 gain 1: 2.048 V / 32768 counts, then Unit ADC's 6.1 divider. */
    const int64_t sensor_uv = divide_round_nearest((int64_t)code * 1525, 4);
    const float pressure = (float)(sensor_uv - COFFEE_PRESSURE_ZERO_UV) *
        ((float)COFFEE_PRESSURE_REFERENCE_MILLIBAR /
         (float)(COFFEE_PRESSURE_REFERENCE_UV - COFFEE_PRESSURE_ZERO_UV));
    const int32_t pressure_mbar = pressure > 0 ?
        (int32_t)(pressure + 0.5f) : 0;
    /* A signed 16-bit ADC bounds voltage to +/-12.5 V and the calibrated
     * result to +/-60 bar; both fit int32_t for every possible code. */
    *adc_code = code;
    *sensor_voltage_uv = (int32_t)sensor_uv;
    *raw_pressure_millibar = (int32_t)pressure_mbar;
    *in_range = sensor_uv <= 4500000LL;
    return true;
}

void coffee_pressure_acquisition_init(coffee_pressure_acquisition_t *state) {
    if (state == NULL) return;
    memset(state, 0, sizeof(*state));
    state->next_sequence = 1;
}

uint64_t coffee_pressure_acquisition_next_wakeup_us(
    const coffee_pressure_acquisition_t *state) {
    if (state == NULL || !state->bus_available) return 0;
    return state->conversion_pending ? state->conversion_ready_us :
        state->next_start_us;
}

static void fill_status(const coffee_pressure_acquisition_t *state,
                        uint64_t now_us, coffee_pressure_status_t *status) {
    if (state == NULL || status == NULL) return;
    memset(status, 0, sizeof(*status));
    status->bus_available = state->bus_available;
    status->connected = state->connected;
    status->has_sample = state->has_sample;
    status->sample_valid = state->sample_valid;
    status->sample_fresh = state->sample_valid && state->received_us != 0 &&
        now_us >= state->received_us &&
        now_us - state->received_us <= COFFEE_PRESSURE_STALE_AFTER_US;
    status->has_filtered_pressure = state->has_filtered_pressure;
    status->sequence = state->sequence;
    status->sample_sequence = state->sample_sequence;
    status->generation = state->generation;
    status->quality_flags = state->quality_flags;
    status->received_us = state->received_us;
    status->quality_received_us = state->quality_received_us;
    status->adc_code = state->adc_code;
    status->calibration_version = COFFEE_PRESSURE_CALIBRATION_VERSION;
    status->sensor_voltage_uv = state->sensor_voltage_uv;
    status->raw_pressure_millibar = state->raw_pressure_millibar;
    status->filtered_pressure_millibar = state->filtered_pressure_millibar;
    status->consecutive_errors = state->consecutive_errors;
    status->last_reason = state->last_reason;
    status->i2c = state->i2c;
    if (state->has_sample && now_us >= state->received_us) {
        const uint64_t age_ms = (now_us - state->received_us) / 1000ULL;
        status->sample_age_ms = age_ms > UINT32_MAX ? UINT32_MAX :
            (uint32_t)age_ms;
    } else {
        status->sample_age_ms = UINT32_MAX;
    }

    if (!state->bus_available) {
        status->state = state->generation == 0 ?
            COFFEE_PRESSURE_STATE_UNAVAILABLE : COFFEE_PRESSURE_STATE_SUSPENDED;
    } else if (state->fault_latched &&
               (state->has_sample || state->connected ||
                state->last_reason == COFFEE_PRESSURE_REASON_CONVERSION_TIMEOUT)) {
        status->state = COFFEE_PRESSURE_STATE_FAULT;
    } else if (status->sample_fresh && state->connected) {
        status->state = COFFEE_PRESSURE_STATE_CONNECTED;
    } else if (state->has_sample && state->sample_valid) {
        status->state = COFFEE_PRESSURE_STATE_STALE;
    } else if (!state->connected) {
        status->state = COFFEE_PRESSURE_STATE_UNAVAILABLE;
    } else {
        status->state = COFFEE_PRESSURE_STATE_CONNECTING;
    }
}

void coffee_pressure_status_refresh(coffee_pressure_status_t *status,
                                    uint64_t now_us) {
    if (status == NULL) return;
    status->sample_fresh = status->sample_valid && status->received_us != 0 &&
        now_us >= status->received_us &&
        now_us - status->received_us <= COFFEE_PRESSURE_STALE_AFTER_US;
    if (status->has_sample && now_us >= status->received_us) {
        const uint64_t age_ms = (now_us - status->received_us) / 1000ULL;
        status->sample_age_ms = age_ms > UINT32_MAX ? UINT32_MAX :
            (uint32_t)age_ms;
    } else {
        status->sample_age_ms = UINT32_MAX;
    }
    if (!status->bus_available) {
        status->state = status->generation == 0 ?
            COFFEE_PRESSURE_STATE_UNAVAILABLE : COFFEE_PRESSURE_STATE_SUSPENDED;
    } else if (status->state != COFFEE_PRESSURE_STATE_FAULT &&
               status->sample_valid && !status->sample_fresh) {
        status->state = COFFEE_PRESSURE_STATE_STALE;
    }
}

static void fill_event(const coffee_pressure_acquisition_t *state,
                       uint8_t reason, uint32_t quality_flags,
                       uint64_t at_us, coffee_pressure_event_t *event) {
    memset(event, 0, sizeof(*event));
    event->kind = COFFEE_PRESSURE_EVENT_QUALITY;
    event->reason = reason;
    event->sequence = state->sequence;
    event->generation = state->generation;
    event->quality_flags = quality_flags;
    event->count = 1;
    event->received_us = at_us;
    event->loss_first_us = at_us;
    event->loss_last_us = at_us;
}

static bool fail_attempt(coffee_pressure_acquisition_t *state, uint8_t reason,
                         uint32_t quality_flags, uint64_t now_us,
                         coffee_pressure_event_t *event) {
    state->conversion_pending = 0;
    state->next_start_us = now_us + COFFEE_PRESSURE_SAMPLE_PERIOD_US;
    state->sample_valid = 0;
    state->fault_latched = 1;
    state->last_reason = reason;
    state->quality_flags = quality_flags;
    state->quality_received_us = now_us;
    if (state->consecutive_errors != UINT32_MAX)
        ++state->consecutive_errors;
    state->filter_count = 0;
    state->filter_next = 0;
    state->has_filtered_pressure = 0;
    if (event != NULL && state->consecutive_errors == 1) {
        fill_event(state, reason, quality_flags, now_us, event);
        return true;
    }
    return false;
}

static bool fail_i2c(coffee_pressure_acquisition_t *state, uint8_t operation,
                     int32_t code, uint64_t now_us, coffee_pressure_event_t *event) {
    coffee_pressure_i2c_diagnostics_t *diag = &state->i2c;
    const bool changed = state->quality_flags != COFFEE_PRESSURE_QUALITY_I2C_ERROR ||
        diag->last_operation != operation || diag->last_error_code != code;
    const bool first = fail_attempt(state, COFFEE_PRESSURE_REASON_I2C_ERROR,
        COFFEE_PRESSURE_QUALITY_I2C_ERROR, now_us, event);
    // Missing device/callback: no transaction ran and there is no driver code.
    if (code == 0) return first;
    uint32_t *errors = operation == COFFEE_PRESSURE_I2C_START ?
        &diag->start_errors : &diag->read_errors;
    if (*errors != UINT32_MAX) ++*errors;
    diag->last_operation = operation;
    diag->last_error_code = code;
    diag->last_error_us = now_us;
    // Coalesce identical retries, but retain changes during the same outage.
    if (!first && !changed) return false;
    if (!first) fill_event(state, state->last_reason, state->quality_flags, now_us, event);
    event->i2c_operation = operation;
    event->i2c_error_code = code;
    return true;
}

static int32_t median_pressure(const int32_t *values, uint8_t count) {
    int32_t sorted[3];
    for (uint8_t i = 0; i < count; ++i) sorted[i] = values[i];
    for (uint8_t i = 1; i < count; ++i) {
        const int32_t value = sorted[i];
        uint8_t at = i;
        while (at > 0 && sorted[at - 1] > value) {
            sorted[at] = sorted[at - 1];
            --at;
        }
        sorted[at] = value;
    }
    if (count == 2) return sorted[0] + (sorted[1] - sorted[0]) / 2;
    return sorted[count / 2];
}

bool coffee_pressure_acquisition_step(coffee_pressure_acquisition_t *state,
    const coffee_pressure_io_t *io, bool bus_available, uint64_t now_us,
    coffee_pressure_event_t *event, coffee_pressure_status_t *status) {
    if (state == NULL || event == NULL || status == NULL) return false;
    bool emitted = false;
    memset(event, 0, sizeof(*event));

    if (!bus_available) {
        if (state->bus_available) {
            fill_event(state, COFFEE_PRESSURE_REASON_BUS_SUSPENDED,
                COFFEE_PRESSURE_QUALITY_BUS_SUSPENDED, now_us, event);
            emitted = true;
        }
        state->bus_available = 0;
        state->conversion_pending = 0;
        state->connected = 0;
        state->sample_valid = 0;
        state->fault_latched = 0;
        state->last_reason = COFFEE_PRESSURE_REASON_BUS_SUSPENDED;
        state->quality_flags = COFFEE_PRESSURE_QUALITY_BUS_SUSPENDED;
        state->quality_received_us = now_us;
        state->filter_count = 0;
        state->filter_next = 0;
        state->has_filtered_pressure = 0;
        fill_status(state, now_us, status);
        return emitted;
    }

    if (!state->bus_available) {
        const bool resumed = state->last_reason ==
            COFFEE_PRESSURE_REASON_BUS_SUSPENDED;
        state->bus_available = 1;
        if (state->generation != UINT32_MAX) ++state->generation;
        if (state->generation == 0) state->generation = 1;
        state->conversion_pending = 0;
        state->connected = 0;
        state->sample_valid = 0;
        state->fault_latched = 0;
        state->last_reason = COFFEE_PRESSURE_REASON_NONE;
        state->quality_flags = 0;
        state->quality_received_us = resumed ? now_us : 0;
        state->filter_count = 0;
        state->filter_next = 0;
        state->has_filtered_pressure = 0;
        state->next_start_us = now_us;
        if (resumed) {
            fill_event(state, COFFEE_PRESSURE_REASON_BUS_RESUMED,
                COFFEE_PRESSURE_QUALITY_BUS_SUSPENDED, now_us, event);
            emitted = true;
        }
    }

    if (state->conversion_pending) {
        if (now_us < state->conversion_ready_us) {
            fill_status(state, now_us, status);
            return false;
        }
        if (now_us >= state->conversion_deadline_us) {
            emitted = fail_attempt(state,
                COFFEE_PRESSURE_REASON_CONVERSION_TIMEOUT,
                COFFEE_PRESSURE_QUALITY_CONVERSION_TIMEOUT,
                now_us, event);
            fill_status(state, now_us, status);
            return emitted;
        }
        uint8_t bytes[3] = {};
        const bool can_read = io != NULL && io->read_conversion != NULL;
        const int32_t result = can_read ? io->read_conversion(io->context, bytes) : 0;
        if (!can_read || result != COFFEE_PRESSURE_IO_OK) {
            emitted = fail_i2c(state, COFFEE_PRESSURE_I2C_READ, result, now_us, event);
            fill_status(state, now_us, status);
            return emitted;
        }
        state->connected = 1;
        if ((bytes[2] & 0x80U) != 0) {
            if (now_us >= state->conversion_deadline_us) {
                emitted = fail_attempt(state,
                    COFFEE_PRESSURE_REASON_CONVERSION_TIMEOUT,
                    COFFEE_PRESSURE_QUALITY_CONVERSION_TIMEOUT,
                    now_us, event);
            } else {
                state->conversion_ready_us = now_us +
                    COFFEE_PRESSURE_READY_RETRY_US;
                if (state->conversion_ready_us > state->conversion_deadline_us)
                    state->conversion_ready_us = state->conversion_deadline_us;
            }
            fill_status(state, now_us, status);
            return emitted;
        }

        int16_t adc_code = 0;
        int32_t voltage_uv = 0;
        int32_t pressure_mbar = 0;
        bool in_range = false;
        if (!coffee_pressure_decode_conversion(bytes, &adc_code, &voltage_uv,
                &pressure_mbar, &in_range)) {
            emitted = fail_attempt(state,
                COFFEE_PRESSURE_REASON_CONVERSION_TIMEOUT,
                COFFEE_PRESSURE_QUALITY_CONVERSION_TIMEOUT,
                now_us, event);
            fill_status(state, now_us, status);
            return emitted;
        }

        state->conversion_pending = 0;
        state->next_start_us = state->conversion_started_us +
            COFFEE_PRESSURE_SAMPLE_PERIOD_US;
        if (state->next_start_us <= now_us) state->next_start_us = now_us;
        state->received_us = now_us;
        state->adc_code = adc_code;
        state->sensor_voltage_uv = voltage_uv;
        state->raw_pressure_millibar = pressure_mbar;
        state->connected = 1;
        state->has_sample = 1;
        state->sample_sequence = state->sequence;
        memset(event, 0, sizeof(*event));
        event->kind = COFFEE_PRESSURE_EVENT_SAMPLE;
        event->sequence = state->sequence;
        event->generation = state->generation;
        event->received_us = now_us;
        event->has_sample = 1;
        event->adc_code = adc_code;
        event->calibration_version = COFFEE_PRESSURE_CALIBRATION_VERSION;
        event->sensor_voltage_uv = voltage_uv;
        event->raw_pressure_millibar = pressure_mbar;
        if (!in_range) {
            event->quality_flags = COFFEE_PRESSURE_QUALITY_OUT_OF_RANGE;
            state->quality_flags = COFFEE_PRESSURE_QUALITY_OUT_OF_RANGE;
            state->quality_received_us = now_us;
            state->sample_valid = 0;
            state->fault_latched = 1;
            state->last_reason = COFFEE_PRESSURE_REASON_NONE;
            state->consecutive_errors = 0;
            state->filter_count = 0;
            state->filter_next = 0;
            state->has_filtered_pressure = 0;
            event->pressure_valid = 0;
        } else {
            state->quality_flags = 0;
            state->quality_received_us = 0;
            state->sample_valid = 1;
            state->fault_latched = 0;
            state->last_reason = COFFEE_PRESSURE_REASON_NONE;
            state->consecutive_errors = 0;
            state->filter_values[state->filter_next] = pressure_mbar;
            state->filter_next = (uint8_t)((state->filter_next + 1U) % 3U);
            if (state->filter_count < 3) ++state->filter_count;
            state->filtered_pressure_millibar = median_pressure(
                state->filter_values, state->filter_count);
            state->has_filtered_pressure = 1;
            event->pressure_valid = 1;
            event->has_filtered_pressure = 1;
            event->filtered_pressure_millibar =
                state->filtered_pressure_millibar;
        }
        emitted = true;
        fill_status(state, now_us, status);
        return emitted;
    }

    if (now_us < state->next_start_us) {
        fill_status(state, now_us, status);
        return emitted;
    }
    if (state->next_sequence == 0) state->next_sequence = 1;
    state->sequence = state->next_sequence++;
    if (state->next_sequence == 0) state->next_sequence = 1;
    const bool can_start = io != NULL && io->start_conversion != NULL;
    const int32_t result = can_start ? io->start_conversion(io->context) : 0;
    if (!can_start || result != COFFEE_PRESSURE_IO_OK) {
        state->connected = 0;
        emitted = fail_i2c(state, COFFEE_PRESSURE_I2C_START, result, now_us, event);
        fill_status(state, now_us, status);
        return emitted;
    }

    state->conversion_pending = 1;
    state->conversion_started_us = now_us;
    state->conversion_ready_us = now_us + COFFEE_PRESSURE_SAMPLE_PERIOD_US;
    state->conversion_deadline_us = now_us +
        COFFEE_PRESSURE_CONVERSION_TIMEOUT_US;
    state->next_start_us = state->conversion_started_us +
        COFFEE_PRESSURE_SAMPLE_PERIOD_US;
    state->connected = 1;
    if (!state->has_sample) state->last_reason = COFFEE_PRESSURE_REASON_NONE;
    fill_status(state, now_us, status);
    return emitted;
}
