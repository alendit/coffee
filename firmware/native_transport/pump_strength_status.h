#ifndef COFFEE_PUMP_STRENGTH_STATUS_H
#define COFFEE_PUMP_STRENGTH_STATUS_H

#include "recipe_profile.h"

#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "shot_store.h"

#define COFFEE_PUMP_STRENGTH_DEFAULT_PERCENT 100U
#define COFFEE_PUMP_STRENGTH_ERROR_BYTES 32U
#define COFFEE_PUMP_INTERFACE_ERROR_BYTES 32U

enum {
    COFFEE_PREINFUSION_OFF = 0,
    COFFEE_PREINFUSION_ACQUIRING_PRESSURE = 1,
    COFFEE_PREINFUSION_BLOOM = 2,
    COFFEE_PREINFUSION_BREWING = 3,
    COFFEE_PREINFUSION_FAILED = 4,
    COFFEE_PREINFUSION_PRESSURIZED_BLOOM = 5,
};

enum {
    COFFEE_PREINFUSION_FAILURE_NONE = 0,
    COFFEE_PREINFUSION_FAILURE_PRESSURE_UNAVAILABLE = 1,
    COFFEE_PREINFUSION_FAILURE_PRESSURE_TIMEOUT = 2,
    COFFEE_PREINFUSION_FAILURE_STOP_REQUEST = 3,
    COFFEE_PREINFUSION_FAILURE_CONTROL_CONFLICT = 4,
};

typedef enum {
    COFFEE_PUMP_INTERFACE_UNKNOWN = 0,
    COFFEE_PUMP_INTERFACE_I2C = 1,
    COFFEE_PUMP_INTERFACE_UART = 2,
    COFFEE_PUMP_INTERFACE_MIGRATION_UNKNOWN = 3,
} coffee_pump_interface_mode_t;

#define COFFEE_PUMP_POWER_DIAG_BUS_EN_VALID 0x01U
#define COFFEE_PUMP_POWER_DIAG_BATTERY_VBUS_VALID 0x02U
#define COFFEE_PUMP_POWER_DIAG_TS_VALID 0x04U
#define COFFEE_PUMP_POWER_DIAG_BUS_EN_ERROR 0x01U
#define COFFEE_PUMP_POWER_DIAG_BATTERY_VBUS_ERROR 0x02U
#define COFFEE_PUMP_POWER_DIAG_TS_ERROR 0x04U
#define COFFEE_PUMP_POWER_DIAG_TS_INVALID 0x08U

typedef enum {
    COFFEE_PUMP_STRENGTH_UNAVAILABLE = 0,
    COFFEE_PUMP_STRENGTH_WAITING = 1,
    COFFEE_PUMP_STRENGTH_READY = 2,
    COFFEE_PUMP_STRENGTH_ERROR = 3,
} coffee_pump_strength_readiness_t;

typedef enum {
    COFFEE_PUMP_STARTUP_CALIBRATION_WAITING = 0,
    COFFEE_PUMP_STARTUP_CALIBRATION_DEFERRED = 1,
    COFFEE_PUMP_STARTUP_CALIBRATION_PRIMING = 2,
    COFFEE_PUMP_STARTUP_CALIBRATION_RESETTING = 3,
    COFFEE_PUMP_STARTUP_CALIBRATION_VERIFYING = 4,
    COFFEE_PUMP_STARTUP_CALIBRATION_RETRY_WAIT = 5,
    COFFEE_PUMP_STARTUP_CALIBRATION_READY = 6,
} coffee_pump_startup_calibration_state_t;

