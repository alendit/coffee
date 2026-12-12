"""Live-editable retained layout; compose runs on install/geometry changes.

Native drawValue bindings and when/endWhen conditions resolve on each frame.
"""
# RGB565 counterparts of native_transport/display_palette.h.
BACKGROUND, TEXT, MUTED, LINE = 0x10c4, 0xffff, 0xb63a, 0x63b1
ACCENT, AMBER = 0x9fdc, 0xfdee
HEAT = AMBER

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

    ascent = {"DejaVu9": 7, "DejaVu12": 9, "DejaVu18": 13, "DejaVu40": 31}

    def baseline_value(field, fmt, x, baseline, font="DejaVu12", color=TEXT,
                       missing="--", right=False):
        style(font, color)
        value(field, fmt, x, baseline - ascent[font], missing, right)

    def thermal_panel():
        right = width - 8
        when("navigation", False)
        style("DejaVu18")
        value("thermal_title", "%s", 8, 6)
        when("steam")
        value("display_elapsed", "%.1f s", right, 6, "-- s", True)
        style("DejaVu12", AMBER)
        value("thermal_warning", "%s", 8, 28, "")
        end()
        when("cleaning")
        style("DejaVu12", AMBER)
        value("cleaning_label", "%s", right, 8, "--", True)
        value("thermal_warning", "%s", 8, 28, "")
        end()
        when("ready_page")
        when("cleaning", False)
        when("preinfusion_fault")
        style("DejaVu12", AMBER)
        value("preinfusion_error", "%s", 8, 28, "")
        end()
        when("preinfusion_fault", False)
        style("DejaVu12", MUTED)
        value("recipe_name", "%s", 8, 28)
        style("DejaVu12", AMBER)
        value("thermal_warning", "%s", right, 8, "", True)
        end()
        end()
        end()
        end()
        when("navigation")
        style("DejaVu18")
        value("recipe_name", "%s", 8, 6)
        style("DejaVu12", MUTED)
        value("recipe_footer", "%s", 8, 28)
        end()

        baseline_value("thermal_reading", "%s", 8, 79, "DejaVu40")
        baseline_value("display_target", "Target %.1f C", right if landscape else 8,
                       76 if landscape else 106, "DejaVu12", MUTED, "-- C", landscape)
        when("ready_page")
        commands.append(["drawReadyGraph"])
        end()
        when("steam")
        commands.append(["drawTemperatureGraph"])
        end()

        footer = height - (31 if landscape else 55)
        line(8, footer, right, footer, LINE)
        row = footer + (9 if landscape else 20)
        when("navigation", False)
        style("DejaVu12", AMBER)
        value("reading_heat", "Heat %.0f%%", 8, row, "Heat --")
        style("DejaVu12", MUTED)
        value("thermal_override", "%s", right, row, "--", True)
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
        baseline_value("yield_g", "%.1f g", 8, 76, "DejaVu40", TEXT, "-- g")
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

    when("common_page", False)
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
    thermal_panel()
    end()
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
