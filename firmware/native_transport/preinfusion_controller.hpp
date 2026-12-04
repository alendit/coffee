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

static inline void coffee_preinfusion_init(
    coffee_preinfusion_controller_t *controller) {
    if (controller == nullptr) return;
    memset(controller, 0, sizeof(*controller));
    controller->phase = COFFEE_PREINFUSION_OFF;
}

static inline bool coffee_preinfusion_begin(
    coffee_preinfusion_controller_t *controller, bool enabled,
    uint8_t start_percent, uint16_t target_pressure_mbar,
    float bloom_duration_s, uint64_t shot_start_us,
    float pressurized_bloom_duration_s = 0.0f,
    const coffee_profile_exit_t &time_abort = coffee_victoria_acquisition_abort) {
    if (controller == nullptr || shot_start_us == 0 ||
        start_percent < 1U || start_percent > 100U ||
        target_pressure_mbar < 100U || target_pressure_mbar > 11000U ||
        !(bloom_duration_s >= 0.1f && bloom_duration_s <= 30.0f) ||
        !(pressurized_bloom_duration_s >= 0.0f &&
          pressurized_bloom_duration_s <= 30.0f))
        return false;
    coffee_preinfusion_init(controller);
    if (!enabled) return true;
    const uint64_t timeout_us = (uint64_t)(time_abort.value * 1000000.0f);
    if (shot_start_us > UINT64_MAX - timeout_us) return false;
    controller->enabled = 1;
    controller->phase = COFFEE_PREINFUSION_ACQUIRING_PRESSURE;
    controller->start_percent = start_percent;
    controller->target_pressure_mbar = target_pressure_mbar;
    controller->acquisition_deadline_us = shot_start_us + timeout_us;
    controller->pressurized_bloom_deadline_us = 0;
    controller->bloom_deadline_us = 0;
    return true;
}

static inline bool coffee_preinfusion_fail(
    coffee_preinfusion_controller_t *controller, uint8_t reason) {
    if (controller == nullptr || !controller->enabled ||
        controller->phase == COFFEE_PREINFUSION_FAILED ||
        controller->phase == COFFEE_PREINFUSION_BREWING ||
        (reason != COFFEE_PREINFUSION_FAILURE_PRESSURE_UNAVAILABLE &&
         reason != COFFEE_PREINFUSION_FAILURE_PRESSURE_TIMEOUT &&
         reason != COFFEE_PREINFUSION_FAILURE_STOP_REQUEST &&
         reason != COFFEE_PREINFUSION_FAILURE_CONTROL_CONFLICT)) return false;
    controller->phase = COFFEE_PREINFUSION_FAILED;
    controller->failure_reason = reason;
    return true;
}

static inline void coffee_preinfusion_stop_request_failed(
    coffee_preinfusion_controller_t *controller) {
    if (controller != nullptr && controller->enabled &&
        controller->phase == COFFEE_PREINFUSION_FAILED)
        controller->stop_request_failed = 1;
}

static inline bool coffee_preinfusion_observe(
    coffee_preinfusion_controller_t *controller, bool shot_active,
    uint64_t now_us, bool pressure_valid, bool pressure_fresh,
    int32_t filtered_pressure_mbar, float bloom_duration_s,
    float pressurized_bloom_duration_s = 0.0f) {
    if (controller == nullptr || !controller->enabled || now_us == 0)
        return false;
    if (!shot_active) {
        if (controller->phase == COFFEE_PREINFUSION_BLOOM &&
            controller->bloom_end_us == 0) {
            controller->bloom_end_us = now_us;
        }
        return false;
    }
    if (controller->phase == COFFEE_PREINFUSION_ACQUIRING_PRESSURE) {
        if (!pressure_valid || !pressure_fresh) {
            return coffee_preinfusion_fail(controller,
                COFFEE_PREINFUSION_FAILURE_PRESSURE_UNAVAILABLE);
        }
        if (filtered_pressure_mbar >= controller->target_pressure_mbar) {
            const uint64_t bloom_duration_us =
                static_cast<uint64_t>(bloom_duration_s * 1000000.0f + 0.5f);
            const uint64_t pressurized_bloom_duration_us =
                static_cast<uint64_t>(pressurized_bloom_duration_s *
                    1000000.0f + 0.5f);
            if (now_us > UINT64_MAX - bloom_duration_us ||
                now_us > UINT64_MAX - pressurized_bloom_duration_us) {
                return coffee_preinfusion_fail(controller,
                    COFFEE_PREINFUSION_FAILURE_PRESSURE_TIMEOUT);
            }
            if (pressurized_bloom_duration_us > 0U) {
                controller->phase = COFFEE_PREINFUSION_PRESSURIZED_BLOOM;
                controller->pressurized_bloom_deadline_us = now_us +
                    pressurized_bloom_duration_us;
                controller->bloom_deadline_us = 0;
            } else {
                controller->phase = COFFEE_PREINFUSION_BLOOM;
                controller->bloom_start_us = now_us;
                controller->bloom_deadline_us = now_us + bloom_duration_us;
            }
            return true;
        }
        if (now_us >= controller->acquisition_deadline_us) {
            return coffee_preinfusion_fail(controller,
                COFFEE_PREINFUSION_FAILURE_PRESSURE_TIMEOUT);
        }
        return false;
    }
    if (controller->phase == COFFEE_PREINFUSION_PRESSURIZED_BLOOM &&
        now_us >= controller->pressurized_bloom_deadline_us) {
        const uint64_t bloom_duration_us =
            static_cast<uint64_t>(bloom_duration_s * 1000000.0f + 0.5f);
        if (now_us > UINT64_MAX - bloom_duration_us) {
            return coffee_preinfusion_fail(controller,
                COFFEE_PREINFUSION_FAILURE_PRESSURE_TIMEOUT);
        }
        controller->phase = COFFEE_PREINFUSION_BLOOM;
        controller->bloom_start_us = now_us;
        controller->bloom_deadline_us = now_us + bloom_duration_us;
        return true;
    }
    if (controller->phase == COFFEE_PREINFUSION_BLOOM &&
        now_us >= controller->bloom_deadline_us) {
        controller->bloom_end_us = now_us;
        controller->normal_brew_start_us = now_us;
        controller->phase = COFFEE_PREINFUSION_BREWING;
        return true;
    }
    return false;
}

#endif
