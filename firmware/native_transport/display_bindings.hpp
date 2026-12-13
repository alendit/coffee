#ifndef COFFEE_DISPLAY_BINDINGS_HPP
#define COFFEE_DISPLAY_BINDINGS_HPP
#include "display_model.h"
#include "coffee_text.h"
extern "C" const char coffee_firmware_version[];

inline const char *display_preinfusion_error(double fault) {
    if (fault == 1) return "PRESSURE UNAVAILABLE";
    if (fault == 2) return "PRESSURE TIMEOUT";
    if (fault == 3) return "STOP REQUEST FAILED";
    if (fault == 4) return "CONTROL CONFLICT";
    return "";
}

// The retained layout uses the same warning for the amber text and for
// deciding whether the recipe name can occupy the right side of the footer.
inline const char *display_thermal_warning(const coffee_display_frame_t &frame) {
    const auto *v = frame.value;
#define VALUE(name) v[COFFEE_DISPLAY_FIELD_##name]
    if (VALUE(preinfusion_fault) > 0) return display_preinfusion_error(VALUE(preinfusion_fault));
    if (VALUE(pressure_fault) == 1 && VALUE(pump_fault) == 1) return "Pump/sensor";
    if (VALUE(pressure_fault) == 1) return "Pressure fault";
    if (VALUE(pump_fault) == 1) return "Pump fault";
    if (VALUE(flow_control) == 1 && VALUE(flow_fault) == 1) return "Flow hold";
    if (VALUE(bluetooth_enabled) == 1 && VALUE(bluetooth) == 0) return "Scale off";
    if (VALUE(lcc) == 0 || VALUE(gicar) == 0) return "Link lost";
    if (VALUE(wifi) == 0) return "Wi-Fi off";
    return "";
#undef VALUE
}

inline bool display_binding_true(const coffee_display_frame_t &frame, unsigned field) {
    if (field == COFFEE_DISPLAY_FIELD_thermal_warning)
        return display_thermal_warning(frame)[0] != 0;
    return field && field < COFFEE_DISPLAY_FIELD_COUNT &&
        isfinite(frame.value[field]) && frame.value[field] != 0;
}

