/* Standby. The last slot is the current Berlin day, even before its first shot. */
static void display_daily_shots(M5Canvas &canvas, const coffee_display_statistics_t &stats) {
    const int days = stats.day_count;
    if (!days) return;
    uint32_t peak = 0;
    for (int i = 0; i < days; ++i)
        if (stats.day_counts[i] > peak) peak = stats.day_counts[i];

    // Three equally spaced grid intervals, with whole shots on every tick.
    const uint32_t tick = peak ? 1 + (peak - 1) / 3 : 1;
    const int step = canvas.width() > canvas.height() ? 21 : 39;
    const int base = canvas.height() - 56;
    const int right = canvas.width() - 8;
    canvas.setFont(&fonts::DejaVu12);
    char text[12];
    snprintf(text, sizeof(text), "%lu", 3UL * tick);
    const int left = 13 + canvas.textWidth(text);
    for (int level = 0; level <= 3; ++level) {
        const int y = base - level * step;
        snprintf(text, sizeof(text), "%lu", static_cast<unsigned long>(level * tick));
        canvas.setTextColor(kDisplayMuted, kDisplayBackground);
        canvas.drawRightString(text, left - 8, y - 6);
        canvas.drawLine(left, y, right - 1, y, level ? kDisplayDayGrid : kDisplayLine);
    }

    const int span = right - left;
    int half = span / (3 * days);
    if (half > 11) half = 11;
    const int stride = (days + 6) / 7;
    for (int i = 0; i < days; ++i) {
        const int center = left + span * (2 * i + 1) / (2 * days);
        const bool today = i == days - 1;
        const uint32_t shots = stats.day_counts[i];
        if (shots) {
            int height = (static_cast<uint64_t>(shots) * step + tick / 2) / tick;
            if (height < 1) height = 1;
            canvas.fillRect(center - half, base - height, half * 2, height,
                            today ? kDisplayWeight : kDisplayDayBar);
            canvas.fillRect(center - half, base - height, half * 2, height < 2 ? 1 : 2,
                            today ? kDisplayAccent : kDisplayBlue);
        }
        // Keep the first and last dates and leave room for today's label.
        if (!today && (i % stride || days - 1 - i < stride)) continue;
        snprintf(text, sizeof(text), "%d", i + 1);
        const int width = canvas.textWidth(text);
        int x = center - width / 2;
        if (x + width > right) x = right - width;
        canvas.setTextColor(today ? kDisplayWeight : kDisplayMuted, kDisplayBackground);
        canvas.drawString(text, x, base + 6);
    }
}

void display_statistics_summary(M5Canvas &canvas,
                                const coffee_display_frame_t &frame) {
    const auto &stats = frame.statistics;
    if (!stats.loaded) return;
    const int width = canvas.width();
    const int height = canvas.height();
    const bool landscape = width > height;
    for (int month = 0; month < 2; ++month) {
        const int x = month ? width / 2 + 12 : 8;
        const int room = (month ? width - 6 : width / 2) - x;
        const char *count = month ? stats.month_count : stats.today_count;
        const char *unit = strcmp(count, "1") == 0 ? "shot" : "shots";
        const char *dose = month ? stats.month_dose : stats.today_dose;
        canvas.setFont(landscape ? &fonts::DejaVu18 : &fonts::DejaVu12);
        canvas.setTextColor(month ? kDisplayMuted : kDisplayWeight, kDisplayBackground);
        canvas.drawString(month ? stats.month_name : "Today", x, landscape ? 34 : 39);
        canvas.setFont(&fonts::DejaVu12);
        const int available = room - canvas.textWidth(unit) - 4;
        int y = 54;
        canvas.setFont(&fonts::DejaVu40);
        if (canvas.textWidth(count) > available) {
            canvas.setFont(&fonts::DejaVu24);
            y = 66;
        }
        if (canvas.textWidth(count) > available) {
            canvas.setFont(&fonts::DejaVu12);
            y = 75;
        }
        canvas.setTextColor(kDisplayText, kDisplayBackground);
        canvas.drawString(count, x - 2, y);
        const int unit_x = x + canvas.textWidth(count) + 3;
        canvas.setFont(&fonts::DejaVu12);
        canvas.setTextColor(kDisplayMuted, kDisplayBackground);
        if (unit_x + canvas.textWidth(unit) <= x + room)
            canvas.drawString(unit, unit_x, 75);
        char text[sizeof(stats.today_dose) + sizeof(" coffee")];
        snprintf(text, sizeof(text), "%s coffee", dose);
        canvas.setTextColor(kDisplayWeight, kDisplayBackground);
        if (canvas.textWidth(dose) > room) canvas.setFont(&fonts::DejaVu9);
        canvas.drawString(canvas.textWidth(text) <= room ? text : dose, x, 93);
    }
    display_daily_shots(canvas, stats);
    canvas.drawLine(8, height - 31, width - 8, height - 31, kDisplayLine);
    canvas.setTextColor(kDisplayMuted, kDisplayBackground);
    canvas.drawSmoothLine(8, height - 14, 13, height - 19, kDisplayMuted);
    canvas.drawSmoothLine(13, height - 19, 18, height - 14, kDisplayMuted);
    canvas.drawString("Swipe up for statistics", 28, height - 22);
}
