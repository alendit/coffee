bool display_ui_text_valid(const char *text) {
    if (text == nullptr) return false;
    bool terminated = false;
    for (size_t i = 0; i < COFFEE_DISPLAY_UI_TEXT_BYTES; ++i) {
        const unsigned char value = static_cast<unsigned char>(text[i]);
        if (value == 0) {
            terminated = true;
            break;
        }
        if (value < 0x20U) return false;
    }
    return terminated;
}

bool display_ui_point_valid(int16_t x, int16_t y,
                            uint16_t width, uint16_t height) {
    return x >= 0 && x < width && y >= 0 && y < height;
}

constexpr uint8_t kTaskGraphTemperature = 0x01;
constexpr uint8_t kTaskGraphHeat = 0x02;
constexpr uint8_t kTaskGraphPump = 0x04;
constexpr uint8_t kTaskGraphFlow = 0x08;
constexpr uint8_t kTaskGraphPressure = 0x10;
constexpr uint8_t kTaskGraphUnobserved = 254;
constexpr uint8_t kTaskGraphMissing = 255;
constexpr uint16_t kTaskGraphTemperatureColor = kDisplayAccent;
constexpr uint16_t kTaskGraphHeatColor = kDisplayAmber;
constexpr uint16_t kTaskGraphFlowColor = kDisplayWeight;
constexpr uint16_t kTaskGraphPumpColor = kDisplayPump;
constexpr uint16_t kTaskGraphPressureColor = kDisplayBlue;
constexpr uint16_t kTaskGraphFlowAxisColor = kTaskGraphFlowColor;
constexpr uint16_t kTaskGraphPressureAxisColor = kTaskGraphPressureColor;
constexpr uint16_t kTaskGraphLineColor = kDisplayGrid;
constexpr uint16_t kTaskGraphMutedColor = kDisplayMuted;
constexpr uint16_t kTaskGraphBackgroundColor = kDisplayBackground;
constexpr uint16_t kTaskGraphBloomColor = kDisplayStageSelected;

uint32_t display_ui_graph_u32_arg(
    const coffee_display_ui_command_t &command, size_t low_index) {
    const int16_t *args = low_index < 6 ? command.args :
        command.payload.graph_args + (low_index - 6U);
    const size_t index = low_index < 6 ? low_index : 0U;
    const uint32_t low = static_cast<uint16_t>(args[index]);
    const uint32_t high = static_cast<uint16_t>(args[index + 1U]);
    return low | (high << 16);
}

int display_ui_graph_temperature_y(int value, int minimum,
                                   int maximum, int top, int height) {
    const int denominator = maximum - minimum;
    const int numerator = (value - minimum) * height;
    const int lower = numerator / denominator;
    const int remainder = numerator % denominator;
    const int rounded = lower +
        (remainder * 2 > denominator ||
         (remainder * 2 == denominator && lower % 2 != 0) ? 1 : 0);
    const int y = top + height - rounded;
    return y < top ? top : y > top + height ? top + height : y;
}

int display_ui_graph_round_deci(int value) {
    const int quotient = value / 10;
    const int remainder = value % 10;
    if (remainder > 5 || (remainder == 5 && quotient % 2 != 0))
        return quotient + 1;
    if (remainder < -5 || (remainder == -5 && quotient % 2 != 0))
        return quotient - 1;
    return quotient;
}

bool display_ui_graph_temperature(const coffee_display_ui_graph_t &graph,
                                 size_t index, int *value,
                                 bool *unobserved) {
    const size_t offset = index * 4U;
    const uint16_t encoded = static_cast<uint16_t>(graph.trace[offset]) |
        static_cast<uint16_t>(graph.trace[offset + 1]) << 8;
    *unobserved = encoded == 0xfffeU;
    if (*unobserved) return false;
    if (encoded == 0xffffU || encoded > 1500U) return false;
    *value = encoded;
    return true;
}

