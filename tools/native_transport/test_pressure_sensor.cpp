#include "pressure_sensor.h"

#include <stdio.h>
#include <string.h>

#define CHECK(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "pressure check failed at %s:%d: %s\n", \
                __FILE__, __LINE__, #condition); \
        return false; \
    } \
} while (0)

struct FakeAdc {
    unsigned starts = 0;
    unsigned reads = 0;
    coffee_pressure_io_result_t start_result = COFFEE_PRESSURE_IO_OK;
    coffee_pressure_io_result_t read_result = COFFEE_PRESSURE_IO_OK;
    uint8_t bytes[3] = {0, 0, 0x1c};
};

static coffee_pressure_io_result_t fake_start(void *context) {
    FakeAdc *adc = static_cast<FakeAdc *>(context);
    ++adc->starts;
    return adc->start_result;
}

static coffee_pressure_io_result_t fake_read(void *context, uint8_t output[3]) {
    FakeAdc *adc = static_cast<FakeAdc *>(context);
    ++adc->reads;
    if (adc->read_result != COFFEE_PRESSURE_IO_OK) return adc->read_result;
    memcpy(output, adc->bytes, 3);
    return COFFEE_PRESSURE_IO_OK;
}

static void set_code(FakeAdc *adc, int16_t code, uint8_t status = 0x1c) {
    const uint16_t bits = static_cast<uint16_t>(code);
    adc->bytes[0] = static_cast<uint8_t>(bits >> 8);
    adc->bytes[1] = static_cast<uint8_t>(bits);
    adc->bytes[2] = status;
}

static coffee_pressure_io_t fake_io(FakeAdc *adc) {
    coffee_pressure_io_t io = {adc, fake_start, fake_read};
    return io;
}

static bool start_at(coffee_pressure_acquisition_t *state, FakeAdc *adc,
                     uint64_t at_us, coffee_pressure_event_t *event,
                     coffee_pressure_status_t *status) {
    coffee_pressure_io_t io = fake_io(adc);
    const bool emitted = coffee_pressure_acquisition_step(
        state, &io, true, at_us, event, status);
    return !emitted && state->conversion_pending;
}

static bool sample_at(coffee_pressure_acquisition_t *state, FakeAdc *adc,
                      uint64_t start_us, int16_t code,
                      coffee_pressure_event_t *event,
                      coffee_pressure_status_t *status) {
    CHECK(start_at(state, adc, start_us, event, status));
    set_code(adc, code);
    coffee_pressure_io_t io = fake_io(adc);
    CHECK(coffee_pressure_acquisition_step(state, &io, true,
        start_us + COFFEE_PRESSURE_SAMPLE_PERIOD_US, event, status));
    CHECK(event->kind == COFFEE_PRESSURE_EVENT_SAMPLE);
    return true;
}

static bool test_v11_conversion_preserves_signed_raw_values() {
    uint8_t bytes[3] = {0x05, 0x20, 0x1c}; // 1312 counts, ready.
    int16_t code = 0;
    int32_t voltage_uv = 0;
    int32_t pressure_mbar = 0;
    bool in_range = false;
    CHECK(coffee_pressure_decode_conversion(bytes, &code, &voltage_uv,
        &pressure_mbar, &in_range));
    CHECK(code == 1312 && voltage_uv == 500200 && pressure_mbar == 1);
    CHECK(in_range);

    bytes[0] = 0;
    bytes[1] = 0;
    CHECK(coffee_pressure_decode_conversion(bytes, &code, &voltage_uv,
        &pressure_mbar, &in_range));
    CHECK(code == 0 && voltage_uv == 0 && pressure_mbar == 0);
    CHECK(in_range);

    bytes[0] = 0xff;
    bytes[1] = 0xff;
    CHECK(coffee_pressure_decode_conversion(bytes, &code, &voltage_uv,
        &pressure_mbar, &in_range));
    CHECK(code == -1 && voltage_uv == -381 && pressure_mbar == 0);
    CHECK(in_range);

    bytes[0] = 0x2e;
    bytes[1] = 0x1b; // 11803 counts, just below 4.5V after the 6.1 divider.
    CHECK(coffee_pressure_decode_conversion(bytes, &code, &voltage_uv,
        &pressure_mbar, &in_range));
    CHECK(code == 11803 && voltage_uv == 4499894 && pressure_mbar == 17600);
    CHECK(in_range);

    bytes[0] = 0x05;
    bytes[1] = 0x0f; // 1295 counts: below zero is a valid zero-pressure sample.
    CHECK(coffee_pressure_decode_conversion(bytes, &code, &voltage_uv,
        &pressure_mbar, &in_range));
    CHECK(voltage_uv == 493719 && pressure_mbar == 0 && in_range);
    bytes[0] = 0x1e;
    bytes[1] = 0xbd; // 7869 counts: closest ADC code to old 10 bar.
    CHECK(coffee_pressure_decode_conversion(bytes, &code, &voltage_uv,
        &pressure_mbar, &in_range));
    CHECK(voltage_uv == 3000056 && pressure_mbar == 11000 && in_range);

    bytes[2] = 0x9c; // ST/DRDY says the output register is still old.
    CHECK(!coffee_pressure_decode_conversion(bytes, &code, &voltage_uv,
        &pressure_mbar, &in_range));
    return true;
}

