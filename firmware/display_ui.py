"""Live-editable retained layout; compose runs on install/geometry changes.

Native drawValue bindings and when/endWhen conditions resolve on each frame.
"""
BACKGROUND, TEXT, MUTED, LINE = 0x10a2, 0xefbd, 0xa5d6, 0x3229
ACCENT, AMBER, PUMP_RED = 0x9f18, 0xfdee, 0xa269
FLOW, PUMP_REQUEST, PRESSURE = 0x53b1, 0x8b76, 0xc252
HEAT = AMBER
FLOW_ICON, PUMP_ICON, PRESSURE_ICON, HEAT_ICON = 0x7d37, 0xac3a, 0xdbb7, 0xcc50

# Settings forms use the same palette and numeric formatting. Their layout is
# rebuilt on edits; the live readings below are native bindings.
import math
try:
    from . import display_dimensions
except ImportError:
    import display_dimensions


def _configure_dimensions(snapshot):
    display_dimensions.configure_from_snapshot(snapshot)


def _finite(value):
    return type(value) in (int, float) and math.isfinite(value)


def compose(snapshot, wifi_connected=False, lcc_active=False,
            gicar_active=False, firmware_version="unknown"):
    geometry = snapshot.get("display_geometry") or {}
    width, height = geometry.get("width", 320), geometry.get("height", 240)
    landscape = width > height
    commands = [["fillScreen", BACKGROUND], ["setTextWrap", False], ["setTextSize", 1]]

    def style(font="DejaVu9", color=TEXT):
        commands.extend([["setFont", font], ["setTextColor", color, BACKGROUND]])

    def text(value, x, y):
        commands.append(["drawString", value, x, y])

    def value(field, fmt, x, y, missing="--", right=False):
        commands.append(["drawValue", field, fmt, missing, x, y, right])

    def when(field, enabled=True):
        commands.append(["when", field, enabled])

    def end():
        commands.append(["endWhen"])

    ascent = {"Font0": 7, "DejaVu9": 7, "DejaVu12": 9,
              "DejaVu18": 13, "DejaVu40": 31}

    def baseline_text(label, x, baseline, font="Font0", color=MUTED,
                      right=False):
        style(font, color)
        command = "drawRightString" if right else "drawString"
        commands.append([command, label, x, baseline - ascent[font]])

    def baseline_value(field, fmt, x, baseline, font="DejaVu12", color=TEXT,
                       missing="--", right=False):
        style(font, color)
        value(field, fmt, x, baseline - ascent[font], missing, right)

    def mode_icon(name, color):
        cx, cy = 14, 44
        if name == "review":
            commands.extend([["drawArc", cx, cy, 7, 7, 220, 150, color],
                             ["drawLine", 7, 37, 7, 41, color],
                             ["drawLine", 7, 41, 11, 41, color],
                             ["drawLine", cx, 40, cx, cy, color],
                             ["drawLine", cx, cy, 17, 46, color]])
        elif name == "ready":
            commands.extend([["drawCircle", cx, cy, 8, color],
                             ["drawLine", cx - 4, cy, cx - 1, cy + 3, color],
                             ["drawLine", cx - 1, cy + 3, cx + 4, cy - 3, color]])
        elif name == "brew":
            commands.extend([["drawLine", 6, 40, 15, 40, color],
                             ["drawLine", 15, 40, 15, 42, color],
                             ["drawLine", 15, 42, 6, 42, color],
                             ["drawLine", 6, 42, 6, 40, color],
                             ["drawLine", 7, 42, 7, 45, color],
                             ["drawLine", 7, 45, 8, 46, color],
                             ["drawLine", 8, 46, 12, 46, color],
                             ["drawLine", 12, 46, 13, 45, color],
                             ["drawLine", 13, 45, 14, 42, color],
                             ["drawLine", 15, 41, 21, 41, color],
                             ["drawLine", 21, 41, 22, 42, color],
                             ["drawLine", 22, 42, 22, 43, color],
                             ["drawLine", 22, 43, 21, 44, color],
                             ["drawLine", 21, 44, 14, 44, color],
                             ["drawLine", 8, 46, 8, 48, color],
                             ["drawLine", 8, 48, 9, 48, color],
                             ["drawLine", 9, 48, 9, 47, color],
                             ["drawLine", 11, 47, 11, 48, color],
                             ["drawLine", 11, 48, 12, 48, color],
                             ["drawLine", 12, 48, 12, 46, color],
                             ["drawLine", 15, 42, 21, 42, color],
                             ["drawLine", 15, 43, 21, 43, color],
                             ["drawLine", 15, 44, 20, 44, color]])
        else:
            commands.extend([["drawLine", 7, 45, 6, 44, color],
                             ["drawLine", 6, 44, 6, 42, color],
                             ["drawLine", 6, 42, 7, 41, color],
                             ["drawLine", 7, 41, 8, 40, color],
                             ["drawLine", 8, 40, 10, 40, color],
                             ["drawLine", 10, 40, 11, 40, color],
                             ["drawLine", 11, 40, 11, 39, color],
                             ["drawLine", 11, 39, 12, 37, color],
                             ["drawLine", 12, 37, 14, 37, color],
                             ["drawLine", 14, 37, 16, 37, color],
                             ["drawLine", 16, 37, 17, 38, color],
                             ["drawLine", 17, 38, 18, 40, color],
                             ["drawLine", 18, 40, 19, 40, color],
                             ["drawLine", 19, 40, 20, 40, color],
                             ["drawLine", 20, 40, 21, 42, color],
                             ["drawLine", 21, 42, 22, 43, color],
                             ["drawLine", 22, 43, 21, 45, color],
                             ["drawLine", 8, 46, 8, 45, color],
                             ["drawLine", 8, 45, 9, 43, color],
                             ["drawLine", 9, 43, 10, 43, color],
                             ["drawLine", 10, 43, 12, 44, color],
                             ["drawLine", 12, 44, 12, 45, color],
                             ["drawLine", 12, 45, 12, 44, color],
                             ["drawLine", 12, 44, 13, 43, color],
                             ["drawLine", 13, 43, 15, 43, color],
                             ["drawLine", 15, 43, 16, 44, color],
                             ["drawLine", 16, 44, 16, 45, color],
                             ["drawLine", 16, 45, 17, 44, color],
                             ["drawLine", 17, 44, 18, 43, color],
                             ["drawLine", 18, 43, 20, 44, color],
                             ["drawLine", 20, 44, 20, 45, color],
                             ["drawLine", 20, 45, 20, 46, color],
                             ["drawLine", 10, 47, 12, 51, color],
                             ["drawLine", 14, 46, 14, 51, color],
                             ["drawLine", 18, 47, 16, 51, color]])

    def reading_icon(name, cx, cy, color):
        if name == "flow":
            commands.extend([["drawLine", cx, cy - 6, cx - 4, cy + 2, color],
                             ["drawLine", cx, cy - 6, cx + 4, cy + 2, color],
                             ["drawArc", cx, cy + 2, 4, 4, 0, 180, color]])
        elif name == "pressure":
            commands.extend([["drawArc", cx, cy + 3, 6, 6, 180, 360, color],
                             ["drawLine", cx - 6, cy + 3, cx + 6, cy + 3, color],
                             ["drawLine", cx, cy + 3, cx + 3, cy - 1, color],
                             ["fillCircle", cx, cy + 3, 1, color]])
        elif name == "pump":
            commands.extend([["drawLine", cx - 4, cy - 5, cx + 3, cy - 5, color],
                             ["drawLine", cx + 3, cy - 5, cx + 3, cy + 3, color],
                             ["drawLine", cx + 3, cy + 3, cx - 4, cy + 3, color],
                             ["drawLine", cx - 4, cy + 3, cx - 4, cy - 5, color],
                             ["drawLine", cx + 3, cy - 3, cx + 6, cy - 3, color],
                             ["drawLine", cx + 6, cy - 3, cx + 6, cy + 1, color],
                             ["drawLine", cx + 6, cy + 1, cx + 3, cy + 1, color],
                             ["drawLine", cx - 2, cy + 3, cx - 2, cy + 5, color],
                             ["drawLine", cx + 2, cy + 3, cx + 2, cy + 5, color],
                             ["drawLine", cx - 6, cy - 1, cx - 4, cy - 1, color]])
        else:
            commands.extend([["drawArc", cx - 6, cy - 4, 5, 5, 126, 234, color],
                             ["drawArc", cx - 12, cy + 4, 5, 5, 306, 54, color],
                             ["drawArc", cx + 3, cy - 4, 5, 5, 126, 234, color],
                             ["drawArc", cx - 3, cy + 4, 5, 5, 306, 54, color],
                             ["drawArc", cx + 12, cy - 4, 5, 5, 126, 234, color],
                             ["drawArc", cx + 6, cy + 4, 5, 5, 306, 54, color]])

    def shared_panel():
        right = width - 8
        main = 88
        subline = 104
        first, second = 123, 141
        pressure_center = 142 if landscape else 102
        heat_center = 256 if landscape else 180
        override_x = width - 80
        flow_label_x, flow_value_x = (24, 56) if landscape else (22, 48)
        pressure_value_x = pressure_center + 12
        reading_font = "DejaVu12" if landscape else "DejaVu9"
        footer = 231 if landscape else 302

        when("ready_page")
        when("ready")
        when("cleaning", False)
        mode_icon("ready", ACCENT)
        end()
        end()
        end()
        when("steam")
        mode_icon("steam", MUTED)
        end()
        style("DejaVu12", TEXT)
        when("ready_page")
        style("DejaVu12", ACCENT)
        end()
        value("mode_label", "%s", 28, 48 - ascent["DejaVu12"], "READY")
        when("steam", False)
        baseline_value("recipe_name", "%s", right, 48, "DejaVu12",
                       TEXT, "—", True)
        end()

        temperature_color = ["common_temperature_accent", ACCENT, AMBER]
        when("cleaning")
        baseline_value("temperature", "%.1f", 8, main, "DejaVu18",
                       temperature_color, "--.-")
        baseline_text("C", 58, main, "DejaVu18", temperature_color)
        end()
        when("cleaning", False)
        baseline_value("temperature", "%.1f", 8, main, "DejaVu40",
                       temperature_color, "--.-")
        when("temperature_three_digits")
        baseline_text("C", 132, main, "DejaVu18", temperature_color)
        end()
        when("temperature_three_digits", False)
        baseline_text("C", 106, main, "DejaVu18", temperature_color)
        end()
        end()
        timer_font = "DejaVu40" if landscape else "DejaVu18"
        seconds_font = "DejaVu18" if landscape else "DejaVu9"
        baseline_value("display_elapsed", "%.1f", width - 23, main,
                       timer_font, ["ready_page", MUTED, TEXT],
                       "--.-", True)
        baseline_text("s", right, main, seconds_font, MUTED, True)

        style("DejaVu9", MUTED)
        subline_y = subline - ascent["DejaVu9"]
        when("steam", False)
        value("recipe_footer", "%s", 8, subline_y)
        end()
        when("steam")
        text("TGT", 8, subline_y)
        value("display_target", "%.0fC", 28, subline_y, "--C")
        end()

        when("steam", False)
        reading_icon("flow", 13, first - 4, FLOW_ICON)
        baseline_value("flow_caption", "%s", flow_label_x, first, "Font0", MUTED)
        baseline_value("flow_readout", "%s", flow_value_x, first, reading_font,
                       ["flow_reading_valid", FLOW_ICON, MUTED], "--g/s")
        baseline_text("AVG", flow_label_x, second, "Font0", MUTED)
        baseline_value("average_flow", "%.2fg/s", flow_value_x, second,
                       reading_font, ["average_flow_reading_valid", FLOW_ICON, MUTED], "--g/s")
        reading_icon("pressure", pressure_center, first - 4, PRESSURE_ICON)
        baseline_value("pressure", "%.1fbar", pressure_value_x, first,
                       reading_font, ["pressure_ready", PRESSURE_ICON, MUTED], "--.-bar")
        reading_icon("pump", pressure_center, second - 4, PUMP_ICON)
        baseline_value("pump", "%.0f%%", pressure_value_x, second,
                       reading_font, ["pump_reading_valid", PUMP_ICON, MUTED], "--%")
        end()

        reading_icon("heat", heat_center, first - 4, HEAT_ICON)
        baseline_value("reading_heat", "%.0f%%", right, first, reading_font,
                       AMBER, "--%", True)
        baseline_value("control_label", "%s", override_x, second,
                       "Font0", MUTED)
        control_font = "DejaVu9"
        when("steam")
        style(control_font, ["steam_color"])
        end()
        when("steam", False)
        style(control_font, ["override", ACCENT, MUTED])
        end()
        value("control_value", "%s", right, second - ascent[control_font], "--", True)

        when("ready_page")
        commands.append(["drawReadyGraph"])
        end()
        when("steam")
        commands.append(["drawTemperatureGraph"])
        end()

        when("ready_page")
        style("Font0", ["flow_color"])
        value("flow_label", "FLOW %s", right, footer, "FLOW --", True)
        end()

    def shot_panel():
        right = width - 8
        title_font = "DejaVu18"
        line(8, height - 31, right, height - 31, LINE)
        when("brew")
        style(title_font)
        value("stage_caption", "%s", 8, 6)
        style(title_font)
        value("display_elapsed", "%.1f s", right, 6, "-- s", True)
        baseline_value("objective_reading", "%s", 8, 79, "DejaVu40")
        baseline_value("shot_target", "%s", right if landscape else 8,
                       76 if landscape else 106, "DejaVu12", MUTED, "--", landscape)
        baseline_value("shot_warning", "%s", right, 56 if landscape else 121,
                       "DejaVu12", AMBER, "", True)
        style("DejaVu12", ACCENT)
        value("shot_secondary", "%s", 8, height - 22)
        style("DejaVu12")
        value("temperature", "%.1f C", width // 2 + 17, height - 22, "-- C", True)
        value("shot_pump", "%s", right, height - 22, "--", True)
        end()

        when("review_page")
        style(title_font)
        value("recipe_name", "%s", 8, 5)
        style("DejaVu12", MUTED)
        value("timestamp", "%s", 8, 27)
        value("review_hint", "%s", right, 6, "--", True)
        when("review_details", False)
        baseline_value("yield_g", "%.1f g", 8, 76, "DejaVu40", ACCENT, "-- g")
        baseline_value("display_elapsed", "%.1f s", right, 76, "DejaVu18",
                       TEXT, "-- s", True)
        end()
        when("review_details")
        style("DejaVu12")
        for i, (caption, field, fmt) in enumerate((
                ("Temperature", "temperature_label", "%s"),
                ("Average flow", "average_flow", "%.2f g/s"),
                ("Average heat", "reading_heat", "%.0f%%"),
                ("Pump request", "pump_range", "%s"),
                ("Cup time", "coffee_time", "%.1f s"),
                ("Dose", "dose", "%.1f g"))):
            y = 52 + i * (25 if landscape else 37)
            text(caption, 8, y)
            value(field, fmt, right, y, "--", True)
        end()
        style("DejaVu12", TEXT)
        value("review_stop", "%s", 8, height - 22)
        when("history")
        nav = display_dimensions.history_navigation(width)
        for cx, direction in ((nav["up_x"], -1), (nav["down_x"], 1)):
            for dy in (0, 1):
                path(((cx - 6, nav["y"] + dy - direction * 3),
                      (cx, nav["y"] + dy + direction * 3),
                      (cx + 6, nav["y"] + dy - direction * 3)), TEXT)
        baseline_value("history_position", "%s", width - 32, height - 12,
                       "DejaVu9", MUTED, "--", True)
        end()
        end()
        commands.append(["drawLiveGraph"])

    def line(x, y, x2, y2, color=MUTED):
        commands.append(["drawLine", x, y, x2, y2, color])

    def path(points, color=MUTED):
        for start, stop in zip(points, points[1:]):
            line(start[0], start[1], stop[0], stop[1], color)

    when("shot_page", False)
    style("DejaVu18")
    text("VICTORIA", 8, 3)
    style("Font0", MUTED)
    value("firmware", "v%s", 8, 22)
    x = width - 110
    color = ["wifi", ACCENT, MUTED]
    commands.extend([["drawCircle", x, 20, 2, color],
                     ["drawArc", x, 20, 7, 7, 220, 320, color],
                     ["drawArc", x, 20, 12, 12, 220, 320, color]])
    x += 12
    color = ["bluetooth_color"]
    path(((x + 6, 7), (x + 6, 25)), color)
    path(((x + 6, 7), (x + 12, 12), (x, 22)), color)
    path(((x, 10), (x + 12, 20), (x + 6, 25)), color)
    style("Font0")
    for label, lx, cx, field in (("L", width - 35, width - 25, "lcc"),
                                 ("G", width - 18, width - 7, "gicar")):
        text(label, lx, 12)
        commands.append(["fillCircle", cx, 16, 2, [field, ACCENT, MUTED]])
    x, y = width - 75, 9
    for points in (((x, y + 3), (x + 7, y + 3), (x + 7, y + 10), (x, y + 10), (x, y + 3)),
                   ((x + 7, y + 5), (x + 10, y + 5), (x + 10, y + 8), (x + 7, y + 8)),
                   ((x + 2, y + 10), (x + 2, y + 12)),
                   ((x + 6, y + 10), (x + 6, y + 12)),
                   ((x - 2, y + 6), (x, y + 6))):
        path(points, ["pump_color"])
    x, y = width - 58, 8
    commands.extend([["drawArc", x + 7, y + 9, 6, 6, 180, 360, ["pressure_color"]],
                     ["drawLine", x + 1, y + 9, x + 13, y + 9, ["pressure_color"]],
                     ["drawLine", x + 7, y + 9, x + 10, y + 5, ["pressure_color"]],
                     ["fillCircle", x + 7, y + 9, 1, ["pressure_color"]]])
    line(0, 31, width - 1, 31, LINE)
    end()
    when("shot_page")
    shot_panel()
    end()

    when("standby")
    style("DejaVu18", MUTED)
    text("standby", max(8, width // 2 - 40), height // 2)
    end()

    when("common_page")
    when("shot_page", False)
    shared_panel()
    end()
    end()

    when("cleaning")
    style("DejaVu9", AMBER)
    text("CLEANING", 8, 59)
    value("cleaning_label", "%s", 90, 59)
    end()
    when("navigation")
    y = height - (16 if landscape else 28)
    right = width - 48
    path(((32, y + 4), (40, y - 4), (48, y + 4), (32, y + 4)))
    path(((right, y - 4), (right + 8, y + 4), (right + 16, y - 4), (right, y - 4)))
    end()
    commands.append(["drawPlan"])
    commands.append(["drawStatistics"])
    return commands
