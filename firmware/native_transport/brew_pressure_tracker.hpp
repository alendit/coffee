#ifndef COFFEE_BREW_PRESSURE_TRACKER_HPP
#define COFFEE_BREW_PRESSURE_TRACKER_HPP

#include "brew_profile.hpp"
#include "pump_flow_debug.h"

static float pressure_tracking_drive(float &pressure_drive,
        uint64_t &last_pressure_us, const coffee_pump_flow_model_t *seed_model,
        float target_bar, float pressure_bar, uint64_t pressure_at_us,
        float initial_drive, float minimum_drive) {
    if (pressure_at_us == 0U) return initial_drive;
    if (last_pressure_us == 0U) {
        pressure_drive = initial_drive;
        if (seed_model) {
            const float seed = coffee_pump_flow_model_pressure_drive(
                seed_model, target_bar * 1000.0f);
            if (isfinite(seed)) pressure_drive = seed;
        }
        last_pressure_us = pressure_at_us;
    } else if (pressure_at_us > last_pressure_us) {
        const float seconds =
            brew_profile_seconds(last_pressure_us, pressure_at_us);
        pressure_drive += 12.0f * seconds * (target_bar - pressure_bar);
        last_pressure_us = pressure_at_us;
    }
    pressure_drive = coffee_pump_flow_clamp(pressure_drive, minimum_drive, 100.0f);
    return pressure_drive;
}

// Diagnostic only. Fit from three recorded ramps with requested-drive proxies
// using tools/fit_pressure_response.py. Validate on native ACKs before actuation.
// The only outputs are diagnostic fields and the previous pressure sample.
inline void brew_pressure_shadow(BrewProfileState &profile,
        const coffee_profile_stage_t &stage, const coffee_pump_flow_model_t &model,
        const coffee_pump_flow_settings_t &settings, coffee_pump_flow_debug_decision_t &row) {
    row.flags |= COFFEE_PUMP_FLOW_DEBUG_STAGED;
    row.stage = profile.stage;
    row.profile_pump = stage.pump;
    row.forecast_bar = row.preview_bar = row.shadow_drive_percent = NAN;
    if (stage.pump != COFFEE_PROFILE_PUMP_PRESSURE ||
        stage.curve == COFFEE_PROFILE_CURVE_HOLD ||
        (stage.axis != COFFEE_PROFILE_STAGE_TIME && stage.axis != COFFEE_PROFILE_SHOT_TIME) ||
        !isfinite(profile.anchor) || row.pressure_received_us < profile.stage_start_us) return;
    const uint64_t origin = stage.axis == COFFEE_PROFILE_STAGE_TIME ?
        profile.stage_start_us : profile.shot_start_us;
    const uint64_t at = row.pressure_received_us;
    const float position = brew_profile_seconds(origin, at);
    if (position >= stage.span) return;
    row.flags |= COFFEE_PUMP_FLOW_DEBUG_PRESSURE_RAMP;
    const float pressure = row.pressure_mbar * 0.001f;
    const uint64_t previous_us = profile.shadow_pressure_us;
    const float previous_bar = profile.shadow_pressure_bar;
    if (at <= previous_us) return;
    profile.shadow_pressure_us = at;
    profile.shadow_pressure_bar = pressure;
    if (!previous_us || at - previous_us > COFFEE_PUMP_FLOW_HISTORY_GAP_US ||
        !(row.flags & COFFEE_PUMP_FLOW_DEBUG_ACKNOWLEDGED) ||
        !isfinite(row.predicted_flow_g_s)) return;

    const float slope = (pressure - previous_bar) / brew_profile_seconds(previous_us, at);
    const float base = pressure + 0.270630f - 0.183947f * pressure + 0.095425f * slope;
    constexpr float gain = 0.621500f;
    row.forecast_bar = base + gain * row.predicted_flow_g_s;
    row.preview_bar = brew_profile_curve(stage, profile.anchor, position + 0.5f);
    float required = fmaxf(0.0f, (row.preview_bar - base) / gain);
    if (stage.limit_enabled) required = fminf(required, stage.limit);
    row.shadow_drive_percent = coffee_pump_flow_model_target_drive(&model, required,
        row.pressure_mbar, settings.drive_exponent, settings.pressure_coefficient_per_bar);
}

#endif