static bool test_one_shot_waits_for_fresh_drdy_without_blocking() {
    coffee_pressure_acquisition_t state = {};
    coffee_pressure_acquisition_init(&state);
    FakeAdc adc;
    coffee_pressure_io_t io = fake_io(&adc);
    coffee_pressure_event_t event = {};
    coffee_pressure_status_t status = {};
    const uint64_t started = 1000;

    CHECK(!coffee_pressure_acquisition_step(&state, &io, true, started,
        &event, &status));
    CHECK(adc.starts == 1 && adc.reads == 0 && state.conversion_pending);
    CHECK(state.generation == 1 && state.sequence == 1);
    CHECK(status.state == COFFEE_PRESSURE_STATE_CONNECTING);
    CHECK(coffee_pressure_acquisition_next_wakeup_us(&state) ==
        started + COFFEE_PRESSURE_SAMPLE_PERIOD_US);

    CHECK(!coffee_pressure_acquisition_step(&state, &io, true,
        started + COFFEE_PRESSURE_SAMPLE_PERIOD_US - 1,
        &event, &status));
    CHECK(adc.reads == 0);
    set_code(&adc, 6000, 0x9c); // old result, still converting.
    CHECK(!coffee_pressure_acquisition_step(&state, &io, true,
        started + COFFEE_PRESSURE_SAMPLE_PERIOD_US,
        &event, &status));
    CHECK(adc.reads == 1 && state.conversion_pending);
    CHECK(coffee_pressure_acquisition_next_wakeup_us(&state) ==
        started + COFFEE_PRESSURE_SAMPLE_PERIOD_US +
            COFFEE_PRESSURE_READY_RETRY_US);

    set_code(&adc, 6000, 0x1c); // new conversion has completed.
    CHECK(coffee_pressure_acquisition_step(&state, &io, true,
        started + COFFEE_PRESSURE_SAMPLE_PERIOD_US +
            COFFEE_PRESSURE_READY_RETRY_US, &event, &status));
    CHECK(event.kind == COFFEE_PRESSURE_EVENT_SAMPLE && event.pressure_valid);
    CHECK(event.has_sample && event.adc_code == 6000);
    CHECK(event.generation == 1 && event.sequence == 1);
    CHECK(event.calibration_version == COFFEE_PRESSURE_CALIBRATION_VERSION);
    CHECK(status.sample_valid && status.sample_fresh);
    CHECK(status.state == COFFEE_PRESSURE_STATE_CONNECTED);
    CHECK(adc.starts == 1 && adc.reads == 2);

    coffee_pressure_status_refresh(&status,
        status.received_us + COFFEE_PRESSURE_STALE_AFTER_US + 1);
    CHECK(!status.sample_fresh && status.sample_valid);
    CHECK(status.state == COFFEE_PRESSURE_STATE_STALE);
    return true;
}