typedef enum {
    COFFEE_PUMP_FLOW_OFF = 0,
    COFFEE_PUMP_FLOW_WAITING_FOR_SHOT = 1,
    COFFEE_PUMP_FLOW_WAITING_FOR_ONSET = 2,
    COFFEE_PUMP_FLOW_WAITING_FOR_DELAY = 3,
    COFFEE_PUMP_FLOW_WAITING_FOR_FLOW = 4,
    COFFEE_PUMP_FLOW_TRACKING = 5,
    COFFEE_PUMP_FLOW_MANUAL_OVERRIDE = 6,
    COFFEE_PUMP_FLOW_SCALE_CHANGED = 7,
    COFFEE_PUMP_FLOW_STALE = 8,
    COFFEE_PUMP_FLOW_AT_LIMIT = 9,
    COFFEE_PUMP_FLOW_INVALID_TARGET = 10,
    COFFEE_PUMP_FLOW_NEXT_SHOT = 11,
    COFFEE_PUMP_FLOW_RAMPING = 12,
    COFFEE_PUMP_FLOW_CALIBRATION_MISSING = 14,
} coffee_pump_flow_state_t;

typedef enum {
    COFFEE_PUMP_FLOW_REASON_NONE = 0,
    COFFEE_PUMP_FLOW_REASON_DISABLED = 1,
    COFFEE_PUMP_FLOW_REASON_WAITING_FOR_SHOT = 2,
    COFFEE_PUMP_FLOW_REASON_WAITING_FOR_ONSET = 3,
    COFFEE_PUMP_FLOW_REASON_DELAY = 4,
    COFFEE_PUMP_FLOW_REASON_SCALE_FLOW_UNAVAILABLE = 5,
    COFFEE_PUMP_FLOW_REASON_STALE_FLOW = 6,
    COFFEE_PUMP_FLOW_REASON_INVALID_FLOW = 7,
    COFFEE_PUMP_FLOW_REASON_SCALE_EPOCH_CHANGED = 8,
    COFFEE_PUMP_FLOW_REASON_MANUAL_OVERRIDE = 9,
    COFFEE_PUMP_FLOW_REASON_INVALID_TARGET = 10,
    COFFEE_PUMP_FLOW_REASON_POWER_BOUND = 11,
    COFFEE_PUMP_FLOW_REASON_NEXT_SHOT = 13,
    COFFEE_PUMP_FLOW_REASON_PRESSURE_CEILING = 14,
    COFFEE_PUMP_FLOW_REASON_CALIBRATION_MISSING = 15,
    COFFEE_PUMP_FLOW_REASON_PRESSURE_STALE = 16,
} coffee_pump_flow_reason_t;

#define COFFEE_PUMP_FLOW_CALIBRATION_POINTS 10U
#define COFFEE_PUMP_FLOW_DELAY_CANDIDATES 21U

/* Per-shot square-root sufficient statistics, independent of debug capture.
 * Upper triangular QR factor of rows [x,z,y]: R00,R01,R02,R11,R12,R22.
 * Keep the weakly identified direction without subtracting large Gram terms. */
typedef struct {
    uint32_t observations;
    float moments[COFFEE_PUMP_FLOW_DELAY_CANDIDATES][6];
} coffee_pump_flow_shot_fit_t;

typedef struct {
    uint8_t flow_valid;
    uint8_t pressure_valid;
    uint16_t flow_cg_s[COFFEE_PUMP_FLOW_CALIBRATION_POINTS];
    uint16_t pressure_mbar[COFFEE_PUMP_FLOW_CALIBRATION_POINTS];
} coffee_pump_flow_model_t;

typedef struct {
    uint8_t enabled;
    uint16_t delay_ms;
    float drive_exponent;
    float pressure_coefficient_per_bar;
    float delay_learning_rate;
    float log_flow_observation_noise_sd;
    uint8_t learning_window_shots;
    uint16_t max_pressure_mbar;
    uint16_t handoff_pressure_mbar;
} coffee_pump_flow_settings_t;

typedef struct {
    uint8_t valid;
    uint32_t independent_observations;
    uint32_t delay_observations;
    uint32_t completed_shots;
    uint16_t delay_ms;
    float mean_drive_exponent;
    float mean_pressure_coefficient_per_bar;
    float covariance_nn;
    float covariance_nk;
    float covariance_kk;
    float delay_log_evidence[COFFEE_PUMP_FLOW_DELAY_CANDIDATES];
} coffee_pump_flow_learning_state_t;

