#ifndef COFFEE_PRESSURE_SENSOR_H
#define COFFEE_PRESSURE_SENSOR_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define COFFEE_PRESSURE_ADC_ADDRESS 0x48U
#define COFFEE_PRESSURE_ADC_RATE_SPS 15U
#define COFFEE_PRESSURE_SAMPLE_PERIOD_US 66667ULL
#define COFFEE_PRESSURE_STALE_AFTER_US 500000ULL
#define COFFEE_PRESSURE_CONVERSION_TIMEOUT_US 166667ULL
#define COFFEE_PRESSURE_READY_RETRY_US 10000ULL
#define COFFEE_PRESSURE_CALIBRATION_VERSION 3U
/* 2026-11-04: user-selected 0.5 V zero; nominal 10 bar (3 V)
 * corresponds to 11 bar on the user's analog manometer. */
#define COFFEE_PRESSURE_ZERO_UV 500000LL
#define COFFEE_PRESSURE_REFERENCE_UV 3000000LL
#define COFFEE_PRESSURE_REFERENCE_MILLIBAR 11000LL

typedef enum {
    COFFEE_PRESSURE_STATE_UNAVAILABLE = 0,
    COFFEE_PRESSURE_STATE_CONNECTING = 1,
    COFFEE_PRESSURE_STATE_CONNECTED = 2,
    COFFEE_PRESSURE_STATE_STALE = 3,
    COFFEE_PRESSURE_STATE_FAULT = 4,
    COFFEE_PRESSURE_STATE_SUSPENDED = 5,
} coffee_pressure_state_t;

typedef enum {
    COFFEE_PRESSURE_EVENT_SAMPLE = 1,
    COFFEE_PRESSURE_EVENT_QUALITY = 2,
} coffee_pressure_event_kind_t;

typedef enum {
    COFFEE_PRESSURE_REASON_NONE = 0,
    COFFEE_PRESSURE_REASON_I2C_ERROR = 1,
    COFFEE_PRESSURE_REASON_CONVERSION_TIMEOUT = 2,
    COFFEE_PRESSURE_REASON_BUS_SUSPENDED = 3,
    COFFEE_PRESSURE_REASON_BUS_RESUMED = 4,
    COFFEE_PRESSURE_REASON_INGRESS_LOSS = 5,
    COFFEE_PRESSURE_REASON_RECORDER_OVERFLOW = 6,
} coffee_pressure_reason_t;

// Stored on I2C quality events. Older recordings have no operation or code.
typedef enum {
    COFFEE_PRESSURE_I2C_NONE = 0,
    COFFEE_PRESSURE_I2C_START = 1,
    COFFEE_PRESSURE_I2C_READ = 2,
} coffee_pressure_i2c_operation_t;

static inline const char *coffee_pressure_i2c_operation_name(uint8_t operation) {
    switch (operation) {
        case COFFEE_PRESSURE_I2C_START: return "start_conversion";
        case COFFEE_PRESSURE_I2C_READ: return "read_conversion";
        default: return NULL;
    }
}

enum {
    COFFEE_PRESSURE_QUALITY_OUT_OF_RANGE = 1U << 0,
    COFFEE_PRESSURE_QUALITY_I2C_ERROR = 1U << 1,
    COFFEE_PRESSURE_QUALITY_CONVERSION_TIMEOUT = 1U << 2,
    COFFEE_PRESSURE_QUALITY_BUS_SUSPENDED = 1U << 3,
    COFFEE_PRESSURE_QUALITY_INGRESS_LOSS = 1U << 4,
    COFFEE_PRESSURE_QUALITY_RECORDER_OVERFLOW = 1U << 5,
};

typedef struct {
    uint8_t kind;
    uint8_t reason;
    uint8_t pressure_valid;
    uint8_t has_sample;
    uint32_t sequence;
    uint32_t generation;
    uint32_t quality_flags;
    uint32_t count;
    int32_t i2c_error_code;
    uint64_t received_us;
    uint64_t loss_first_us;
    uint64_t loss_last_us;
    int16_t adc_code;
    uint16_t calibration_version;
    int32_t sensor_voltage_uv;
    int32_t raw_pressure_millibar;
    int32_t filtered_pressure_millibar;
    uint8_t has_filtered_pressure;
    uint8_t i2c_operation;
    uint8_t reserved[2];
} coffee_pressure_event_t;

