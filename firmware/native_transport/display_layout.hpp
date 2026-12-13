#pragma once

#include "data_plane.h"

// The display owns a detached copy. Publication and snapshot take the UI
// mutex only while accessing the mailbox, never while drawing the frame.
struct DisplayLayout {
    coffee_display_ui_command_t commands[COFFEE_DISPLAY_UI_MAX_COMMANDS];
    coffee_display_ui_graph_t graph;
    uint32_t generation, geometry_generation;
    uint16_t count;

    void publish(const coffee_display_ui_command_t *input, size_t length,
                 const coffee_display_ui_graph_t *trace, uint32_t geometry) {
        const size_t bytes = length * sizeof(*input);
        // The parser zeroes each command, including unused text and arguments.
        if (count == length && geometry_generation == geometry &&
            memcmp(commands, input, bytes) == 0 &&
            (!trace || memcmp(&graph, trace, sizeof(graph)) == 0)) return;
        memcpy(commands, input, bytes);
        if (trace) graph = *trace;
        else memset(&graph, 0, sizeof(graph));
        count = static_cast<uint16_t>(length);
        geometry_generation = geometry;
        ++generation;
    }

    bool snapshot(DisplayLayout &out, uint32_t geometry) const {
        if (!count || geometry_generation != geometry) return false;
        if (out.generation != generation || out.geometry_generation != geometry) {
            memcpy(out.commands, commands, count * sizeof(commands[0]));
            out.graph = graph;
            out.count = count;
            out.geometry_generation = geometry;
            out.generation = generation;
        }
        return true;
    }
};

struct DisplayMailbox {
    coffee_display_ui_command_t parser[COFFEE_DISPLAY_UI_MAX_COMMANDS];
    coffee_display_ui_graph_t parser_graph;
    DisplayLayout published;
};

static_assert(sizeof(DisplayLayout) <= 16 * 1024, "keep a layout within 16 KiB");