/* Shared by the C MicroPython admission boundary and the C++ pump owner. */
static inline bool coffee_pump_flow_settings_valid(
    const coffee_pump_flow_settings_t *settings) {
    return settings != NULL && settings->enabled <= 1U &&
        settings->delay_ms <= 5000U &&
        isfinite(settings->drive_exponent) &&
        settings->drive_exponent >= 0.1f &&
        settings->drive_exponent <= 10.0f &&
        isfinite(settings->pressure_coefficient_per_bar) &&
        settings->pressure_coefficient_per_bar >= 0.0f &&
        settings->pressure_coefficient_per_bar <= 2.0f &&
        isfinite(settings->delay_learning_rate) &&
        settings->delay_learning_rate >= 0.0f &&
        settings->delay_learning_rate <= 1.0f &&
        isfinite(settings->log_flow_observation_noise_sd) &&
        settings->log_flow_observation_noise_sd >= 0.005f &&
        settings->log_flow_observation_noise_sd <= 1.0f &&
        settings->learning_window_shots >= 1U &&
        settings->learning_window_shots <= 10U &&
        settings->max_pressure_mbar >= 1000U &&
        settings->max_pressure_mbar <= 12000U &&
        settings->handoff_pressure_mbar >= 500U &&
        settings->handoff_pressure_mbar <= 12000U;
}

static inline bool coffee_pump_flow_learning_state_valid(
    const coffee_pump_flow_learning_state_t *learning) {
    if (learning == NULL || learning->valid != 1U ||
        !isfinite(learning->mean_drive_exponent) ||
        learning->mean_drive_exponent < 0.1f ||
        learning->mean_drive_exponent > 10.0f ||
        !isfinite(learning->mean_pressure_coefficient_per_bar) ||
        learning->mean_pressure_coefficient_per_bar < 0.0f ||
        learning->mean_pressure_coefficient_per_bar > 2.0f ||
        learning->delay_ms > 5000U || !isfinite(learning->covariance_nn) ||
        !isfinite(learning->covariance_nk) ||
        !isfinite(learning->covariance_kk) ||
        learning->covariance_nn <= 0.0f || learning->covariance_kk <= 0.0f ||
        learning->covariance_nn > 100.0f || learning->covariance_kk > 4.0f)
        return false;
    const float determinant = learning->covariance_nn *
        learning->covariance_kk - learning->covariance_nk *
        learning->covariance_nk;
    if (!isfinite(determinant) || determinant < -0.00001f) return false;
    for (uint8_t index = 0; index < COFFEE_PUMP_FLOW_DELAY_CANDIDATES;
         ++index) {
        if (!isfinite(learning->delay_log_evidence[index]) ||
            learning->delay_log_evidence[index] < -32.0f ||
            learning->delay_log_evidence[index] > 0.0001f) return false;
    }
    return true;
}

typedef struct {
    uint64_t power_diag_sampled_us;
    uint16_t power_ts_raw;
    uint16_t power_ts_millivolts;
    /* selected_interface_mode is the persisted preference; interface_mode is
     * the last protocol-confirmed active interface. */
    uint8_t selected_interface_mode;
    uint8_t interface_selection_persisted;
    uint8_t interface_transition_pending;
    uint8_t interface_mode;
    uint8_t interface_connected;
    /* I2C register fields remain invalid until each register is validated. */
    uint8_t interface_migration_ack_uncertain;
    uint8_t i2c_status_discarded_valid;
    uint8_t i2c_status_discarded;
    uint8_t i2c_status_authoritative_valid;
    uint8_t i2c_status_authoritative;
    uint8_t i2c_status_rejected_valid;
    uint8_t i2c_status_rejected;
    uint8_t dimmer_status_valid;
    uint8_t dimmer_status;
    uint8_t dimmer_error_valid;
    uint8_t dimmer_error_code;
    uint8_t dimmer_version_valid;
    uint8_t dimmer_version;
    /* Raw ESP-IDF results are meaningful only when their validity bit is set. */
    uint8_t i2c_version_transfer_result_valid;
    int32_t i2c_version_transfer_result;
    uint8_t i2c_address_probe_result_valid;
    int32_t i2c_address_probe_result;
    uint8_t dimmer_calibration_valid;
    uint8_t dimmer_calibration_ready;
    uint8_t dimmer_level_valid;
    uint8_t dimmer_level_percent;
    uint8_t power_diag_valid_mask;
    uint8_t power_diag_error_mask;
    uint8_t power_bus_en_latch;
    uint8_t power_battery_present;
    uint8_t power_vbus_present;
    char interface_error[COFFEE_PUMP_INTERFACE_ERROR_BYTES];
} coffee_pump_link_status_t;

