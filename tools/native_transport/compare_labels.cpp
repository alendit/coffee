// Compare complete emitted commands with the upstream renderer, including
// the bytes after the terminator that participate in the repaint signature.
#include "display_test_bindings.hpp"
#include "original_objectives.h"
#undef COFFEE_DISPLAY_BINDINGS_HPP
#define display_binding_true original_true
#define display_bound_text original_text
#define display_resolve_command original_resolve
#include "original_bindings.hpp"
#undef display_binding_true
#undef display_bound_text
#undef display_resolve_command

extern "C" const char coffee_firmware_version[] = "20261204091532";
static uint32_t seed = 1551;
static uint32_t next() {
    seed ^= seed << 13;
    seed ^= seed >> 17;
    seed ^= seed << 5;
    return seed;
}

int main() {
    unsigned total = 0;
    for (unsigned i = 0; i < 2048; ++i) {
        coffee_display_frame_t frame = {};
        frame.view = i & 1 ? COFFEE_DISPLAY_BREW : (i / 2) % 8;
        frame.temperature_state = (i / 16) % 7;
        for (auto &value : frame.value) {
            switch (next() % 6) {
                case 0: value = NAN; break;
                case 1: case 2: value = 0; break;
                case 3: case 4: value = 1; break;
                default: value = (int(next() % 10000) - 3400) / 8.; break;
            }
        }
#define FIELD(name) frame.value[COFFEE_DISPLAY_FIELD_##name]
        FIELD(flow_state) = next() % 15;
        FIELD(flow_reason) = next() % 2 ? 16 : 0;
        FIELD(preinfusion_fault) = next() % 7 < 5 ? 0 : next() % 5;
        FIELD(profile_pump) = next() % 6 - 1.0;
        FIELD(shot_loading) = frame.view == COFFEE_DISPLAY_BREW && next() % 9 == 0;
        if (frame.view == COFFEE_DISPLAY_BREW) {
            frame.goal.target_ms = next() % 2 ? next() : 0;
            frame.goal.exit_ms = next() % 2 ? next() % 60000 : 0;
            frame.goal.value = next() % 8 ? float(next() % 5000) / 16 : NAN;
            frame.goal.projected_c = next() % 2 ? 93.25f : NAN;
        }
        if (i % 3) strcpy(frame.recipe_name, "Café de Colombia");
        if (i % 5) strcpy(frame.timestamp, "08:19");
        if (i % 7 == 0) strcpy(frame.review_stop, "Timeout");
        if (i % 4) {
            frame.stage_entries = next() % 8;
            frame.stage_count = next() % 8;
        }
        for (auto &sample : frame.graph.pump_trace) sample = i % 4 ? next() % 128 : 255;
        for (unsigned field = 1; field < COFFEE_DISPLAY_FIELD_COUNT; ++field) {
            coffee_display_ui_command_t command = {};
            command.opcode = (i & 8) ? COFFEE_DISPLAY_UI_TEXT_RIGHT : COFFEE_DISPLAY_UI_TEXT;
            command.binding = field;
            memcpy(command.args + 2, "missing", 8);
            const char *number[] = {"%.0f", "%+07.1f%%", "%% %-9.5f C", "%f", "% 20.12f"};
            const char *text[] = {"%s", " %-9.5s %%", "[%20s]", "%s", "%s"};
            strcpy(command.payload.text, field < COFFEE_DISPLAY_FIELD_recipe_name
                ? number[next() % 5] : text[next() % 5]);
            auto original = command;
            original_resolve(original, frame);
            display_resolve_command(command, frame);
            if (memcmp(&command, &original, sizeof(command))) {
                fprintf(stderr, "case %u field %u '%s' vs '%s'\n", i, field,
                        command.payload.text, original.payload.text);
                return 1;
            }
            ++total;
        }
    }
    printf("PASS display bindings, %u emitted commands\n", total);
}