static bool test_bus_suspend_fault_and_resume_never_reuse_stale_pressure() {
    coffee_pressure_acquisition_t state = {};
    coffee_pressure_acquisition_init(&state);
    FakeAdc adc;
    coffee_pressure_io_t io = fake_io(&adc);
    coffee_pressure_event_t event = {};
    coffee_pressure_status_t status = {};

    CHECK(start_at(&state, &adc, 10, &event, &status));
    const unsigned reads_before_suspend = adc.reads;
    CHECK(coffee_pressure_acquisition_step(&state, &io, false, 30000,
        &event, &status));
    CHECK(event.kind == COFFEE_PRESSURE_EVENT_QUALITY);
    CHECK(event.reason == COFFEE_PRESSURE_REASON_BUS_SUSPENDED);
    CHECK(status.state == COFFEE_PRESSURE_STATE_SUSPENDED);
    CHECK(!status.sample_valid && !state.conversion_pending);
    CHECK(adc.reads == reads_before_suspend);
    CHECK(!coffee_pressure_acquisition_step(&state, &io, false, 40000,
        &event, &status));
    CHECK(adc.reads == reads_before_suspend && adc.starts == 1);

    CHECK(coffee_pressure_acquisition_step(&state, &io, true, 50000,
        &event, &status));
    CHECK(event.kind == COFFEE_PRESSURE_EVENT_QUALITY);
    CHECK(event.reason == COFFEE_PRESSURE_REASON_BUS_RESUMED);
    CHECK(state.generation == 2 && state.conversion_pending && adc.starts == 2);
    CHECK(!status.sample_valid);

    adc.read_result = 0x107;
    CHECK(coffee_pressure_acquisition_step(&state, &io, true,
        50000 + COFFEE_PRESSURE_SAMPLE_PERIOD_US, &event, &status));
    CHECK(event.kind == COFFEE_PRESSURE_EVENT_QUALITY);
    CHECK(event.reason == COFFEE_PRESSURE_REASON_I2C_ERROR);
    CHECK(status.state == COFFEE_PRESSURE_STATE_FAULT);
    CHECK(status.connected && !status.sample_valid &&
          status.sample_age_ms == UINT32_MAX);
    CHECK(state.consecutive_errors == 1);

    CHECK(!coffee_pressure_acquisition_step(&state, &io, true,
        50000 + 2 * COFFEE_PRESSURE_SAMPLE_PERIOD_US, &event, &status));
    CHECK(state.conversion_pending);
    CHECK(!coffee_pressure_acquisition_step(&state, &io, true,
        50000 + 4 * COFFEE_PRESSURE_SAMPLE_PERIOD_US, &event, &status));
    CHECK(state.consecutive_errors == 2 && status.state == COFFEE_PRESSURE_STATE_FAULT);
    CHECK(status.i2c.read_errors == 2 && status.i2c.start_errors == 0);
    return true;
}

static bool test_i2c_errors_preserve_operation_and_signed_code_across_recovery() {
    coffee_pressure_acquisition_t state = {};
    coffee_pressure_acquisition_init(&state);
    FakeAdc adc;
    coffee_pressure_io_t io = fake_io(&adc);
    coffee_pressure_event_t event = {};
    coffee_pressure_status_t status = {};
    const uint64_t period = COFFEE_PRESSURE_SAMPLE_PERIOD_US;
    CHECK(sample_at(&state, &adc, 1, 4000, &event, &status));
    CHECK(status.i2c.last_operation == COFFEE_PRESSURE_I2C_NONE);

    adc.start_result = -1;
    CHECK(coffee_pressure_acquisition_step(&state, &io, true,
        1 + period, &event, &status));
    CHECK(event.reason == COFFEE_PRESSURE_REASON_I2C_ERROR &&
          event.i2c_operation == COFFEE_PRESSURE_I2C_START &&
          event.i2c_error_code == -1 && !event.has_sample);
    CHECK(!status.sample_valid && !state.conversion_pending && adc.reads == 1);
    CHECK(status.i2c.start_errors == 1 && status.i2c.last_error_us == 1 + period);
    CHECK(!coffee_pressure_acquisition_step(&state, &io, true,
        2 * period, &event, &status) && adc.starts == 2);

    // The next conversion starts, but its read fails in the same outage.
    adc.start_result = COFFEE_PRESSURE_IO_OK;
    adc.read_result = 0x107;
    CHECK(start_at(&state, &adc, 1 + 2 * period, &event, &status));
    CHECK(coffee_pressure_acquisition_step(&state, &io, true,
        1 + 3 * period, &event, &status));
    CHECK(event.reason == COFFEE_PRESSURE_REASON_I2C_ERROR &&
          event.i2c_operation == COFFEE_PRESSURE_I2C_READ &&
          event.i2c_error_code == 0x107 && !status.sample_fresh);

    adc.read_result = COFFEE_PRESSURE_IO_OK;
    CHECK(sample_at(&state, &adc, 1 + 4 * period, 7000, &event, &status));
    CHECK(event.i2c_operation == COFFEE_PRESSURE_I2C_NONE && event.i2c_error_code == 0);
    CHECK(status.sample_fresh && status.quality_flags == 0 && status.consecutive_errors == 0);
    CHECK(status.i2c.start_errors == 1 && status.i2c.read_errors == 1 &&
          status.i2c.last_operation == COFFEE_PRESSURE_I2C_READ &&
          status.i2c.last_error_code == 0x107 && status.i2c.last_error_us == 1 + 3 * period);
    return true;
}

