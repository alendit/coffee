#ifndef COFFEE_BREW_TIME_PRIORITY_HPP
#define COFFEE_BREW_TIME_PRIORITY_HPP

#include <math.h>

struct BrewTimePriority {
    bool completed;

    void enter() {
        completed = false;
    }

    template <typename FlowAtDrive>
    float target(float output_g, float duration_s, float elapsed_s,
                 float shot_output_g, const FlowAtDrive &flow_at_drive) {
        if (completed) return 0.0f;
        const float nominal_g_s = output_g / duration_s;
        if (!isfinite(shot_output_g)) return nominal_g_s;

        const float remaining_g = output_g - shot_output_g;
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
