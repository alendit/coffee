#ifndef COFFEE_BREW_PRESSURE_TRACKER_HPP
#define COFFEE_BREW_PRESSURE_TRACKER_HPP

#include "brew_profile.hpp"
#include "pump_flow_debug.h"

struct BrewPressureForecast {
    float slope = NAN;
    float pressure = NAN;
    float target = NAN;
    float base = NAN;
    bool ramp = false;
};

static_assert(sizeof(BrewPressureForecast) == 20, "Rust pressure forecast");
extern "C" {
float coffee_profile_bloom_drive(float &drive, uint64_t &last, float error,
        uint64_t at, float floor);
void coffee_profile_forecast(const BrewProfileState &profile, const coffee_profile_stage_t &stage,
        const BrewProfileObservation &input, uint64_t at, BrewPressureForecast *forecast);
float coffee_profile_drive(const coffee_profile_stage_t &stage, BrewProfileState &state,
        const BrewProfileObservation &input, uint64_t at, float pressure_mbar,
        uint8_t desired, const coffee_pump_flow_model_t &model, float exponent,
        float coefficient, float target, const BrewPressureForecast &forecast);
float coffee_profile_shadow_drive(const coffee_profile_stage_t &stage,
        const coffee_pump_flow_model_t &model, float exponent, float coefficient,
        const BrewPressureForecast &forecast, float pressure_mbar);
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
    row.shadow_drive_percent = coffee_profile_shadow_drive(stage, model,
        settings.drive_exponent, settings.pressure_coefficient_per_bar, next, row.pressure_mbar);
}

#endif
