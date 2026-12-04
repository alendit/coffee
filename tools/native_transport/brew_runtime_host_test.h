#ifndef COFFEE_BREW_RUNTIME_HOST_TEST_H
#define COFFEE_BREW_RUNTIME_HOST_TEST_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#include "brew_module.h"
#include "temperature_learning.h"

void coffee_brew_runtime_host_test_init(
    const coffee_brew_loader_ops_t *loader_ops);
void coffee_brew_runtime_host_test_task_once(void);
void coffee_brew_runtime_host_test_reset_slot_checks(void);
void coffee_brew_runtime_host_test_slot_checks(uint32_t *ready_checks,
                                                uint32_t *take_checks);
void coffee_brew_runtime_host_test_thermal_history(
    uint16_t *count, uint64_t *oldest_us, uint64_t *newest_us,
    uint64_t delayed_at_us, float *heater_duty, float *water_g_s,
    float *raw_temperature_c, uint64_t *planned_end_us,
    uint8_t *horizon_latched, uint8_t *loading_active);
void coffee_brew_runtime_host_test_thermal_projection_count(uint32_t *count);
void coffee_brew_runtime_host_test_thermal_resources(
    size_t *state_bytes, size_t *history_bytes, uint16_t *history_capacity);
void coffee_brew_runtime_host_test_thermal_parameters(
    float *heater_gain_c_s, uint32_t *heater_delay_us);
bool coffee_brew_runtime_host_test_coast_peak(float queue_duty,
    float heater_lag, float *delay_end_c, float *peak_c);
bool coffee_brew_runtime_host_test_current_coast_peak(float *peak_c);
void coffee_brew_runtime_host_test_seed_preheat_history(
    float temperature_c, float heater_lag, float queue_duty);

#endif
