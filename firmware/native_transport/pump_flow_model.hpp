#ifndef COFFEE_PUMP_FLOW_MODEL_HPP
#define COFFEE_PUMP_FLOW_MODEL_HPP

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "pump_strength_status.h"

static const uint8_t COFFEE_PUMP_FLOW_HISTORY_CAPACITY = 64U;
static const uint8_t COFFEE_PUMP_FLOW_PRESSURE_HISTORY_CAPACITY = 96U;
static const uint64_t COFFEE_PUMP_FLOW_HISTORY_SAMPLE_US = 100000ULL;
static const uint64_t COFFEE_PUMP_FLOW_LEARN_SAMPLE_US = 500000ULL;
static const uint64_t COFFEE_PUMP_FLOW_MAX_DELAY_US = 5000000ULL;
static const uint64_t COFFEE_PUMP_FLOW_LEARN_SOURCE_WARMUP_US = 5000000ULL;
static const uint64_t COFFEE_PUMP_FLOW_SCALE_AVERAGING_LEAD_US = 500000ULL;
static const uint64_t COFFEE_PUMP_FLOW_HISTORY_GAP_US = 300000ULL;
static const uint64_t COFFEE_PUMP_FLOW_HISTORY_HOLD_US = 150000ULL;
static const int32_t COFFEE_PUMP_FLOW_OPV_BACKOFF_MBAR = 500;
static const float COFFEE_PUMP_FLOW_MIN_LEARN_FLOW_G_S = 0.05f;

typedef struct {
    uint64_t at_us;
    float free_flow_g_s;
    int32_t pressure_mbar;
} coffee_pump_flow_prediction_sample_t;

typedef struct {
    uint64_t at_us;
    int32_t pressure_mbar;
    uint8_t ramp_eligible;
    uint8_t blocked;
} coffee_pump_flow_pressure_sample_t;

typedef struct {
    coffee_pump_flow_prediction_sample_t history[
        COFFEE_PUMP_FLOW_HISTORY_CAPACITY];
    coffee_pump_flow_pressure_sample_t pressure_history[
        COFFEE_PUMP_FLOW_PRESSURE_HISTORY_CAPACITY];
    coffee_pump_flow_learning_state_t candidate;
    coffee_pump_flow_shot_fit_t shot_fit;
    uint8_t history_next;
    uint8_t history_count;
    uint8_t pressure_history_next;
    uint8_t pressure_history_count;
    uint64_t last_history_us;
    uint64_t last_pressure_event_us;
    uint64_t last_observation_us;
    uint64_t last_learning_update_us;
    uint32_t last_scale_sequence;
    uint32_t last_pressure_sequence;
    uint32_t scale_generation;
    uint32_t scale_epoch;
    uint32_t settings_revision;
    uint8_t updated_this_shot;
    uint8_t valid;
} coffee_pump_flow_learner_t;

/* Shot-local estimate of log(actual flow / frozen model flow). */
typedef struct {
    float log_ratio;
    float variance;
    uint64_t received_us;
} coffee_pump_flow_error_t;

typedef struct {
    uint8_t complete;
    uint64_t complete_us;
} coffee_pump_flow_handoff_detector_t;

static inline void coffee_pump_flow_handoff_reset(
    coffee_pump_flow_handoff_detector_t *detector) {
    if (detector != nullptr) memset(detector, 0, sizeof(*detector));
}

