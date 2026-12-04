#ifndef COFFEE_BREW_TIME_PRIORITY_HPP
#define COFFEE_BREW_TIME_PRIORITY_HPP

#include <math.h>

struct BrewTimePriority {
    float cup_weight_at_entry_g;
    bool completed;

    void enter(float cup_weight_g) {
        cup_weight_at_entry_g = cup_weight_g;
        completed = false;
    }

    template <typename FlowAtDrive>
    float target(float output_g, float duration_s, float elapsed_s,
                 float cup_weight_g, const FlowAtDrive &flow_at_drive) {
        if (completed) return 0.0f;
        const float nominal_g_s = output_g / duration_s;
        if (!isfinite(cup_weight_g)) return nominal_g_s;
        if (!isfinite(cup_weight_at_entry_g)) cup_weight_at_entry_g = cup_weight_g;

        const float remaining_g = output_g - (cup_weight_g - cup_weight_at_entry_g);
        if (remaining_g <= 0.0f) {
            completed = true;
            return 0.0f;
        }
        const float remaining_s = duration_s - elapsed_s;
        if (remaining_s > 0.0f) {
            const float required_g_s = remaining_g / remaining_s;
            if (isfinite(required_g_s)) return required_g_s;
        }
        const float full_drive_g_s = flow_at_drive(100.0f);
        return isfinite(full_drive_g_s) ? full_drive_g_s : nominal_g_s;
    }
};

#endif
