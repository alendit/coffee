#ifndef COFFEE_PREINFUSION_CONTROLLER_HPP
#define COFFEE_PREINFUSION_CONTROLLER_HPP

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "pump_strength_status.h"

typedef struct {
    uint8_t enabled;
    uint8_t phase;
    uint8_t failure_reason;
    uint8_t stop_request_failed;
    uint8_t stop_request_issued;
    uint8_t start_percent;
    uint16_t target_pressure_mbar;
    uint32_t generation;
    uint64_t acquisition_deadline_us;
    uint64_t pressurized_bloom_deadline_us;
    uint64_t bloom_deadline_us;
    uint64_t bloom_start_us;
    uint64_t bloom_end_us;
    uint64_t normal_brew_start_us;
    uint64_t pressure_drive_at_us;
    float pressure_drive_percent;
    uint8_t zero_flow_drive_percent;
} coffee_preinfusion_controller_t;

static_assert(sizeof(coffee_preinfusion_controller_t) == 80, "Rust preinfusion controller");
static_assert(offsetof(coffee_preinfusion_controller_t, acquisition_deadline_us) == 16,
              "Rust preinfusion deadline");

extern "C" {
void coffee_preinfusion_init(
    coffee_preinfusion_controller_t *controller);
bool coffee_preinfusion_begin(
    coffee_preinfusion_controller_t *controller, bool enabled,
    uint8_t start_percent, uint16_t target_pressure_mbar,
    float bloom_duration_s, uint64_t shot_start_us,
    float pressurized_bloom_duration_s = 0.0f,
    const coffee_profile_exit_t &time_abort = coffee_victoria_acquisition_abort);
bool coffee_preinfusion_fail(
    coffee_preinfusion_controller_t *controller, uint8_t reason);
void coffee_preinfusion_stop_request_failed(
    coffee_preinfusion_controller_t *controller);
bool coffee_preinfusion_observe(
    coffee_preinfusion_controller_t *controller, bool shot_active,
    uint64_t now_us, bool pressure_valid, bool pressure_fresh,
    int32_t filtered_pressure_mbar, float bloom_duration_s,
    float pressurized_bloom_duration_s = 0.0f);
}

#endif
