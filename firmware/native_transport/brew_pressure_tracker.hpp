#ifndef COFFEE_BREW_PRESSURE_TRACKER_HPP
#define COFFEE_BREW_PRESSURE_TRACKER_HPP

#include "brew_profile.hpp"
#include "pump_flow_debug.h"

// Victoria's pressurized bloom starts at the calibrated floor and has its
// own phase controller. Keep its existing integral response.
inline float brew_bloom_drive(float &drive, uint64_t &last, float error,
        uint64_t at, float floor) {
    if (!last) drive = floor;
    else if (at > last) drive += 12.0f * brew_profile_seconds(last, at) * error;
    if (at > last) last = at;
    drive = coffee_pump_flow_clamp(drive, floor, 100.0f);
    return drive;
}

struct BrewPressureForecast {
    float slope = NAN;
    float pressure = NAN;
    float target = NAN;
    float base = NAN;
    bool ramp = false;
};

// One observation and one horizon for control and optional capture.
// A preview never evaluates exits or advances a stage.
constexpr float pressure_horizon_s = 0.5f;
constexpr float pressure_inlet_gain = 0.621500f;

inline BrewPressureForecast brew_pressure_forecast(const BrewProfileState &profile,
        const coffee_profile_stage_t &stage, const BrewProfileObservation &input,
        uint64_t at) {
    BrewPressureForecast next;
    if (stage.pump != COFFEE_PROFILE_PUMP_PRESSURE || !isfinite(input.pressure_bar))
        return next;
    const uint64_t previous = profile.last_pressure_us;
    if (previous && at > previous && at - previous <= COFFEE_PUMP_FLOW_HISTORY_GAP_US)
        next.slope = (input.pressure_bar - profile.last_pressure_bar) /
            brew_profile_seconds(previous, at);
    if (stage.curve == COFFEE_PROFILE_CURVE_HOLD ||
        (stage.axis != COFFEE_PROFILE_STAGE_TIME && stage.axis != COFFEE_PROFILE_SHOT_TIME) ||
        !isfinite(profile.anchor) || at < profile.stage_start_us) return next;
    const uint64_t origin = stage.axis == COFFEE_PROFILE_STAGE_TIME ?
        profile.stage_start_us : profile.shot_start_us;
    const float position = brew_profile_seconds(origin, at);
    if (position >= stage.span) return next;
    next.ramp = true;
    if (!isfinite(next.slope) || !isfinite(input.drive_percent) ||
        !isfinite(input.water_ml_s)) return next;
    // 500 ms response fit from tools/fit_pressure_response.py.
    next.base = 0.270630f + 0.816053f * input.pressure_bar + 0.095425f * next.slope;
    next.pressure = next.base + pressure_inlet_gain * input.water_ml_s;
    next.target = brew_profile_curve(stage, profile.anchor, position + pressure_horizon_s);
    return next;
}

inline float pressure_tracking_drive(BrewProfileState &profile,
        const coffee_pump_flow_model_t &model, const BrewPressureForecast &next,
        float target, float pressure, uint64_t at, float current) {
    const uint64_t previous = profile.last_pressure_us;
    if (at <= previous) return profile.pressure_drive;
    profile.last_pressure_us = at;
    profile.last_pressure_bar = pressure;
    const uint8_t zero = coffee_pump_flow_model_zero_flow_drive(model);
    const float floor = zero < 100 ? zero : 0;
    const float fill_end = fminf(0.5f, target * 0.25f);
    if (!previous) {
        if (!profile.seed_pressure_from_calibration) return current;
        profile.seed_pressure_from_calibration = false;
        // An empty circuit can read zero for seconds. Use the first flowing
        // calibration point until pressure builds, without winding up.
        profile.pressure_filling = pressure < fill_end && model.flow_valid && zero < 100;
        if (profile.pressure_filling) return floor + 10.0f;
        const float seed = coffee_pump_flow_model_pressure_drive(&model, target * 1000.0f);
        return isfinite(seed) ? seed : current;
    }
    if (profile.pressure_filling && pressure < fill_end) return profile.pressure_drive;
    profile.pressure_filling = false;

    // Dampen the measured rise/fall even on a hold. On timed ramps blend
    // the local trend with the learned forecast, bounding its influence to
    // half a bar of feedback. The inverse-model drive is diagnostic only.
    float expected = pressure;
    if (isfinite(next.slope)) expected += pressure_horizon_s * next.slope;
    if (isfinite(next.pressure)) {
        expected += 0.5f * coffee_pump_flow_clamp(next.pressure - expected, -1.0f, 1.0f);
        target = next.target;
    }
    const float rate = coffee_pump_flow_clamp(12.0f * (target - expected), -20.0f, 12.0f);
    const float dt = fminf(brew_profile_seconds(previous, at),
        COFFEE_PUMP_FLOW_HISTORY_GAP_US / 1000000.0f);
    // Skip the no-flow interval on a positive correction. Allow half a
    // dimmer step for rounding, without integrating past a delayed ACK.
    float drive = profile.pressure_drive;
    if (rate > 0) drive = fmaxf(floor, fminf(drive, current + 0.5f));
    return coffee_pump_flow_clamp(drive + rate * dt, fminf(drive, floor), 100.0f);
}

inline void brew_pressure_shadow(const BrewProfileState &profile,
        const coffee_profile_stage_t &stage, const coffee_pump_flow_model_t &model,
        const coffee_pump_flow_settings_t &settings, const BrewPressureForecast &next,
        coffee_pump_flow_debug_decision_t &row) {
    row.flags |= COFFEE_PUMP_FLOW_DEBUG_STAGED;
    row.stage = profile.stage;
    row.profile_pump = stage.pump;
    row.forecast_bar = next.pressure;
    row.preview_bar = next.target;
    row.shadow_drive_percent = NAN;
    if (!next.ramp) return;
    row.flags |= COFFEE_PUMP_FLOW_DEBUG_PRESSURE_RAMP;
    if (!isfinite(next.pressure)) return;
    float required = fmaxf(0.0f, (next.target - next.base) / pressure_inlet_gain);
    if (stage.limit_enabled) required = fminf(required, stage.limit);
    row.shadow_drive_percent = coffee_pump_flow_model_target_drive(&model, required,
        row.pressure_mbar, settings.drive_exponent, settings.pressure_coefficient_per_bar);
}

#endif