// The Rust controller shares the two ten-point calibration curves across
// the brew, pump and telemetry owners. The learner below keeps its own history.
extern "C" {
bool coffee_pump_flow_model_valid(
    const coffee_pump_flow_model_t *model);
uint8_t coffee_pump_flow_model_zero_flow_drive(
    const coffee_pump_flow_model_t &model);
float coffee_pump_flow_model_flow_at(
    const coffee_pump_flow_model_t *model, float drive_percent);
float coffee_pump_flow_model_pressure_drive(
    const coffee_pump_flow_model_t *model, float pressure_mbar);
float coffee_pump_flow_model_inverse_flow(
    const coffee_pump_flow_model_t *model, float flow_g_s);
float coffee_pump_flow_model_max_flow(
    const coffee_pump_flow_model_t *model);
float coffee_pump_flow_model_predict(
    const coffee_pump_flow_model_t *model, float drive_percent,
    float pressure_mbar, float drive_exponent,
    float pressure_coefficient_per_bar);
float coffee_pump_flow_model_target_drive(
    const coffee_pump_flow_model_t *model, float target_flow_g_s,
    float pressure_mbar, float drive_exponent,
    float pressure_coefficient_per_bar);
int32_t coffee_pump_flow_model_estimated_opv_mbar(
    const coffee_pump_flow_model_t *model);
int32_t coffee_pump_flow_model_effective_pressure_limit_mbar(
    const coffee_pump_flow_model_t *model, uint16_t configured_max_mbar);

void coffee_pump_flow_learning_state_default(
    const coffee_pump_flow_settings_t *settings,
    coffee_pump_flow_learning_state_t *learning);
void coffee_pump_flow_learner_reset(
    coffee_pump_flow_learner_t *learner, uint32_t settings_revision,
    uint32_t scale_generation, uint32_t scale_epoch,
    const coffee_pump_flow_learning_state_t *initial_learning,
    const coffee_pump_flow_settings_t *settings);
void coffee_pump_flow_learner_clear_history(
    coffee_pump_flow_learner_t *learner, uint32_t settings_revision,
    uint32_t scale_generation, uint32_t scale_epoch);
bool coffee_pump_flow_pressure_at(
    const coffee_pump_flow_learner_t *learner, uint64_t at_us,
    float *pressure_mbar);
bool coffee_pump_flow_pressure_brackets_eligible(
    const coffee_pump_flow_learner_t *learner, uint64_t at_us);
bool coffee_pump_flow_pressure_window_clear(
    const coffee_pump_flow_learner_t *learner, uint64_t start_us,
    uint64_t end_us, int32_t opv_threshold_mbar);
bool coffee_pump_flow_history_at(
    const coffee_pump_flow_learner_t *learner, uint64_t at_us,
    float *free_flow_g_s, float *pressure_mbar);
bool coffee_pump_flow_error_observe(
    coffee_pump_flow_error_t *error, const coffee_pump_flow_learner_t *history,
    const coffee_pump_flow_model_t *model,
    const coffee_pump_flow_settings_t *settings,
    const coffee_pump_flow_learning_state_t *prior,
    float observed_g_s, uint64_t received_us, uint64_t minimum_source_us,
    int32_t opv_threshold_mbar);
bool coffee_pump_flow_learner_record_prediction(
    coffee_pump_flow_learner_t *learner, float free_flow_g_s,
    int32_t pressure_mbar,
    uint64_t pressure_received_us, uint32_t pressure_sequence,
    uint32_t settings_revision, uint32_t scale_generation,
    uint32_t scale_epoch, bool context_valid, bool ramp_complete,
    bool excluded_from_learning);
bool coffee_pump_flow_learner_update(
    coffee_pump_flow_learner_t *learner,
    const coffee_pump_flow_settings_t *settings,
    float observed_flow_g_s, uint64_t sample_received_us,
    uint64_t minimum_source_us, int32_t opv_threshold_mbar,
    float maximum_flow_g_s,
    uint32_t settings_revision,
    uint32_t scale_generation, uint32_t scale_epoch,
    uint32_t scale_sequence, bool sample_valid, bool manual_override);
bool coffee_pump_flow_learner_promote(
    const coffee_pump_flow_learner_t *learner,
    const coffee_pump_flow_settings_t *settings,
    coffee_pump_flow_learning_state_t *promoted);
}

static_assert(sizeof(coffee_pump_flow_learner_t) == 3256, "Rust learner layout");
static_assert(offsetof(coffee_pump_flow_learner_t, last_history_us) == 3200, "Rust history alignment");
#endif