bool display_ui_graph_flow_at(const coffee_display_ui_graph_t &graph,
                              size_t index, size_t last_index,
                              uint32_t *numerator, uint32_t *denominator) {
    const auto valid_at = [&graph, last_index](size_t sample) {
        return sample <= last_index &&
            graph.trace[sample * 4U + 3U] <= 250U;
    };
    if (valid_at(index)) {
        *numerator = graph.trace[index * 4U + 3U];
        *denominator = 1U;
        return true;
    }
    size_t previous = COFFEE_DISPLAY_UI_GRAPH_BINS;
    for (size_t sample = index; sample > 0; --sample) {
        if (valid_at(sample - 1U)) {
            previous = sample - 1U;
            break;
        }
    }
    size_t next = COFFEE_DISPLAY_UI_GRAPH_BINS;
    for (size_t sample = index + 1U; sample <= last_index; ++sample) {
        if (valid_at(sample)) {
            next = sample;
            break;
        }
    }
    if (previous == COFFEE_DISPLAY_UI_GRAPH_BINS &&
        next == COFFEE_DISPLAY_UI_GRAPH_BINS) return false;
    if (previous == COFFEE_DISPLAY_UI_GRAPH_BINS) {
        *numerator = graph.trace[next * 4U + 3U];
        *denominator = 1U;
        return true;
    }
    if (next == COFFEE_DISPLAY_UI_GRAPH_BINS) {
        *numerator = graph.trace[previous * 4U + 3U];
        *denominator = 1U;
        return true;
    }
    const uint32_t span = static_cast<uint32_t>(next - previous);
    const int32_t before = graph.trace[previous * 4U + 3U];
    const int32_t after = graph.trace[next * 4U + 3U];
    const int32_t interpolated = before * static_cast<int32_t>(span) +
        (after - before) * static_cast<int32_t>(index - previous);
    *numerator = static_cast<uint32_t>(interpolated);
    *denominator = span;
    return true;
}

void display_ui_graph_series(M5Canvas &canvas,
                             const coffee_display_ui_graph_t &graph,
                             uint8_t bit, uint16_t color,
                             int left, int top, int width, int height) {
    bool have_previous = false;
    int previous_x = 0;
    int previous_y = 0;
    for (size_t index = 0; index < COFFEE_DISPLAY_UI_GRAPH_BINS; ++index) {
        const size_t offset = index * 4U;
        const uint8_t encoded = bit == kTaskGraphPump ?
            graph.pump_trace[index] : graph.trace[offset + 2U];
        const bool unobserved = encoded == kTaskGraphUnobserved;
        const bool valid = !unobserved &&
            encoded != kTaskGraphMissing && encoded <= 100U;
        if (unobserved) continue;
        if (!valid) {
            have_previous = false;
            continue;
        }
        const int x = left + static_cast<int>(index) * width /
            (COFFEE_DISPLAY_UI_GRAPH_BINS - 1);
        const int y = top + height -
            static_cast<int>(encoded) * height / 100;
        if (!have_previous) canvas.fillCircle(x, y, 1, color);
        else canvas.drawLine(previous_x, previous_y, x, y, color);
        have_previous = true;
        previous_x = x;
        previous_y = y;
    }
}

void display_ui_graph_pressure_series(M5Canvas &canvas,
                                      const coffee_display_ui_graph_t &graph,
                                      int left, int top, int width, int height) {
    bool have_previous = false;
    int previous_x = 0;
    int previous_y = 0;
    for (size_t index = 0; index < COFFEE_DISPLAY_UI_GRAPH_BINS; ++index) {
        const uint8_t encoded = graph.pressure_trace[index];
        if (encoded == kTaskGraphUnobserved) continue;
        if (encoded == kTaskGraphMissing || encoded > 160U) {
            have_previous = false;
            continue;
        }
        const int x = left + static_cast<int>(index) * width /
            (COFFEE_DISPLAY_UI_GRAPH_BINS - 1);
        const int y = coffee_display_pressure_y(encoded, top, height);
        if (!have_previous) canvas.fillCircle(
            x, y, 1, kTaskGraphPressureColor);
        else canvas.drawLine(previous_x, previous_y, x, y,
                             kTaskGraphPressureColor);
        have_previous = true;
        previous_x = x;
        previous_y = y;
    }
}

