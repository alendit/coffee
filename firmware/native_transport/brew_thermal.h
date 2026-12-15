#ifndef COFFEE_BREW_THERMAL_H
#define COFFEE_BREW_THERMAL_H

#include "shot_store.h"

#define THERMAL_HISTORY_CAPACITY 320U
#define THERMAL_HISTORY_STEP_US 100000ULL
#define THERMAL_MAX_INPUT_AGE_US 500000ULL
#define THERMAL_HEATER_DELAY_SEED_US 17470600U
#define THERMAL_HEATER_TAU_SEED_US 18440800U
#define THERMAL_WATER_DELAY_SEED_US 7344000U
#define THERMAL_WATER_TAU_SEED_US 19628800U
#define THERMAL_CAPACITY_J_K 998.2186313f
#define THERMAL_HEATER_GAIN_C_S 0.8474f
#define THERMAL_IDLE_DUTY 0.0389380531f
#define THERMAL_INLET_C 22.0f

typedef struct {
    uint64_t at_us;
    uint16_t heater_permille;
    uint16_t water_mg_s;
    uint8_t heater_valid;
    uint8_t water_valid;
    uint8_t reserved[2];
} thermal_history_slot_t;

typedef struct {
    thermal_history_slot_t history[THERMAL_HISTORY_CAPACITY];
    uint16_t history_head;
    uint16_t history_count;
    uint64_t history_next_us;
    uint64_t last_update_us;
    uint64_t last_sensor_rx_us;
    uint64_t projection_valid_until_us;
    uint64_t request_us;
    uint64_t admission_us;
    uint64_t normal_brew_start_us;
    uint64_t planned_end_us;
    uint32_t heater_delay_us;
    uint32_t heater_tau_us;
    uint32_t water_delay_us;
    uint32_t water_tau_us;
    uint32_t recipe_revision;
    float heater_lag;
    float water_lag_g_s;
    float raw_temperature_c;
    float initial_heater_duty;
    float initial_water_g_s;
    float planned_water_g_s;
    float projected_temperature_c;
    float gain_c_s;
    float target_raw_c;
    float target_output_g;
    float target_time_s;
    float preinfusion_bloom_s;
    float previous_total_demand;
    float previous_applied_duty;
    float projection_base_temperature_c;
    float projection_sensitivity;
    char request_recipe_id[COFFEE_SHOT_ID_BYTES];
    uint8_t initialized;
    uint8_t history_complete;
    uint8_t request_active;
    uint8_t loading_active;
    uint8_t horizon_latched;
    uint8_t previous_applied_valid;
    uint8_t preinfusion_enabled;
    uint8_t projection_valid;
    uint8_t params_initialized;
    uint8_t params_learned;
} thermal_model_state_t;

// The brew task owns this buffer. Only small integration state is local.
#ifdef __cplusplus
extern "C" {
#endif

void coffee_thermal_update(thermal_model_state_t *model, uint64_t now_us,
    uint64_t sensor_rx_us, float sensor_c, float heater_duty, float water_g_s,
    bool heater_valid, bool water_valid);
#ifndef ESP_PLATFORM
bool coffee_thermal_history_value(const thermal_model_state_t *model,
    uint64_t at_us, bool heater, float fallback, float *value);
#endif
bool coffee_thermal_coast(const thermal_model_state_t *model, uint64_t now_us,
    float *peak_c, float *delay_end_c);
float coffee_thermal_project(thermal_model_state_t *model, uint64_t now_us,
    uint64_t bloom_start_us, uint64_t bloom_end_us);
float coffee_thermal_feedforward(const thermal_model_state_t *model,
    uint64_t now_us, uint64_t bloom_start_us, uint64_t bloom_end_us);

#ifdef __cplusplus
}
#endif
#endif