typedef struct {
    uint64_t last_error_us;
    uint32_t start_errors;
    uint32_t read_errors;
    int32_t last_error_code;
    uint8_t last_operation;
} coffee_pressure_i2c_diagnostics_t;

typedef struct {
    uint8_t state;
    uint8_t bus_available;
    uint8_t connected;
    uint8_t sample_valid;
    uint8_t sample_fresh;
    uint8_t has_sample;
    uint8_t has_filtered_pressure;
    uint8_t reserved;
    uint32_t sequence;
    uint32_t sample_sequence;
    uint32_t generation;
    uint32_t quality_flags;
    uint32_t sample_age_ms;
    uint64_t received_us;
    uint64_t quality_received_us;
    int16_t adc_code;
    uint16_t calibration_version;
    int32_t sensor_voltage_uv;
    int32_t raw_pressure_millibar;
    int32_t filtered_pressure_millibar;
    uint32_t consecutive_errors;
    uint8_t last_reason;
    uint8_t reserved2[3];
    coffee_pressure_i2c_diagnostics_t i2c;
} coffee_pressure_status_t;

// Preserve the driver's signed esp_err_t without depending on ESP-IDF here.
typedef int32_t coffee_pressure_io_result_t;
enum { COFFEE_PRESSURE_IO_OK = 0 };

typedef coffee_pressure_io_result_t (*coffee_pressure_start_conversion_fn)(
    void *context);
typedef coffee_pressure_io_result_t (*coffee_pressure_read_conversion_fn)(
    void *context, uint8_t output[3]);

typedef struct {
    void *context;
    coffee_pressure_start_conversion_fn start_conversion;
    coffee_pressure_read_conversion_fn read_conversion;
} coffee_pressure_io_t;

#ifndef ESP_PLATFORM
// Standalone host replay only. The device keeps this state inside the Rust task.
typedef struct {
    uint8_t bus_available;
    uint8_t conversion_pending;
    uint8_t connected;
    uint8_t fault_latched;
    uint32_t next_sequence;
    uint32_t generation;
    uint32_t quality_flags;
    uint32_t consecutive_errors;
    uint8_t last_reason;
    uint8_t filter_count;
    uint8_t filter_next;
    uint8_t reserved;
    uint64_t conversion_started_us;
    uint64_t conversion_ready_us;
    uint64_t conversion_deadline_us;
    uint64_t next_start_us;
    uint64_t received_us;
    uint64_t quality_received_us;
    uint32_t sequence;
    uint32_t sample_sequence;
    int16_t adc_code;
    int32_t sensor_voltage_uv;
    int32_t raw_pressure_millibar;
    int32_t filtered_pressure_millibar;
    int32_t filter_values[3];
    uint8_t sample_valid;
    uint8_t has_sample;
    uint8_t has_filtered_pressure;
    uint8_t reserved2;
    coffee_pressure_i2c_diagnostics_t i2c;
} coffee_pressure_acquisition_t;
#endif

#ifdef __cplusplus
extern "C" {
#endif

#ifndef ESP_PLATFORM
void coffee_pressure_acquisition_init(coffee_pressure_acquisition_t *state);
uint64_t coffee_pressure_acquisition_next_wakeup_us(
    const coffee_pressure_acquisition_t *state);
bool coffee_pressure_acquisition_step(coffee_pressure_acquisition_t *state,
    const coffee_pressure_io_t *io, bool bus_available, uint64_t now_us,
    coffee_pressure_event_t *event, coffee_pressure_status_t *status);
#endif
void coffee_pressure_status_refresh(coffee_pressure_status_t *status,
                                    uint64_t now_us);
#ifndef ESP_PLATFORM
bool coffee_pressure_decode_conversion(const uint8_t bytes[3],
    int16_t *adc_code, int32_t *sensor_voltage_uv,
    int32_t *raw_pressure_millibar, bool *in_range);
#endif

#ifdef __cplusplus
}
#endif

#endif