static bool test_out_of_range_samples_keep_evidence_and_break_validity() {
    coffee_pressure_acquisition_t state = {};
    coffee_pressure_acquisition_init(&state);
    FakeAdc adc;
    coffee_pressure_event_t event = {};
    coffee_pressure_status_t status = {};

    CHECK(sample_at(&state, &adc, 100, 0, &event, &status));
    CHECK(event.has_sample && event.pressure_valid);
    CHECK(event.quality_flags == 0);
    CHECK(event.adc_code == 0 && event.sensor_voltage_uv == 0);
    CHECK(event.raw_pressure_millibar == 0);
    CHECK(event.has_filtered_pressure && event.filtered_pressure_millibar == 0 &&
          status.sample_valid && status.sample_fresh &&
          status.state == COFFEE_PRESSURE_STATE_CONNECTED);
    CHECK(sample_at(&state, &adc, 100000, 12000, &event, &status));
    CHECK(!event.pressure_valid);
    CHECK(event.quality_flags & COFFEE_PRESSURE_QUALITY_OUT_OF_RANGE);
    CHECK(!event.has_filtered_pressure && !status.sample_valid);
    CHECK(status.state == COFFEE_PRESSURE_STATE_FAULT);
    return true;
}

static bool test_three_sample_median_filters_but_retains_raw_values() {
    coffee_pressure_acquisition_t state = {};
    coffee_pressure_acquisition_init(&state);
    FakeAdc adc;
    coffee_pressure_event_t event = {};
    coffee_pressure_status_t status = {};
    uint64_t at = 1;
    CHECK(sample_at(&state, &adc, at, 4000, &event, &status));
    const int32_t first = event.raw_pressure_millibar;
    CHECK(event.filtered_pressure_millibar == first);
    at += COFFEE_PRESSURE_SAMPLE_PERIOD_US;
    CHECK(sample_at(&state, &adc, at, 6000, &event, &status));
    const int32_t spike = event.raw_pressure_millibar;
    CHECK(spike > first);
    at += COFFEE_PRESSURE_SAMPLE_PERIOD_US;
    CHECK(sample_at(&state, &adc, at, 4000, &event, &status));
    CHECK(event.raw_pressure_millibar == first);
    CHECK(event.filtered_pressure_millibar == first);
    return true;
}

