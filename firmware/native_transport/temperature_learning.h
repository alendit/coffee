#ifndef COFFEE_TEMPERATURE_LEARNING_H
#define COFFEE_TEMPERATURE_LEARNING_H

#include <stdbool.h>
#include <stdint.h>

#include "shot_store.h"

#ifdef __cplusplus
extern "C" {
#endif

#define COFFEE_TEMPERATURE_LEARNING_PROFILE_BYTES 192U
typedef struct {
    uint8_t loaded;
    uint8_t pending;
    uint8_t reset_pending;
    uint8_t thermal_model_available;
    uint8_t thermal_fit_reason;
    uint8_t reserved;
    uint16_t thermal_fit_support_count;
    uint32_t revision;
    uint32_t reset_epoch;
    uint32_t heater_gain_micro_c_s;
    uint32_t heater_delay_ms;
    int32_t thermal_fit_rmse_milli_c;
    uint32_t thermal_fit_sample_count;
    uint32_t thermal_fit_delay_grid_index;
    uint32_t thermal_fit_recipe_revision;
    char thermal_fit_shot_id[COFFEE_SHOT_ID_BYTES];
    char thermal_fit_recipe_id[COFFEE_SHOT_ID_BYTES];
    char profile_key[COFFEE_TEMPERATURE_LEARNING_PROFILE_BYTES];
    char error[COFFEE_SHOT_ERROR_BYTES];
} coffee_temperature_learning_runtime_status_t;

typedef coffee_temperature_learning_runtime_status_t
    coffee_temperature_learning_control_state_t;

const char *coffee_thermal_fit_reason_name(uint8_t reason);

#ifndef ESP_PLATFORM
// Layout used only by the upstream numerical comparison.
#define COFFEE_THERMAL_MODEL_FIT_HISTORY_SLOTS 32U
typedef struct {
    uint64_t at_us;
    float heater_duty;
    float water_g_s;
    uint8_t heater_valid;
    uint8_t water_valid;
    uint8_t reserved[2];
} coffee_temperature_fit_history_slot_t;

/* Reused by the existing shot-storage owner; never allocated per sample. */
typedef struct {
    coffee_temperature_fit_history_slot_t
        history[COFFEE_THERMAL_MODEL_FIT_HISTORY_SLOTS];
    uint64_t request_us;
    uint64_t last_record_us;
    uint64_t previous_fit_us;
    uint16_t history_head;
    uint16_t history_count;
    uint16_t support_count;
    uint16_t sample_count;
    uint32_t heater_delay_ms;
    uint8_t initialized;
    uint8_t heater_initialized;
    uint8_t water_initialized;
    uint8_t missing_input;
    uint8_t invalid_time_order;
    uint8_t reserved;
    float temperature_base_c;
    float heater_input_response;
    float heater_initial_response;
    float water_lag_g_s;
    float gain_basis;
    float initial_heat_basis;
    double sum_aa;
    double sum_ab;
    double sum_bb;
    double sum_ay;
    double sum_by;
    double sum_yy;
} coffee_temperature_model_fit_workspace_t;

void coffee_temperature_model_fit_reset(
    coffee_temperature_model_fit_workspace_t *workspace,
    uint32_t heater_delay_ms, uint64_t request_us);
void coffee_temperature_model_fit_observe(
    coffee_temperature_model_fit_workspace_t *workspace,
    uint64_t at_us, const coffee_shot_thermal_sample_t *sample);
bool coffee_temperature_model_fit_finish(
    const coffee_temperature_model_fit_workspace_t *workspace,
    coffee_temperature_model_fit_t *fit);
#endif

#ifdef __cplusplus
}
#endif

#endif
