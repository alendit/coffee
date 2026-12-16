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

static void display_set_font(M5Canvas &canvas, uint8_t font) {
    if (font == COFFEE_DISPLAY_UI_FONT_FONT0)
        canvas.setFont(&fonts::Font0);
    else if (font == COFFEE_DISPLAY_UI_FONT_DEJAVU9)
        canvas.setFont(&fonts::DejaVu9);
    else if (font == COFFEE_DISPLAY_UI_FONT_DEJAVU12)
        canvas.setFont(&fonts::DejaVu12);
    else if (font == COFFEE_DISPLAY_UI_FONT_DEJAVU18)
        canvas.setFont(&fonts::DejaVu18);
    else if (font == COFFEE_DISPLAY_UI_FONT_DEJAVU24)
        canvas.setFont(&fonts::DejaVu24);
    else if (font == COFFEE_DISPLAY_UI_FONT_DEJAVU56)
        canvas.setFont(&fonts::DejaVu56);
    else
        canvas.setFont(&fonts::DejaVu40);
}

void display_ui_apply(M5Canvas &canvas,
                      const coffee_display_ui_command_t &command) {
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
            display_set_font(canvas, command.font);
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
    }
}