static bool test_late_ready_conversion_times_out_and_recovers_fresh() {
    coffee_pressure_acquisition_t state = {};
    coffee_pressure_acquisition_init(&state);
    FakeAdc adc;
    coffee_pressure_io_t io = fake_io(&adc);
    coffee_pressure_event_t event = {};
    coffee_pressure_status_t status = {};
    const uint64_t first_start = 1000000;

    CHECK(sample_at(&state, &adc, first_start, 4000, &event, &status));
    CHECK(event.sequence == 1 && event.filtered_pressure_millibar == 4510);
    const uint64_t late_conversion_start = first_start +
        COFFEE_PRESSURE_SAMPLE_PERIOD_US;
    CHECK(start_at(&state, &adc, late_conversion_start, &event, &status));
    CHECK(state.sequence == 2 && adc.starts == 2 && adc.reads == 1);

    const uint64_t expired_at = late_conversion_start +
        COFFEE_PRESSURE_CONVERSION_TIMEOUT_US + 1;
    set_code(&adc, 6000); // The ADC is ready, but the owner serviced it late.
    CHECK(coffee_pressure_acquisition_step(&state, &io, true, expired_at,
        &event, &status));
    CHECK(event.kind == COFFEE_PRESSURE_EVENT_QUALITY &&
          event.reason == COFFEE_PRESSURE_REASON_CONVERSION_TIMEOUT &&
          event.sequence == 2);
    CHECK(event.i2c_operation == COFFEE_PRESSURE_I2C_NONE &&
          status.i2c.start_errors == 0 && status.i2c.read_errors == 0);
    CHECK(adc.reads == 1 && !state.sample_valid &&
          !state.has_filtered_pressure && state.filter_count == 0);
    CHECK(!status.sample_valid && !status.sample_fresh &&
          !status.has_filtered_pressure && status.state ==
              COFFEE_PRESSURE_STATE_FAULT);

    const uint64_t recovery_start = expired_at +
        COFFEE_PRESSURE_SAMPLE_PERIOD_US;
    CHECK(start_at(&state, &adc, recovery_start, &event, &status));
    CHECK(state.sequence == 3 && adc.starts == 3 && adc.reads == 1);
    set_code(&adc, 7000);
    CHECK(coffee_pressure_acquisition_step(&state, &io, true,
        recovery_start + COFFEE_PRESSURE_SAMPLE_PERIOD_US, &event, &status));
    CHECK(event.kind == COFFEE_PRESSURE_EVENT_SAMPLE &&
          event.sequence == 3 && event.pressure_valid &&
          event.raw_pressure_millibar == 9543 &&
          event.filtered_pressure_millibar == 9543);
    CHECK(adc.reads == 2 && status.sample_valid && status.sample_fresh &&
          status.has_filtered_pressure);
    return true;
}

int main() {
    for (int32_t input = -32768; input <= 32767; ++input) {
        const uint16_t bits = static_cast<uint16_t>(input);
        const uint8_t bytes[3] = {static_cast<uint8_t>(bits >> 8),
                                 static_cast<uint8_t>(bits), 0x1c};
        int16_t code = 0;
        int32_t voltage = 0, pressure = 0;
        bool in_range = false;
        if (!coffee_pressure_decode_conversion(bytes, &code, &voltage,
                &pressure, &in_range) || code != input ||
            pressure < -60000 || pressure > 60000) return 1;
        const int64_t numerator = (voltage - COFFEE_PRESSURE_ZERO_UV) *
            COFFEE_PRESSURE_REFERENCE_MILLIBAR;
        const int64_t denominator = COFFEE_PRESSURE_REFERENCE_UV -
            COFFEE_PRESSURE_ZERO_UV;
        const int32_t signed_reference = (numerator +
            (numerator >= 0 ? denominator / 2 : -denominator / 2)) / denominator;
        const int32_t reference = signed_reference > 0 ? signed_reference : 0;
        if (pressure < reference - 1 || pressure > reference + 1) return 1;
        if (voltage <= 500000 && (pressure != 0 || !in_range)) return 1;
    }
    if (!test_v11_conversion_preserves_signed_raw_values() ||
        !test_one_shot_waits_for_fresh_drdy_without_blocking() ||
        !test_bus_suspend_fault_and_resume_never_reuse_stale_pressure() ||
        !test_i2c_errors_preserve_operation_and_signed_code_across_recovery() ||
        !test_out_of_range_samples_keep_evidence_and_break_validity() ||
        !test_three_sample_median_filters_but_retains_raw_values() ||
        !test_late_ready_conversion_times_out_and_recovers_fresh()) return 1;
    puts("pressure sensor checks passed");
    return 0;
}
