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
        value("thermal_title", "%s", 8, 2)
        when("steam")
        if not landscape:
            style("DejaVu12")
        value("display_elapsed", "%.1f s", 82 if landscape else 8,
              2 if landscape else 22, "-- s")
        end()
        when("cleaning")
        style("DejaVu12", AMBER)
        value("cleaning_label", "%s", 8, 22)
        end()
        style("DejaVu56")
        value("thermal_reading", "%s", 5, 35)
        style("DejaVu12", MUTED)
        if landscape:
            commands.append(["drawRightString", "Target", right, 40])
        else:
            text("Target", 8, 101)
        style("DejaVu24", MUTED)
        value("display_target", "%.1f C", right, 62 if landscape else 93, "-- C", True)

        style("DejaVu12", AMBER)
        value("reading_heat", "Heat %.0f%%", 8, height - 22, "Heat --")
        value("thermal_warning", "%s", right, height - 22, "", True)
        when("ready_page")
        when("cleaning", False)
        when("thermal_warning", False)
        style("DejaVu12", MUTED)
        value("recipe_name", "%s", right, height - 22, "", True)
        end()
        end()
        end()
        end()
        when("navigation")
        style("DejaVu18")
        value("recipe_name", "%s", 8, 2)
        style("DejaVu12", MUTED)
        value("recipe_footer", "%s", 8, 30)
        baseline_value("thermal_reading", "%s", 8, 79, "DejaVu40")
        baseline_value("display_target", "Target %.1f C", right if landscape else 8,
                       76 if landscape else 106, "DejaVu12", MUTED, "-- C", landscape)
        end()
        when("ready_page")
        commands.append(["drawReadyGraph"])
        end()
        when("steam")
        commands.append(["drawTemperatureGraph"])
        end()

    def shot_panel():
        right = width - 8
        title_font = "DejaVu18"
        when("brew")
        style("DejaVu12")
        value("stage_caption", "%s", 8, 1)
        style(title_font)
        value("display_elapsed", "%.1f s", 8, 14, "-- s")
        baseline_value("objective_reading", "%s", 8, 79, "DejaVu40")
        baseline_value("shot_target", "%s", right if landscape else 8,
                       76 if landscape else 106, "DejaVu12", MUTED, "--", landscape)
        baseline_value("shot_warning", "%s", right, 56 if landscape else 121,
                       "DejaVu12", AMBER, "", True)
        # Keep the heat projection and heater request on one line. During
        # extraction portrait uses two rows within the same footer strip.
        for loading in (True, False):
            when("shot_loading", loading)
            stacked = not landscape and not loading
            top = height - (29 if stacked else 22)
            bottom = height - (15 if stacked else 22)
            style("DejaVu12", ACCENT)
            value("shot_secondary", "%s", 8, top)
            if not loading:
                when("bluetooth")
                value("flow", "%.2f g/s", 94 if landscape else right, top, "-- g/s", not landscape)
                end()
            style("DejaVu12")
            if not loading:
                value("temperature", "%.1f C", 223 if landscape else 8, bottom, "-- C", landscape)
            value("shot_pump", "%s", right, bottom, "--", True)
            end()
        end()

        when("review_page")
        style(title_font)
        value("recipe_name", "%s", 8, 2)
        style("DejaVu12", MUTED)
        value("timestamp", "%s", 8, 30)
        style("DejaVu12", ACCENT)
        value("review_hint", "%s", right, 30, "--", True)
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

    def status_corner():
        x, y = width - 82, 3

        def icon(points, color):
            for start, stop in zip(points, points[1:]):
                commands.append(["drawSmoothLine", x + start[0], y + start[1],
                                 x + stop[0], y + stop[1], color])

        wifi = ["wifi", ACCENT, LINE]
        icon(((0, 4), (3, 2), (6, 1), (9, 2), (12, 4)), wifi)
        icon(((2, 7), (4, 6), (6, 5), (8, 6), (10, 7)), wifi)
        commands.append(["fillCircle", x + 6, y + 10, 1, wifi])
        icon(((16, 2), (23, 9), (19, 12), (19, 0), (23, 3), (16, 10)),
             ["bluetooth_color"])
        pump = ["pump_color"]
        icon(((28, 6), (30, 6), (30, 2), (37, 2), (37, 9), (30, 9), (30, 6)), pump)
        icon(((37, 4), (40, 4), (40, 7), (37, 7)), pump)
        icon(((32, 9), (32, 11)), pump)
        icon(((35, 9), (35, 11)), pump)
        gauge = ["pressure_color"]
        icon(((45, 10), (45, 7), (46, 4), (49, 2), (53, 2),
              (56, 4), (57, 7), (57, 10), (45, 10)), gauge)
        icon(((51, 10), (54, 6)), gauge)
        # A single proxy symbol. Each arrow tracks one direction.
        icon(((61, 4), (73, 4), (70, 1)), ["lcc", ACCENT, LINE])
        icon(((73, 8), (61, 8), (64, 11)), ["gicar", ACCENT, LINE])
        style("DejaVu9", MUTED)
        value("firmware", "v%s", width - 8, 20, "", True)

    status_corner()
    when("common_page", False)
    style("DejaVu18")
    when("standby")
    text("Standby", 8, 2)
    end()
    when("standby", False)
    text("VICTORIA", 8, 3)
    line(0, 31, width - 1, 31, LINE)
    end()
    end()

    when("common_page")
    footer = display_dimensions.task_button_hit_top(height)
    line(8, footer, width - 8, footer, LINE)
    when("shot_page")
    shot_panel()
    end()
    when("shot_page", False)
    thermal_panel()
    end()
    end()

    when("navigation")
    y = height - 16
    right = width - 48
    path(((32, y + 4), (40, y - 4), (48, y + 4), (32, y + 4)))
    path(((right, y - 4), (right + 8, y + 4), (right + 16, y - 4), (right, y - 4)))
    end()
    commands.append(["drawPlan"])
    commands.append(["drawStatistics"])
    return commands