typedef struct {
    uint32_t idle_generation;
    uint32_t desired_generation;
    uint32_t selected_recipe_revision;
    uint32_t pending_recipe_revision;
    uint8_t worker_available;
    uint8_t shot_active;
    uint8_t selected_percent;
    uint8_t shot_recipe_percent;
    uint8_t pending_override;
    uint8_t pending_percent;
    uint8_t idle_request_valid;
    uint8_t idle_apply_pending;
    uint8_t active_override;
    uint8_t active_override_percent;
    uint8_t set_ack_uncertain;
    uint8_t recovery_pending;
    uint8_t desired_valid;
    uint8_t desired_percent;
    uint8_t acknowledged_valid;
    uint8_t acknowledged_percent;
    uint8_t readiness;
    uint8_t frequency_valid;
    uint8_t frequency_hz;
    uint8_t calibration_ready;
    uint8_t reset_once;
    uint8_t flow_enabled;
    uint8_t flow_shot_enabled;
    uint8_t flow_model_flow_valid;
    uint8_t flow_model_pressure_valid;
    uint8_t flow_target_valid;
    uint8_t flow_observed_valid;
    uint8_t flow_prediction_valid;
    uint8_t flow_ramp_complete;
    uint8_t flow_pressure_limited;
    uint8_t flow_at_limit;
    uint8_t flow_change_pending;
    uint8_t flow_pressure_inhibited;
    uint8_t flow_state;
    uint8_t flow_reason;
    uint8_t startup_calibration_state;
    uint8_t startup_calibration_valid;
    uint8_t startup_calibration_frequency_valid;
    uint8_t startup_calibration_frequency_hz;
    uint8_t startup_calibration_get_valid;
    uint8_t startup_calibration_get_percent;
    uint16_t flow_delay_ms;
    uint16_t flow_shot_delay_ms;
    uint16_t flow_effective_pressure_limit_mbar;
    uint16_t flow_estimated_opv_mbar;
    uint32_t flow_revision;
    uint32_t flow_shot_revision;
    uint32_t flow_model_revision;
    char flow_learning_completed_shot_id[COFFEE_SHOT_ID_BYTES];
    uint32_t flow_learning_completed_revision;
    uint64_t flow_sample_received_us;
    uint64_t flow_ramp_complete_us;
    float flow_target_output_g;
    float flow_target_time_s;
    float flow_target_g_s;
    float flow_observed_g_s;
    float flow_predicted_g_s;
    float flow_target_drive_percent;
    float flow_effective_percent;
    coffee_pump_flow_settings_t flow_settings;
    coffee_pump_flow_settings_t flow_shot_settings;
    coffee_pump_flow_learning_state_t flow_learning_state;
    uint8_t preinfusion_enabled;
    uint8_t preinfusion_phase;
    uint8_t preinfusion_failure_reason;
    uint8_t preinfusion_stop_request_failed;
    uint8_t preinfusion_start_percent;
    uint16_t preinfusion_target_pressure_mbar;
    uint64_t preinfusion_acquisition_deadline_us;
    uint64_t bloom_start_us;
    uint64_t bloom_end_us;
    uint64_t normal_brew_start_us;
    char selected_recipe_id[COFFEE_SHOT_ID_BYTES];
    char pending_recipe_id[COFFEE_SHOT_ID_BYTES];
    char shot_id[COFFEE_SHOT_ID_BYTES];
    char error[COFFEE_PUMP_STRENGTH_ERROR_BYTES];
    char startup_calibration_error[COFFEE_PUMP_STRENGTH_ERROR_BYTES];
    coffee_pump_link_status_t link;
} coffee_pump_strength_status_t;

#endif
