#ifndef COFFEE_DISPLAY_TEST_BINDINGS_HPP
#define COFFEE_DISPLAY_TEST_BINDINGS_HPP
#include <assert.h>
#include "display_bindings.hpp"

// Exercise a one-command paint pass through the same interpreter as the panel.
inline void display_resolve_command(coffee_display_ui_command_t &command,
                                    const coffee_display_frame_t &frame) {
    static const coffee_display_model_t model = {};
    DisplayPass pass = {
        0, &frame, &model, nullptr, frame.view == COFFEE_DISPLAY_PLAN ? &frame.plan : nullptr,
        nullptr, frame.view == COFFEE_DISPLAY_BREW ? &frame.goal : nullptr,
        &command, 1, true, {},
    };
    coffee_text_copy(pass.firmware, sizeof(pass.firmware), coffee_firmware_version);
    coffee_display_cursor_t cursor = {};
    DisplayCoefficient coefficient = {};
    const auto action = coffee_display_next(&pass, &cursor, &coefficient);
    assert(action == DisplayAction::Primitive || action == DisplayAction::PanelText);
    command = cursor.command;
    assert(coffee_display_next(&pass, &cursor, &coefficient) == DisplayAction::Done);
}

inline const char *display_bound_text(const coffee_display_frame_t &frame, unsigned field,
                                      char *out, size_t capacity) {
    coffee_display_ui_command_t command = {};
    command.opcode = COFFEE_DISPLAY_UI_TEXT;
    command.binding = field;
    strcpy(command.payload.text, "%s");
    display_resolve_command(command, frame);
    coffee_text_copy(out, capacity, command.payload.text);
    return out;
}

inline bool display_binding_true(const coffee_display_frame_t &frame, unsigned field) {
    coffee_display_ui_command_t command = {};
    command.opcode = COFFEE_DISPLAY_UI_FILL_SCREEN;
    command.binding = field;
    command.color = 1;
    display_resolve_command(command, frame);
    return command.color != 0;
}
#endif
