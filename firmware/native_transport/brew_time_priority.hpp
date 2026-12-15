#ifndef COFFEE_BREW_TIME_PRIORITY_HPP
#define COFFEE_BREW_TIME_PRIORITY_HPP

#include <math.h>

#include <stdint.h>

#ifndef ESP_PLATFORM
extern "C" bool coffee_profile_time_target(uint8_t &completed, float goal,
        float duration, float elapsed, float weight, float *result);
#endif

struct BrewTimePriority {
    uint8_t completed;

#ifndef ESP_PLATFORM
    void enter() { completed = 0; }

    template <typename FlowAtDrive>
    float target(float output_g, float duration_s, float elapsed_s,
                 float shot_output_g, const FlowAtDrive &flow_at_drive) {
        float value;
        if (coffee_profile_time_target(completed, output_g, duration_s, elapsed_s,
                                      shot_output_g, &value)) return value;
        const float full = flow_at_drive(100.0f);
        return isfinite(full) ? full : output_g / duration_s;
    }
#endif
};

#endif