void display_ui_draw_task_graph(M5Canvas &canvas,
                                const coffee_display_ui_command_t &command,
                                const coffee_display_ui_graph_t &graph) {
    const int mask = command.args[0];
    const bool pressure_axis = (mask & kTaskGraphPressure) != 0;
    coffee_display_graph_layout_t layout = {};
    if (!coffee_display_graph_layout_for_canvas(
            static_cast<uint16_t>(canvas.width()),
            static_cast<uint16_t>(canvas.height()), pressure_axis,
            &layout)) return;
    const int left = layout.left;
    const int top = layout.top;
    const int width = layout.width;
    const int height = layout.height;
    const int secondary_right = layout.right_axis_x;
    const int target_deci_c = command.args[1];
    const uint32_t target_ms = display_ui_graph_u32_arg(command, 2);
    const uint32_t observed_ms = display_ui_graph_u32_arg(command, 4);
    const uint32_t bloom_start_ms = display_ui_graph_u32_arg(command, 6);
    const uint32_t bloom_end_ms = display_ui_graph_u32_arg(command, 8);
    const uint32_t pump_start_ms = display_ui_graph_u32_arg(command, 11);
    const bool bloom_interval = command.payload.graph_args[4] != 0 &&
        target_ms != 0 &&
        bloom_end_ms > bloom_start_ms;
    const bool pump_start_marker = command.payload.graph_args[7] != 0 &&
        target_ms != 0;

    int minimum = 800;
    int maximum = 1050;
    if (target_deci_c != -32768) {
        minimum = target_deci_c - 200;
        if (minimum < 0) minimum = 0;
        maximum = target_deci_c + 50;
    } else {
        bool have_temperature = false;
        int value = 0;
        for (size_t index = 0; index < COFFEE_DISPLAY_UI_GRAPH_BINS; ++index) {
            bool unobserved = false;
            if (!display_ui_graph_temperature(graph, index, &value,
                                              &unobserved)) continue;
            if (!have_temperature) {
                minimum = value - 20;
                maximum = value + 20;
                have_temperature = true;
            } else {
                if (value - 20 < minimum) minimum = value - 20;
                if (value + 20 > maximum) maximum = value + 20;
            }
        }
    }
    for (size_t index = 0; index < COFFEE_DISPLAY_UI_GRAPH_BINS; ++index) {
        bool unobserved = false;
        int value = 0;
        if (!display_ui_graph_temperature(graph, index, &value,
                                          &unobserved)) continue;
        if (value - 10 < minimum) minimum = value - 10;
        if (value + 10 > maximum) maximum = value + 10;
    }

    if (bloom_interval) {
        const uint32_t start_ms = bloom_start_ms > target_ms ?
            target_ms : bloom_start_ms;
        const uint32_t end_ms = bloom_end_ms > target_ms ?
            target_ms : bloom_end_ms;
        const int start_x = left + static_cast<int>(
            (static_cast<uint64_t>(width) * start_ms + target_ms / 2U) /
            target_ms);
        const int end_x = left + static_cast<int>(
            (static_cast<uint64_t>(width) * end_ms + target_ms / 2U) /
            target_ms);
        if (end_x > start_x)
            canvas.fillRect(start_x, top, end_x - start_x, height,
                            kTaskGraphBloomColor);
    }
    const int middle = top + height / 2;
    canvas.drawLine(left, top, left + width, top, kTaskGraphLineColor);
    canvas.drawLine(left, middle, left + width, middle, kTaskGraphLineColor);
    canvas.drawLine(left, top + height, left + width, top + height,
                    kTaskGraphLineColor);
    canvas.setFont(&fonts::Font0);
    canvas.setTextColor(kTaskGraphTemperatureColor, kTaskGraphBackgroundColor);
    char label[24];
    {
        coffee_text_t output_text = coffee_text_begin(label, sizeof(label));
        coffee_text_signed(&output_text, display_ui_graph_round_deci(maximum));
        coffee_text_append(&output_text, "C");
    }
    canvas.drawString(label, layout.left_axis_x, layout.upper_axis_y[0]);
    {
        coffee_text_t output_text = coffee_text_begin(label, sizeof(label));
        coffee_text_signed(&output_text, display_ui_graph_round_deci(minimum));
        coffee_text_append(&output_text, "C");
    }
    canvas.drawString(label, layout.left_axis_x, layout.lower_axis_y[0]);
    canvas.setTextColor(kTaskGraphMutedColor, kTaskGraphBackgroundColor);
    canvas.drawString("0", left, layout.time_axis_y);
    {
        coffee_text_t output_text = coffee_text_begin(label, sizeof(label));
        coffee_text_unsigned(&output_text, static_cast<unsigned>((target_ms + 500U) / 1000U), 10, 0, 0);
        coffee_text_append(&output_text, "s");
    }
    canvas.drawRightString(label, left + width, layout.time_axis_y);
    if (pressure_axis) {
        canvas.setTextColor(kTaskGraphPressureAxisColor, kTaskGraphBackgroundColor);
        canvas.drawString("12bar", layout.left_axis_x,
                          layout.upper_axis_y[1]);
        canvas.drawString("0bar", layout.left_axis_x,
                          layout.lower_axis_y[1]);
        canvas.setTextColor(kTaskGraphMutedColor, kTaskGraphBackgroundColor);
    }
    if (mask & (kTaskGraphHeat | kTaskGraphPump)) {
        canvas.setTextColor(kTaskGraphMutedColor, kTaskGraphBackgroundColor);
        canvas.drawString("100%", secondary_right,
                          layout.upper_axis_y[0]);
        canvas.drawString("0%", secondary_right,
                          layout.lower_axis_y[0]);
    }
    if (mask & kTaskGraphFlow) {
        canvas.setTextColor(kTaskGraphFlowAxisColor, kTaskGraphBackgroundColor);
        canvas.drawString("2.5g/s", secondary_right,
                          layout.upper_axis_y[1]);
        canvas.drawString("0g/s", secondary_right,
                          layout.lower_axis_y[1]);
    }
    canvas.setTextColor(kTaskGraphMutedColor, kTaskGraphBackgroundColor);

    if (mask & kTaskGraphTemperature) {
        bool have_previous = false;
        int previous_x = 0;
        int previous_y = 0;
        for (size_t index = 0; index < COFFEE_DISPLAY_UI_GRAPH_BINS; ++index) {
            bool unobserved = false;
            int value = 0;
            const bool valid = display_ui_graph_temperature(
                graph, index, &value, &unobserved);
            if (unobserved) continue;
            if (!valid) {
                have_previous = false;
                continue;
            }
            const int x = left + static_cast<int>(index) * width /
                (COFFEE_DISPLAY_UI_GRAPH_BINS - 1);
            const int y = display_ui_graph_temperature_y(
                value, minimum, maximum, top, height);
            if (!have_previous) canvas.fillCircle(
                x, y, 1, kTaskGraphTemperatureColor);
            else canvas.drawLine(previous_x, previous_y, x, y,
                                 kTaskGraphTemperatureColor);
            have_previous = true;
            previous_x = x;
            previous_y = y;
        }
    }
    if (mask & kTaskGraphHeat) {
        display_ui_graph_series(canvas, graph, kTaskGraphHeat,
                                kTaskGraphHeatColor, left, top, width, height);
    }
    if (mask & kTaskGraphPump) {
        display_ui_graph_series(canvas, graph, kTaskGraphPump,
                                kTaskGraphPumpColor, left, top, width, height);
    }
    if ((mask & kTaskGraphFlow) && observed_ms > 0U && target_ms > 0U) {
        const uint32_t extent_ms = observed_ms > target_ms ? target_ms : observed_ms;
        const uint64_t scaled_index =
            static_cast<uint64_t>(extent_ms) *
            (COFFEE_DISPLAY_UI_GRAPH_BINS - 1U);
        size_t last_index = static_cast<size_t>(scaled_index / target_ms);
        if (last_index >= COFFEE_DISPLAY_UI_GRAPH_BINS)
            last_index = COFFEE_DISPLAY_UI_GRAPH_BINS - 1U;
        bool have_previous = false;
        int previous_x = 0;
        int previous_y = 0;
        for (size_t index = 0; index <= last_index; ++index) {
            uint32_t value_numerator = 0;
            uint32_t value_denominator = 1;
            if (!display_ui_graph_flow_at(graph, index, last_index,
                                          &value_numerator,
                                          &value_denominator))
                continue;
            const int x = left + static_cast<int>(index) * width /
                (COFFEE_DISPLAY_UI_GRAPH_BINS - 1);
            const uint32_t pixel_denominator = value_denominator * 250U;
            const uint32_t pixel_numerator = value_numerator * height;
            const int y = top + height - static_cast<int>(
                (pixel_numerator + pixel_denominator / 2U) /
                pixel_denominator);
            if (!have_previous) canvas.fillCircle(x, y, 1,
                                                  kTaskGraphFlowColor);
            else canvas.drawLine(previous_x, previous_y, x, y,
                                 kTaskGraphFlowColor);
            have_previous = true;
            previous_x = x;
            previous_y = y;
        }
        if (have_previous) {
            const uint64_t endpoint_pixels =
                static_cast<uint64_t>(width) * extent_ms + target_ms / 2U;
            const int endpoint_x = left + static_cast<int>(
                endpoint_pixels / target_ms);
            if (endpoint_x > previous_x) {
                canvas.drawLine(previous_x, previous_y, endpoint_x,
                                previous_y, kTaskGraphFlowColor);
            }
        }
    }
    if (pressure_axis) {
        display_ui_graph_pressure_series(canvas, graph, left, top, width, height);
    }
    if (pump_start_marker) {
        const uint32_t marker_ms = pump_start_ms > target_ms ?
            target_ms : pump_start_ms;
        const int marker_x = left + static_cast<int>(
            (static_cast<uint64_t>(width) * marker_ms + target_ms / 2U) /
            target_ms);
        canvas.drawLine(marker_x, top, marker_x, top + height,
                        kTaskGraphPumpColor);
    }
}