inline const char *display_bound_text(const coffee_display_frame_t &frame, unsigned field,
                               char *buffer, size_t size) {
    const auto *v = frame.value;
#define VALUE(name) v[COFFEE_DISPLAY_FIELD_##name]
    switch (field) {
        case COFFEE_DISPLAY_FIELD_thermal_title:
            if (VALUE(cleaning) == 1) return "Cleaning";
            if (VALUE(steam) == 1) return "Steam";
            if (VALUE(flushing) == 1) return "Flushing";
            switch (frame.temperature_state) {
                case COFFEE_MACHINE_TIMER_WARMING: return "Preheating";
                case COFFEE_MACHINE_TIMER_COOLING: return "Cooling down";
                case COFFEE_MACHINE_TIMER_READY: return "Ready";
                default: return "Temperature";
            }
        case COFFEE_DISPLAY_FIELD_thermal_reading:
            if (!isfinite(VALUE(temperature))) return "-- C";
            snprintf(buffer, size, "%.1f C", VALUE(temperature));
            return buffer;
        case COFFEE_DISPLAY_FIELD_thermal_warning:
            return display_thermal_warning(frame);
        case COFFEE_DISPLAY_FIELD_thermal_override:
            if (VALUE(steam) == 1) {
                if (VALUE(steam_override) != 1) return "Override off";
                return VALUE(steam_active) == 1 ? "Override on" : "Override paused";
            }
            return VALUE(override) == 1 ? "Override on" : "Override off";
        case COFFEE_DISPLAY_FIELD_review_stop:
            if (VALUE(preinfusion_fault) > 0)
                return display_preinfusion_error(VALUE(preinfusion_fault));
            return frame.review_stop[0] ? frame.review_stop : "Stop unavailable";
        case COFFEE_DISPLAY_FIELD_review_hint:
            return VALUE(review_details) == 1 ? "Graphs" : "Details";
        case COFFEE_DISPLAY_FIELD_pump_range: {
            unsigned low = 101, high = 0;
            for (auto sample : frame.graph.pump_trace) {
                if (sample > 100) continue;
                if (sample < low) low = sample;
                if (sample > high) high = sample;
            }
            if (low > 100) return "--";
            if (low == high) snprintf(buffer, size, "%u%%", high);
            else snprintf(buffer, size, "%u - %u%%", low, high);
            return buffer;
        }
        case COFFEE_DISPLAY_FIELD_stage_caption:
            if (VALUE(shot_loading) == 1) return "Heat loading";
            if (isfinite(VALUE(finishing_time))) return "Finishing";
            if (frame.stage_entries && frame.review_stop[0]) return frame.review_stop;
            if (!frame.stage_entries) {
                if (frame.stage_count) return "Awaiting stage";
                return isfinite(VALUE(preinfusion_time)) && !isfinite(VALUE(brewing_time)) ?
                    "Preinfusion" : "Brewing";
            }
            snprintf(buffer, size, "Stage %u / %u", frame.stage_entries, frame.stage_count);
            return buffer;
        case COFFEE_DISPLAY_FIELD_shot_target: {
            const auto &goal = frame.goal;
            const uint32_t clock = frame.view == COFFEE_DISPLAY_BREW ?
                (goal.target_ms ? goal.target_ms : goal.exit_ms) : 0;
            if (VALUE(shot_loading) == 1) {
                if (!(goal.value > 0)) return "Target --";
                snprintf(buffer, size, "Target %.1f C", goal.value);
                return buffer;
            }
            if (frame.view == COFFEE_DISPLAY_BREW && isfinite(goal.value)) {
                const int pump = coffee_display_profile_pump(&frame);
                const char *unit = coffee_display_weight_objective(&frame) ? "g" :
                    pump == COFFEE_PROFILE_PUMP_DRIVE ? "%" :
                    pump == COFFEE_PROFILE_PUMP_WATER_FLOW ? "mL/s" : "bar";
                if (clock) snprintf(buffer, size, "%.3g %s / %.1f s", goal.value, unit, clock / 1000.0);
                else snprintf(buffer, size, "Target %.3g %s", goal.value, unit);
                return buffer;
            }
            if (clock) {
                snprintf(buffer, size, "End %.1f s", clock / 1000.0);
                return buffer;
            }
            if (VALUE(staged) == 1)
                return display_bound_text(frame, COFFEE_DISPLAY_FIELD_recipe_footer, buffer, size);
            if (!isfinite(VALUE(output))) return "";
            snprintf(buffer, size, "Goal %.1f g", VALUE(output));
            return buffer;
        }
        case COFFEE_DISPLAY_FIELD_shot_warning:
            if (VALUE(preinfusion_fault) > 0)
                return display_preinfusion_error(VALUE(preinfusion_fault));
            if (VALUE(pressure_fault) == 1) return "Pressure fault";
            if (VALUE(flow_control) == 1 && VALUE(flow_fault) == 1) return "Flow hold";
            if (VALUE(shot_loading) == 1 && isfinite(VALUE(stage_fraction))) {
                snprintf(buffer, size, "%.0f%%", VALUE(stage_fraction) * 100);
                return buffer;
            }
            if (frame.stage_count && frame.stage_entries) {
                snprintf(buffer, size, "%u / %u", frame.stage_entries, frame.stage_count);
                return buffer;
            }
            return "";
        case COFFEE_DISPLAY_FIELD_shot_secondary:
            if (VALUE(shot_loading) == 1) {
                if (!isfinite(frame.goal.projected_c)) return "Projected --";
                snprintf(buffer, size, "Projected %.1f C", frame.goal.projected_c);
                return buffer;
            }
            if (VALUE(bluetooth) != 1) return "Scale off";
            if (coffee_display_weight_objective(&frame)) {
                if (!isfinite(VALUE(pressure))) return "-- bar";
                snprintf(buffer, size, "%.1f bar", VALUE(pressure));
            } else {
                if (!isfinite(VALUE(yield_g))) return "-- g";
                snprintf(buffer, size, "%.1f g", VALUE(yield_g));
            }
            return buffer;
        case COFFEE_DISPLAY_FIELD_shot_pump:
            if (VALUE(pump_fault) == 1) return "Pump fault";
            if (VALUE(shot_loading) == 1) {
                if (VALUE(bluetooth) != 1) return "Scale off";
                if (!isfinite(VALUE(heater))) return "Heat --";
                snprintf(buffer, size, "Heat %.0f%%", VALUE(heater));
                return buffer;
            }
            if (coffee_display_profile_pump(&frame) == COFFEE_PROFILE_PUMP_DRIVE) {
                if (!isfinite(VALUE(pressure))) return "-- bar";
                snprintf(buffer, size, "%.1f bar", VALUE(pressure));
            } else {
                if (!isfinite(VALUE(pump))) return "Pump --";
                snprintf(buffer, size, "Pump %.0f%%", VALUE(pump));
            }
            return buffer;
        case COFFEE_DISPLAY_FIELD_objective_reading: {
            if (VALUE(shot_loading) == 1) {
                if (!isfinite(VALUE(temperature))) return "-- C";
                snprintf(buffer, size, "%.1f C", VALUE(temperature));
                return buffer;
            }
            const int pump = coffee_display_profile_pump(&frame);
            const bool weight = coffee_display_weight_objective(&frame);
            const double reading = pump == COFFEE_PROFILE_PUMP_DRIVE ? VALUE(pump) :
                pump == COFFEE_PROFILE_PUMP_WATER_FLOW ? VALUE(estimated_flow) :
                weight ? VALUE(yield_g) : VALUE(pressure);
            if (!isfinite(reading) || (weight && VALUE(bluetooth) != 1)) return "--";
            if (pump == COFFEE_PROFILE_PUMP_DRIVE) snprintf(buffer, size, "%.0f %%", reading);
            else snprintf(buffer, size, "%.1f %s", reading, weight ? "g" :
                pump == COFFEE_PROFILE_PUMP_WATER_FLOW ? "est. mL/s" : "bar");
            return buffer;
        }
        case COFFEE_DISPLAY_FIELD_recipe_name: return frame.recipe_name[0] ? frame.recipe_name : "—";
        case COFFEE_DISPLAY_FIELD_timestamp: return frame.timestamp;
        case COFFEE_DISPLAY_FIELD_firmware: return coffee_firmware_version;
        case COFFEE_DISPLAY_FIELD_override_label: return VALUE(override) ? "OVR ON" : "OVR OFF";
        case COFFEE_DISPLAY_FIELD_temperature_label:
            if (VALUE(review_page) == 1) {
                if (!isfinite(VALUE(temperature_min)) || !isfinite(VALUE(temperature_max))) return "--/--C";
                snprintf(buffer, size, "%.1f/%.1fC", VALUE(temperature_min), VALUE(temperature_max));
            } else {
                if (!isfinite(VALUE(temperature))) return "--.-C";
                snprintf(buffer, size, "%.1fC", VALUE(temperature));
            }
            return buffer;
        case COFFEE_DISPLAY_FIELD_flow_label:
            if (!VALUE(flow_control)) return "OFF";
            if (VALUE(flow_fault)) return "HOLD";
            if (!VALUE(brew)) return "ARM";
            switch ((int)VALUE(flow_state)) {
                case COFFEE_PUMP_FLOW_TRACKING: return "ON";
                case COFFEE_PUMP_FLOW_AT_LIMIT: return "LIM";
                case COFFEE_PUMP_FLOW_WAITING_FOR_ONSET:
                case COFFEE_PUMP_FLOW_WAITING_FOR_DELAY:
                case COFFEE_PUMP_FLOW_WAITING_FOR_FLOW: return "WAIT";
                case COFFEE_PUMP_FLOW_CALIBRATION_MISSING: return "CAL";
                case COFFEE_PUMP_FLOW_STALE:
                    return (int)VALUE(flow_reason) == COFFEE_PUMP_FLOW_REASON_PRESSURE_STALE ? "P?" : "HOLD";
                default: return "HOLD";
            }
        case COFFEE_DISPLAY_FIELD_shot_label:
            if (VALUE(shot_loading) == 1) return "HEAT LOADING";
            if (!isfinite(VALUE(total_time))) return "SHOT --";
            snprintf(buffer, size, "SHOT %.1fs", VALUE(total_time)); return buffer;
        case COFFEE_DISPLAY_FIELD_preinfusion_error:
            return display_preinfusion_error(VALUE(preinfusion_fault));
        case COFFEE_DISPLAY_FIELD_steam_label:
            if (!VALUE(steam_override)) return "Temp OFF";
            if (!VALUE(steam_active)) return "Temp ON - paused";
            snprintf(buffer, size, "Temp ON %.1fC", VALUE(steam_target)); return buffer;
        case COFFEE_DISPLAY_FIELD_cleaning_label:
            snprintf(buffer, size, "Flushes %.0f%s", VALUE(cleaning_count),
                VALUE(cleaning_uncertain) ? "+" : ""); return buffer;
        case COFFEE_DISPLAY_FIELD_mode_label:
            if (VALUE(staged) == 1) {
                snprintf(buffer, size, "%u/%u", frame.stage_entries, frame.stage_count);
                return buffer;
            }
            if (frame.view == COFFEE_DISPLAY_PLAN) return "SHOT PLAN";
            if (frame.view == COFFEE_DISPLAY_STATISTICS) return "STATISTICS";
            if (VALUE(cleaning)) return "CLEANING";
            if (VALUE(steam)) return "STEAM";
            if (VALUE(flushing) == 1.0) return "FLUSHING";
            if (VALUE(brew)) return "BREW";
            if (VALUE(result)) return "LAST SHOT";
            if (VALUE(history)) return "HISTORY";
            return coffee_machine_temperature_label(frame.temperature_state);
        case COFFEE_DISPLAY_FIELD_flow_caption:
            if (VALUE(staged) == 1) return "CUP";
            return VALUE(review_page) ? "AVG" : "FLOW";
        case COFFEE_DISPLAY_FIELD_flow_readout:
            if (VALUE(staged) == 1) {
                if (!VALUE(bluetooth)) return "Scale off";
                if (!isfinite(VALUE(yield_g))) return "-- g";
                snprintf(buffer, size, "%.1fg", VALUE(yield_g));
            } else {
                if (!isfinite(VALUE(reading_flow))) return "--g/s";
                snprintf(buffer, size, "%.2fg/s", VALUE(reading_flow));
            }
            return buffer;
        case COFFEE_DISPLAY_FIELD_history_position:
            if (!isfinite(VALUE(index)) || !isfinite(VALUE(count))) return "-- / --";
            if (snprintf(buffer, size, "%.0f / %.0f", VALUE(index), VALUE(count)) > 6)
                snprintf(buffer, size, "%.0f/%.0f", VALUE(index), VALUE(count));
            return buffer;
        case COFFEE_DISPLAY_FIELD_control_label:
            return VALUE(steam) ? "TEMP" : "OVR";
        case COFFEE_DISPLAY_FIELD_control_value:
            if (VALUE(steam)) {
                if (!VALUE(steam_override)) return "OFF";
                if (!VALUE(steam_active)) return "PAUSED";
                return "ON";
            }
            return VALUE(override) ? "ON" : "OFF";
        case COFFEE_DISPLAY_FIELD_recipe_footer: {
            if (VALUE(staged) == 1) {
                const int pump = coffee_display_profile_pump(&frame);
                if (pump < 0) return "Target --";
                if (pump == COFFEE_PROFILE_PUMP_OFF) return "Pump off";
                const double target = pump == COFFEE_PROFILE_PUMP_TIME ?
                    VALUE(profile_goal_g) : VALUE(profile_target);
                if (!isfinite(target)) return "Target --";
                snprintf(buffer, size, "Target %.1f %s", target,
                    pump == COFFEE_PROFILE_PUMP_TIME ? "g" :
                    pump == COFFEE_PROFILE_PUMP_PRESSURE ? "bar" :
                    pump == COFFEE_PROFILE_PUMP_DRIVE ? "%" : "mL/s");
                return buffer;
            }
            char dose[12], output[12], duration[12], temperature[12];
            if (isfinite(VALUE(dose))) snprintf(dose, sizeof(dose), "%.0fg", VALUE(dose));
            else snprintf(dose, sizeof(dose), "--g");
            if (isfinite(VALUE(output))) snprintf(output, sizeof(output), "%.0fg", VALUE(output));
            else snprintf(output, sizeof(output), "--g");
            if (isfinite(VALUE(duration))) snprintf(duration, sizeof(duration), "%.0fs", VALUE(duration));
            else snprintf(duration, sizeof(duration), "--s");
            if (isfinite(VALUE(recipe_temperature)))
                snprintf(temperature, sizeof(temperature), "%.0fC", VALUE(recipe_temperature));
            else snprintf(temperature, sizeof(temperature), "--C");
            snprintf(buffer, size, "%s > %s > %s > %s",
                     dose, output, duration, temperature);
            return buffer;
        }
        default: return "";
    }
#undef VALUE
}

