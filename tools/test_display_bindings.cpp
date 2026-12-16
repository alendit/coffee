#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "native_transport/display_test_bindings.hpp"

extern "C" const char coffee_firmware_version[] = "test-version";

static coffee_display_ui_command_t text_binding(unsigned field,
                                                const char *format,
                                                const char *missing) {
    coffee_display_ui_command_t command = {};
    command.opcode = COFFEE_DISPLAY_UI_TEXT;
    command.binding = static_cast<uint8_t>(field);
    strncpy(command.payload.text, format, sizeof(command.payload.text) - 1);
    size_t capacity = sizeof(command.args) - 2 * sizeof(command.args[0]);
    assert(strlen(missing) + 1 <= capacity);
    memcpy(command.args + 2, missing, strlen(missing) + 1);
    return command;
}

int main(void) {
    coffee_display_model_t model;
    coffee_display_model_init(&model);
    coffee_display_frame_t frame = model.frame;

    {
        coffee_display_ui_command_t commands[2] = {};
        commands[0].opcode = COFFEE_DISPLAY_UI_FILL_SCREEN;
        auto &bound = commands[1];
        const char *invalid[] = {"%s", "%n", "%*f", "%f%f", "%%", "trailing %", "%.1f%"};
        for (auto format : invalid) {
            bound = text_binding(COFFEE_DISPLAY_FIELD_temperature, format, "--");
            assert(coffee_display_link(commands, 2) < 0);
            assert(!coffee_display_validate(commands, 2, 320, 240, false));
        }
        frame.value[COFFEE_DISPLAY_FIELD_temperature] = 1.25;
        bound = text_binding(COFFEE_DISPLAY_FIELD_temperature, "%02147483647.1f", "--");
        assert(coffee_display_link(commands, 2) == 0);
        assert(coffee_display_validate(commands, 2, 320, 240, false));
        display_resolve_command(bound, frame);
        assert(!strcmp(bound.payload.text, "00000000000000000000000"));
        bound = text_binding(COFFEE_DISPLAY_FIELD_temperature, "%% %.2147483647f", "--");
        display_resolve_command(bound, frame);
        assert(!strcmp(bound.payload.text, "% 1.2500000000000000000"));
    }

    {
        auto idle = frame;
        char buffer[COFFEE_DISPLAY_UI_TEXT_BYTES];
        auto label = [&](unsigned field) {
            return display_bound_text(idle, field, buffer, sizeof(buffer));
        };
        idle.temperature_state = COFFEE_MACHINE_TIMER_WARMING;
        idle.value[COFFEE_DISPLAY_FIELD_temperature] = 73.1;
        idle.value[COFFEE_DISPLAY_FIELD_flow_control] = 1;
        idle.value[COFFEE_DISPLAY_FIELD_override] = 1;
        assert(!strcmp(label(COFFEE_DISPLAY_FIELD_thermal_title), "Preheating"));
        assert(!strcmp(label(COFFEE_DISPLAY_FIELD_thermal_reading), "73.1 C"));
        assert(!strcmp(label(COFFEE_DISPLAY_FIELD_thermal_override), "Override on"));
        assert(!strcmp(label(COFFEE_DISPLAY_FIELD_thermal_warning), ""));
        assert(!display_binding_true(idle, COFFEE_DISPLAY_FIELD_thermal_warning));
        idle.temperature_state = COFFEE_MACHINE_TIMER_READY;
        assert(!strcmp(label(COFFEE_DISPLAY_FIELD_thermal_title), "Ready"));
        idle.value[COFFEE_DISPLAY_FIELD_steam] = 1;
        idle.value[COFFEE_DISPLAY_FIELD_steam_override] = 0;
        assert(!strcmp(label(COFFEE_DISPLAY_FIELD_thermal_title), "Steam"));
        assert(!strcmp(label(COFFEE_DISPLAY_FIELD_thermal_override), "Override off"));
        idle.value[COFFEE_DISPLAY_FIELD_steam_override] = 1;
        idle.value[COFFEE_DISPLAY_FIELD_steam_active] = 0;
        assert(!strcmp(label(COFFEE_DISPLAY_FIELD_thermal_override), "Override paused"));
        idle.value[COFFEE_DISPLAY_FIELD_steam_active] = 1;
        assert(!strcmp(label(COFFEE_DISPLAY_FIELD_thermal_override), "Override on"));
        idle.value[COFFEE_DISPLAY_FIELD_steam] = 0;
        idle.temperature_state = COFFEE_MACHINE_TIMER_COOLING;
        assert(!strcmp(label(COFFEE_DISPLAY_FIELD_thermal_title), "Cooling down"));
        idle.value[COFFEE_DISPLAY_FIELD_bluetooth_enabled] = 1;
        idle.value[COFFEE_DISPLAY_FIELD_bluetooth] = 0;
        assert(!strcmp(label(COFFEE_DISPLAY_FIELD_thermal_warning), "Scale off"));
        assert(display_binding_true(idle, COFFEE_DISPLAY_FIELD_thermal_warning));
        idle.value[COFFEE_DISPLAY_FIELD_flow_fault] = 1;
        assert(!strcmp(label(COFFEE_DISPLAY_FIELD_thermal_warning), "Flow hold"));
        idle.value[COFFEE_DISPLAY_FIELD_pressure_fault] = 1;
        assert(!strcmp(label(COFFEE_DISPLAY_FIELD_thermal_warning), "Pressure fault"));
        idle.value[COFFEE_DISPLAY_FIELD_pump_fault] = 1;
        assert(!strcmp(label(COFFEE_DISPLAY_FIELD_thermal_warning), "Pump/sensor"));
        idle.value[COFFEE_DISPLAY_FIELD_preinfusion_fault] = 3;
        assert(!strcmp(label(COFFEE_DISPLAY_FIELD_thermal_warning), "STOP REQUEST FAILED"));
        assert(display_binding_true(idle, COFFEE_DISPLAY_FIELD_thermal_warning));
    }

    frame.value[COFFEE_DISPLAY_FIELD_temperature] = 93.6;
    coffee_display_ui_command_t temperature = text_binding(
        COFFEE_DISPLAY_FIELD_temperature, "%.1f C", "--.- C");
    display_resolve_command(temperature, frame);
    assert(temperature.binding == 0);
    assert(strcmp(temperature.payload.text, "93.6 C") == 0);

    frame.value[COFFEE_DISPLAY_FIELD_temperature] = 80.5;
    temperature = text_binding(COFFEE_DISPLAY_FIELD_temperature,
                               "%.1f C", "--.- C");
    display_resolve_command(temperature, frame);
    assert(strcmp(temperature.payload.text, "80.5 C") == 0);

    frame.value[COFFEE_DISPLAY_FIELD_temperature] = NAN;
    temperature = text_binding(COFFEE_DISPLAY_FIELD_temperature,
                               "%.1f C", "--.- C");
    display_resolve_command(temperature, frame);
    assert(strcmp(temperature.payload.text, "--.- C") == 0);

    frame.value[COFFEE_DISPLAY_FIELD_mode_elapsed] = 6.5;
    coffee_display_ui_command_t mode_elapsed = text_binding(
        COFFEE_DISPLAY_FIELD_mode_elapsed, "%.1f", "--.-");
    display_resolve_command(mode_elapsed, frame);
    assert(strcmp(mode_elapsed.payload.text, "6.5") == 0);
    frame.value[COFFEE_DISPLAY_FIELD_mode_elapsed] = NAN;
    mode_elapsed = text_binding(COFFEE_DISPLAY_FIELD_mode_elapsed,
                                "%.1f", "--.-");
    display_resolve_command(mode_elapsed, frame);
    assert(strcmp(mode_elapsed.payload.text, "--.-") == 0);

    strncpy(frame.recipe_name, "Light Roast", sizeof(frame.recipe_name) - 1);
    coffee_display_ui_command_t recipe = text_binding(
        COFFEE_DISPLAY_FIELD_recipe_name, "%s", "--");
    display_resolve_command(recipe, frame);
    assert(strcmp(recipe.payload.text, "Light Roast") == 0);

    frame.value[COFFEE_DISPLAY_FIELD_history] = 1.0;
    frame.value[COFFEE_DISPLAY_FIELD_review_page] = 1.0;
    frame.value[COFFEE_DISPLAY_FIELD_cleaning] = 0.0;
    frame.value[COFFEE_DISPLAY_FIELD_steam] = 0.0;
    frame.value[COFFEE_DISPLAY_FIELD_brew] = 0.0;
    frame.value[COFFEE_DISPLAY_FIELD_result] = 0.0;
    char review_text[48];
    assert(strcmp(display_bound_text(frame, COFFEE_DISPLAY_FIELD_mode_label,
        review_text, sizeof(review_text)), "HISTORY") == 0);
    frame.value[COFFEE_DISPLAY_FIELD_result] = 1.0;
    frame.value[COFFEE_DISPLAY_FIELD_history] = 0.0;
    assert(strcmp(display_bound_text(frame, COFFEE_DISPLAY_FIELD_mode_label,
        review_text, sizeof(review_text)), "LAST SHOT") == 0);
    assert(strcmp(display_bound_text(frame, COFFEE_DISPLAY_FIELD_flow_caption,
        review_text, sizeof(review_text)), "AVG") == 0);
    frame.value[COFFEE_DISPLAY_FIELD_index] = 3;
    frame.value[COFFEE_DISPLAY_FIELD_count] = 18;
    assert(strcmp(display_bound_text(frame, COFFEE_DISPLAY_FIELD_history_position,
        review_text, sizeof(review_text)), "3 / 18") == 0);
    frame.value[COFFEE_DISPLAY_FIELD_index] = 125;
    frame.value[COFFEE_DISPLAY_FIELD_count] = 416;
    assert(strcmp(display_bound_text(frame, COFFEE_DISPLAY_FIELD_history_position,
        review_text, sizeof(review_text)), "125/416") == 0);
    frame.value[COFFEE_DISPLAY_FIELD_result] = 0.0;
    frame.value[COFFEE_DISPLAY_FIELD_history] = 1.0;
    frame.value[COFFEE_DISPLAY_FIELD_temperature_min] = 88.5;
    frame.value[COFFEE_DISPLAY_FIELD_temperature_max] = 96.2;
    coffee_display_ui_command_t history_temperature = text_binding(
        COFFEE_DISPLAY_FIELD_temperature_label, "%s", "--");
    display_resolve_command(history_temperature, frame);
    assert(strcmp(history_temperature.payload.text, "88.5/96.2C") == 0);

    frame.value[COFFEE_DISPLAY_FIELD_shot_loading] = 1.0;
    coffee_display_ui_command_t shot_label = text_binding(
        COFFEE_DISPLAY_FIELD_shot_label, "%s", "--");
    display_resolve_command(shot_label, frame);
    assert(strcmp(shot_label.payload.text, "HEAT LOADING") == 0);
    frame.value[COFFEE_DISPLAY_FIELD_shot_loading] = 0.0;
    frame.value[COFFEE_DISPLAY_FIELD_total_time] = 5.0;
    shot_label = text_binding(COFFEE_DISPLAY_FIELD_shot_label, "%s", "--");
    display_resolve_command(shot_label, frame);
    assert(strcmp(shot_label.payload.text, "SHOT 5.0s") == 0);

    // Time priority can have a stage goal distinct from recipe yield
    // and from the sequencer's changing cup-flow setpoint.
    auto shot_frame = frame;
    shot_frame.value[COFFEE_DISPLAY_FIELD_staged] = 1;
    shot_frame.value[COFFEE_DISPLAY_FIELD_profile_pump] = COFFEE_PROFILE_PUMP_TIME;
    shot_frame.value[COFFEE_DISPLAY_FIELD_output] = 36;
    shot_frame.value[COFFEE_DISPLAY_FIELD_profile_target] = 1.2;
    shot_frame.value[COFFEE_DISPLAY_FIELD_profile_goal_g] = 12;
    shot_frame.value[COFFEE_DISPLAY_FIELD_bluetooth] = 1;
    shot_frame.value[COFFEE_DISPLAY_FIELD_yield_g] = 4.5;
    auto reading = [&](unsigned field) {
        auto command = text_binding(field, "%s", "--");
        display_resolve_command(command, shot_frame);
        return command;
    };
    assert(!strcmp(reading(COFFEE_DISPLAY_FIELD_shot_target).payload.text, "Target 12.0 g"));
    assert(!strcmp(reading(COFFEE_DISPLAY_FIELD_objective_reading).payload.text, "4.5 g"));
    shot_frame.value[COFFEE_DISPLAY_FIELD_bluetooth] = 0;
    assert(!strcmp(reading(COFFEE_DISPLAY_FIELD_objective_reading).payload.text, "--"));
    assert(!strcmp(reading(COFFEE_DISPLAY_FIELD_shot_secondary).payload.text, "Scale off"));
    // The enabled brew override used to obscure both the stage and Flow hold.
    shot_frame.value[COFFEE_DISPLAY_FIELD_override] = 1;
    shot_frame.stage_count = 4;
    shot_frame.stage_entries = 3;
    assert(!strcmp(reading(COFFEE_DISPLAY_FIELD_shot_warning).payload.text, "3 / 4"));
    shot_frame.stage_count = shot_frame.stage_entries = 0;
    shot_frame.value[COFFEE_DISPLAY_FIELD_staged] = 0;
    assert(!strcmp(reading(COFFEE_DISPLAY_FIELD_shot_warning).payload.text, ""));
    shot_frame.value[COFFEE_DISPLAY_FIELD_flow_control] = 1;
    shot_frame.value[COFFEE_DISPLAY_FIELD_flow_fault] = 1;
    assert(!strcmp(reading(COFFEE_DISPLAY_FIELD_shot_warning).payload.text, "Flow hold"));
    shot_frame.value[COFFEE_DISPLAY_FIELD_pressure_fault] = 1;
    assert(!strcmp(reading(COFFEE_DISPLAY_FIELD_shot_warning).payload.text, "Pressure fault"));

    frame.value[COFFEE_DISPLAY_FIELD_steam_override] = 1.0;
    frame.value[COFFEE_DISPLAY_FIELD_steam_active] = 1.0;
    frame.value[COFFEE_DISPLAY_FIELD_steam_target] = 140.0;
    coffee_display_ui_command_t steam_label = text_binding(
        COFFEE_DISPLAY_FIELD_steam_label, "%s", "--");
    display_resolve_command(steam_label, frame);
    assert(strcmp(steam_label.payload.text, "Temp ON 140.0C") == 0);
    frame.value[COFFEE_DISPLAY_FIELD_steam_active] = 0.0;
    steam_label = text_binding(COFFEE_DISPLAY_FIELD_steam_label, "%s", "--");
    display_resolve_command(steam_label, frame);
    assert(strcmp(steam_label.payload.text, "Temp ON - paused") == 0);
    frame.value[COFFEE_DISPLAY_FIELD_steam_override] = 0.0;
    steam_label = text_binding(COFFEE_DISPLAY_FIELD_steam_label, "%s", "--");
    display_resolve_command(steam_label, frame);
    assert(strcmp(steam_label.payload.text, "Temp OFF") == 0);

    frame.value[COFFEE_DISPLAY_FIELD_override] = 1.0;
    coffee_display_ui_command_t override_label = text_binding(
        COFFEE_DISPLAY_FIELD_override_label, "%s", "--");
    display_resolve_command(override_label, frame);
    assert(strcmp(override_label.payload.text, "OVR ON") == 0);
    frame.value[COFFEE_DISPLAY_FIELD_override] = 0.0;
    override_label = text_binding(COFFEE_DISPLAY_FIELD_override_label,
                                  "%s", "--");
    display_resolve_command(override_label, frame);
    assert(strcmp(override_label.payload.text, "OVR OFF") == 0);

    frame.value[COFFEE_DISPLAY_FIELD_cleaning] = 0.0;
    frame.value[COFFEE_DISPLAY_FIELD_steam] = 1.0;
    frame.value[COFFEE_DISPLAY_FIELD_history] = 0.0;
    coffee_display_ui_command_t mode_label = text_binding(
        COFFEE_DISPLAY_FIELD_mode_label, "%s", "--");
    display_resolve_command(mode_label, frame);
    assert(strcmp(mode_label.payload.text, "STEAM") == 0);
    frame.value[COFFEE_DISPLAY_FIELD_steam] = 0.0;
    frame.value[COFFEE_DISPLAY_FIELD_brew] = 1.0;
    mode_label = text_binding(COFFEE_DISPLAY_FIELD_mode_label, "%s", "--");
    display_resolve_command(mode_label, frame);
    assert(strcmp(mode_label.payload.text, "BREW") == 0);
    frame.value[COFFEE_DISPLAY_FIELD_brew] = 0.0;
    frame.temperature_state = COFFEE_MACHINE_TIMER_WARMING;
    mode_label = text_binding(COFFEE_DISPLAY_FIELD_mode_label, "%s", "--");
    display_resolve_command(mode_label, frame);
    assert(strcmp(mode_label.payload.text, "PREHEATING") == 0);
    frame.temperature_state = COFFEE_MACHINE_TIMER_COOLING;
    mode_label = text_binding(COFFEE_DISPLAY_FIELD_mode_label, "%s", "--");
    display_resolve_command(mode_label, frame);
    assert(strcmp(mode_label.payload.text, "COOLING DOWN") == 0);
    frame.value[COFFEE_DISPLAY_FIELD_cleaning] = 1.0;
    mode_label = text_binding(COFFEE_DISPLAY_FIELD_mode_label, "%s", "--");
    display_resolve_command(mode_label, frame);
    assert(strcmp(mode_label.payload.text, "CLEANING") == 0);
    frame.value[COFFEE_DISPLAY_FIELD_cleaning] = 0.0;

    frame.value[COFFEE_DISPLAY_FIELD_cleaning] = 0.0;
    frame.value[COFFEE_DISPLAY_FIELD_steam] = 1.0;
    coffee_display_ui_command_t control_label = text_binding(
        COFFEE_DISPLAY_FIELD_control_label, "%s", "--");
    display_resolve_command(control_label, frame);
    assert(strcmp(control_label.payload.text, "TEMP") == 0);
    coffee_display_ui_command_t control_value = text_binding(
        COFFEE_DISPLAY_FIELD_control_value, "%s", "--");
    display_resolve_command(control_value, frame);
    assert(strcmp(control_value.payload.text, "OFF") == 0);
    frame.value[COFFEE_DISPLAY_FIELD_steam_override] = 1.0;
    frame.value[COFFEE_DISPLAY_FIELD_steam_active] = 1.0;
    control_value = text_binding(COFFEE_DISPLAY_FIELD_control_value, "%s", "--");
    display_resolve_command(control_value, frame);
    assert(strcmp(control_value.payload.text, "ON") == 0);

    frame.value[COFFEE_DISPLAY_FIELD_dose] = 18.0;
    frame.value[COFFEE_DISPLAY_FIELD_output] = 36.0;
    frame.value[COFFEE_DISPLAY_FIELD_duration] = 30.0;
    frame.value[COFFEE_DISPLAY_FIELD_recipe_temperature] = 94.0;
    coffee_display_ui_command_t footer = text_binding(
        COFFEE_DISPLAY_FIELD_recipe_footer, "%s", "--");
    display_resolve_command(footer, frame);
    assert(strcmp(footer.payload.text, "18g > 36g > 30s > 94C") == 0);

    coffee_display_ui_command_t reading_color = {};
    reading_color.opcode = COFFEE_DISPLAY_UI_FILL_CIRCLE;
    reading_color.binding = COFFEE_DISPLAY_FIELD_flow_reading_valid;
    reading_color.color = 0x7d37;
    reading_color.alternate_color = 0xa5d6;
    frame.value[COFFEE_DISPLAY_FIELD_flow] = 0.0;
    frame.value[COFFEE_DISPLAY_FIELD_flow_reading_valid] = 1.0;
    display_resolve_command(reading_color, frame);
    assert(reading_color.color == 0x7d37);
    reading_color.binding = COFFEE_DISPLAY_FIELD_average_flow_reading_valid;
    frame.value[COFFEE_DISPLAY_FIELD_average_flow] = 0.0;
    frame.value[COFFEE_DISPLAY_FIELD_average_flow_reading_valid] = 1.0;
    reading_color.color = 0x7d37;
    display_resolve_command(reading_color, frame);
    assert(reading_color.color == 0x7d37);
    frame.value[COFFEE_DISPLAY_FIELD_average_flow] = NAN;
    frame.value[COFFEE_DISPLAY_FIELD_average_flow_reading_valid] = 0.0;
    reading_color.binding = COFFEE_DISPLAY_FIELD_average_flow_reading_valid;
    reading_color.color = 0x7d37;
    display_resolve_command(reading_color, frame);
    assert(reading_color.color == 0xa5d6);
    reading_color.binding = COFFEE_DISPLAY_FIELD_pump_reading_valid;
    reading_color.color = 0xac3a;
    frame.value[COFFEE_DISPLAY_FIELD_pump] = 0.0;
    frame.value[COFFEE_DISPLAY_FIELD_pump_reading_valid] = 1.0;
    display_resolve_command(reading_color, frame);
    assert(reading_color.color == 0xac3a);
    frame.value[COFFEE_DISPLAY_FIELD_pump] = NAN;
    frame.value[COFFEE_DISPLAY_FIELD_pump_reading_valid] = 0.0;
    reading_color.binding = COFFEE_DISPLAY_FIELD_pump_reading_valid;
    reading_color.alternate_color = 0xa5d6;
    display_resolve_command(reading_color, frame);
    assert(reading_color.color == 0xa5d6);

    reading_color.binding = COFFEE_DISPLAY_FIELD_common_temperature_accent;
    reading_color.color = 0x9f18;
    reading_color.alternate_color = 0xfdee;
    frame.value[COFFEE_DISPLAY_FIELD_common_temperature_accent] = 0.0;
    display_resolve_command(reading_color, frame);
    assert(reading_color.color == 0xfdee);
    reading_color.binding = COFFEE_DISPLAY_FIELD_common_temperature_accent;
    reading_color.color = 0x9f18;
    frame.value[COFFEE_DISPLAY_FIELD_common_temperature_accent] = 1.0;
    display_resolve_command(reading_color, frame);
    assert(reading_color.color == 0x9f18);

    coffee_display_ui_command_t ready_color = {};
    ready_color.opcode = COFFEE_DISPLAY_UI_FILL_CIRCLE;
    ready_color.binding = COFFEE_DISPLAY_FIELD_ready;
    ready_color.color = 0x9f18;
    ready_color.alternate_color = 0xa5d6;
    frame.value[COFFEE_DISPLAY_FIELD_ready] = 1.0;
    display_resolve_command(ready_color, frame);
    assert(ready_color.color == 0x9f18);
    assert(ready_color.binding == 0);

    ready_color.binding = COFFEE_DISPLAY_FIELD_ready;
    ready_color.color = 0x9f18;
    frame.value[COFFEE_DISPLAY_FIELD_ready] = 0.0;
    display_resolve_command(ready_color, frame);
    assert(ready_color.color == 0xa5d6);

    ready_color.binding = COFFEE_DISPLAY_FIELD_ready;
    ready_color.color = 0x9f18;
    frame.value[COFFEE_DISPLAY_FIELD_ready] = NAN;
    display_resolve_command(ready_color, frame);
    assert(ready_color.color == 0xa5d6);
    assert(!display_binding_true(frame, COFFEE_DISPLAY_FIELD_ready));
    puts("native display binding witness: ok");
    return 0;
}