bool display_ui_command_valid(const coffee_display_ui_command_t &command,
                              uint16_t width, uint16_t height) {
    switch (command.opcode) {
        case COFFEE_DISPLAY_UI_WHEN:
            return command.binding > 0 && command.binding < COFFEE_DISPLAY_FIELD_COUNT &&
                command.args[0] >= 0 && command.args[0] < COFFEE_DISPLAY_UI_MAX_COMMANDS;
        case COFFEE_DISPLAY_UI_END_WHEN:
        case COFFEE_DISPLAY_UI_READY_GRAPH:
        case COFFEE_DISPLAY_UI_LIVE_GRAPH:
        case COFFEE_DISPLAY_UI_TEMPERATURE_GRAPH:
        case COFFEE_DISPLAY_UI_PLAN:
        case COFFEE_DISPLAY_UI_STATISTICS:
            return true;
        case COFFEE_DISPLAY_UI_FILL_SCREEN:
            return true;
        case COFFEE_DISPLAY_UI_TEXT_WRAP:
            return command.args[0] == 0 || command.args[0] == 1;
        case COFFEE_DISPLAY_UI_TEXT_COLOR:
            return true;
        case COFFEE_DISPLAY_UI_FONT:
            return command.font < COFFEE_DISPLAY_UI_FONT_COUNT;
        case COFFEE_DISPLAY_UI_TEXT_SIZE:
            return command.args[0] >= 250 && command.args[0] <= 4000;
        case COFFEE_DISPLAY_UI_TEXT:
        case COFFEE_DISPLAY_UI_TEXT_RIGHT:
            return display_ui_text_valid(command.payload.text) &&
                   display_ui_point_valid(command.args[0], command.args[1],
                                          width, height);
        case COFFEE_DISPLAY_UI_LINE:
            return display_ui_point_valid(command.args[0], command.args[1],
                                          width, height) &&
                   display_ui_point_valid(command.args[2], command.args[3],
                                          width, height);
        case COFFEE_DISPLAY_UI_CIRCLE:
        case COFFEE_DISPLAY_UI_FILL_CIRCLE:
            return display_ui_point_valid(command.args[0], command.args[1],
                                          width, height) &&
                   command.args[2] >= 0 && command.args[2] <= 32;
        case COFFEE_DISPLAY_UI_ARC:
            return display_ui_point_valid(command.args[0], command.args[1],
                                          width, height) &&
                   command.args[2] >= 0 && command.args[2] <= 32 &&
                   command.args[3] >= 0 && command.args[3] <= 32 &&
                   command.args[4] >= 0 && command.args[4] <= 360 &&
                   command.args[5] >= 0 && command.args[5] <= 360;
        case COFFEE_DISPLAY_UI_TASK_GRAPH: {
            constexpr uint8_t kTaskGraphDefaultMask = 0x1f;
            const uint32_t target_ms = display_ui_graph_u32_arg(command, 2);
            const uint32_t bloom_start_ms =
                display_ui_graph_u32_arg(command, 6);
            const uint32_t bloom_end_ms =
                display_ui_graph_u32_arg(command, 8);
            return command.args[0] >= 0 &&
                   command.args[0] <= kTaskGraphDefaultMask &&
                   (command.args[1] == -32768 ||
                    (command.args[1] >= 0 && command.args[1] <= 1500)) &&
                   (command.payload.graph_args[4] == 0 ||
                    (command.payload.graph_args[4] == 1 &&
                     bloom_end_ms > bloom_start_ms)) &&
                   target_ms >= 100U;
        }
    }
    return false;
}