inline void display_resolve_command(coffee_display_ui_command_t &command,
                             const coffee_display_frame_t &frame) {
    if (!command.binding) return;
    if (command.opcode == COFFEE_DISPLAY_UI_TEXT || command.opcode == COFFEE_DISPLAY_UI_TEXT_RIGHT) {
        char text[COFFEE_DISPLAY_UI_TEXT_BYTES] = {};
        if (command.binding >= COFFEE_DISPLAY_FIELD_recipe_name) {
            char source_buffer[COFFEE_DISPLAY_UI_TEXT_BYTES];
            const char *source = display_bound_text(frame, command.binding, source_buffer, sizeof(source_buffer));
            snprintf(text, sizeof(text), command.payload.text, source);
        } else if (isfinite(frame.value[command.binding])) {
            snprintf(text, sizeof(text), command.payload.text, frame.value[command.binding]);
        } else coffee_text_copy(text, sizeof(text), (const char *)&command.args[2]);
        memcpy(command.payload.text, text, sizeof(text));
        memset(command.args + 2, 0, 4 * sizeof(command.args[0]));
    } else command.color = command.reserved == 1 ? (uint16_t)frame.value[command.binding] :
        display_binding_true(frame, command.binding) ? command.color : command.alternate_color;
    command.binding = 0;
}


#endif