coffee_display_timing::Snapshot display_timing_snapshot() {
    portENTER_CRITICAL(&s_lock);
    coffee_display_timing::Snapshot snapshot = {
        0, s_last_uart_activity_us, s_status.display_ui_last_publish_us,
        s_status.display_ui_generation, s_status.display_ui_available != 0,
        s_display_sleep_settings,
    };
    snapshot.now_us = now_us();
    portEXIT_CRITICAL(&s_lock);
    return snapshot;
}

void display_observe_uart_activity() {
    // Power policy follows native observation time, not possibly reordered RX
    // metadata. The original RX timestamps remain in the capture records.
    portENTER_CRITICAL(&s_lock);
    s_last_uart_activity_us = now_us();
    portEXIT_CRITICAL(&s_lock);
}

bool display_ui_stale_at(bool available, uint64_t published, uint64_t now) {
    return coffee_display_timing::ui_stale(available, published, now);
}

void display_ui_apply(M5Canvas &canvas,
                      const coffee_display_ui_command_t &command,
                      const coffee_display_ui_graph_t *graph) {
    switch (command.opcode) {
        case COFFEE_DISPLAY_UI_FILL_SCREEN:
            canvas.fillScreen(command.color);
            break;
        case COFFEE_DISPLAY_UI_TEXT_WRAP:
            canvas.setTextWrap(command.args[0] != 0);
            break;
        case COFFEE_DISPLAY_UI_TEXT_COLOR:
            canvas.setTextColor(command.color, command.background_color);
            break;
        case COFFEE_DISPLAY_UI_FONT: {
            if (command.font == COFFEE_DISPLAY_UI_FONT_FONT0)
                canvas.setFont(&fonts::Font0);
            else if (command.font == COFFEE_DISPLAY_UI_FONT_DEJAVU9)
                canvas.setFont(&fonts::DejaVu9);
            else if (command.font == COFFEE_DISPLAY_UI_FONT_DEJAVU12)
                canvas.setFont(&fonts::DejaVu12);
            else if (command.font == COFFEE_DISPLAY_UI_FONT_DEJAVU18)
                canvas.setFont(&fonts::DejaVu18);
            else if (command.font == COFFEE_DISPLAY_UI_FONT_DEJAVU24)
                canvas.setFont(&fonts::DejaVu24);
            else if (command.font == COFFEE_DISPLAY_UI_FONT_DEJAVU56)
                canvas.setFont(&fonts::DejaVu56);
            else
                canvas.setFont(&fonts::DejaVu40);
            break;
        }
        case COFFEE_DISPLAY_UI_TEXT_SIZE:
            canvas.setTextSize(static_cast<float>(command.args[0]) / 1000.0f);
            break;
        case COFFEE_DISPLAY_UI_TEXT:
            canvas.drawString(command.payload.text, command.args[0], command.args[1]);
            break;
        case COFFEE_DISPLAY_UI_TEXT_RIGHT:
            canvas.drawRightString(command.payload.text, command.args[0], command.args[1]);
            break;
        case COFFEE_DISPLAY_UI_LINE:
            if (command.args[4]) {
                canvas.drawSmoothLine(command.args[0], command.args[1], command.args[2],
                                      command.args[3], command.color);
            } else {
                canvas.drawLine(command.args[0], command.args[1], command.args[2],
                                command.args[3], command.color);
            }
            break;
        case COFFEE_DISPLAY_UI_CIRCLE:
            canvas.drawCircle(command.args[0], command.args[1], command.args[2],
                              command.color);
            break;
        case COFFEE_DISPLAY_UI_FILL_CIRCLE:
            canvas.fillCircle(command.args[0], command.args[1], command.args[2],
                              command.color);
            break;
        case COFFEE_DISPLAY_UI_ARC:
            canvas.drawArc(command.args[0], command.args[1], command.args[2],
                           command.args[3], command.args[4], command.args[5],
                           command.color);
            break;
        case COFFEE_DISPLAY_UI_TASK_GRAPH:
            if (graph != nullptr)
                display_ui_draw_task_graph(canvas, command, *graph);
            break;
    }
}
