"""CoreS3 settings layout with native live readings."""

try:
    from . import display_ui as _ui
    from . import display_dimensions as _display_dimensions
except ImportError:
    import display_ui as _ui
    try:
        from firmware import display_dimensions as _display_dimensions
    except ImportError:
        import display_dimensions as _display_dimensions


def compose_settings(snapshot, wifi_connected=False, lcc_active=False,
                     gicar_active=False, firmware_version="unknown"):
    _ui._configure_dimensions(snapshot)
    layout = _display_dimensions.settings_layout()
    landscape = layout["landscape"]
    ui = snapshot.get("brew_temperature_ui", {})
    fields = ui.get("fields", ()) if isinstance(ui, dict) else ()
    page = ui.get("page_index", 0) if isinstance(ui, dict) else 0
    page_count = ui.get("page_count", 1) if isinstance(ui, dict) else 1
    if isinstance(page, bool) or not isinstance(page, int):
        page = 0
    if isinstance(page_count, bool) or not isinstance(page_count, int) or page_count < 1:
        page_count = 1
    page = max(0, min(page, page_count - 1))
    commands = [
        ["fillScreen", _ui.BACKGROUND],
        ["setTextWrap", False],
        ["setTextColor", _ui.TEXT, _ui.BACKGROUND],
        ["setFont", "DejaVu18"],
        ["setTextSize", 1],
        ["drawString", "BREW SETTINGS", 8, 5],
        ["setFont", "Font0"],
        ["setTextColor", _ui.MUTED, _ui.BACKGROUND],
        ["drawString", "v" + str(firmware_version), 8, 22],
        ["setTextColor", _ui.TEXT, _ui.BACKGROUND],
        ["setFont", "DejaVu9"],
        ["drawString", "L", 168, 7],
        ["fillCircle", 180, 15, 3, ["lcc", _ui.ACCENT, _ui.MUTED]],
        ["drawString", "G", 200, 7],
        ["fillCircle", 212, 15, 3, ["gicar", _ui.ACCENT, _ui.MUTED]],
        ["drawLine", 0, 29, _display_dimensions.WIDTH - 1, 29, _ui.LINE],
    ]
    enabled = ui.get("enabled", False) if isinstance(ui, dict) else False
    steam_enabled = ui.get("steam_enabled", False) if isinstance(ui, dict) else False
    preheat_enabled = ui.get("preheat_enabled", False) if isinstance(ui, dict) else False
    commands.extend([
        ["setFont", "DejaVu12"],
        ["setTextColor", _ui.ACCENT if enabled else _ui.MUTED, _ui.BACKGROUND],
        ["drawString", "BREW: " + ("ON" if enabled else "OFF"), 8, 36],
        ["setTextColor", _ui.ACCENT if steam_enabled else _ui.MUTED,
         _ui.BACKGROUND],
        ["drawString", "STEAM: " + ("ON" if steam_enabled else "OFF"), 86, 36],
        ["setTextColor", _ui.ACCENT if preheat_enabled else _ui.MUTED,
         _ui.BACKGROUND],
        ["drawString", "PRE: " + ("ON" if preheat_enabled else "OFF"),
         164, 36],
        ["setFont", "DejaVu9"],
        ["setTextColor", _ui.TEXT, _ui.BACKGROUND],
        ["drawRightString", str(ui.get("control_phase", "disabled"))[:12],
         _display_dimensions.WIDTH - 8, 54],
    ])
    if landscape:
        commands.extend([
            ["setTextColor", _ui.MUTED, _ui.BACKGROUND],
            ["drawString", "RAW", 8, 53],
            ["setTextColor", ["sensor_fresh", _ui.ACCENT, _ui.AMBER], _ui.BACKGROUND],
            ["drawValue", "sensor_temperature", "%.1f C", "STALE", 39, 53, False],
            ["setTextColor", _ui.MUTED, _ui.BACKGROUND],
            ["drawString", "BREW", 126, 53],
            ["setTextColor", _ui.TEXT, _ui.BACKGROUND],
            ["drawValue", "brew_reference", "%.1f C", "--.- C", 164, 53, False],
            ["setTextColor", _ui.MUTED, _ui.BACKGROUND],
            ["drawString", "STEAM" if snapshot.get("steam_mode") else "BOILER", 8, 71],
            ["setTextColor", _ui.TEXT, _ui.BACKGROUND],
            ["drawValue", "boiler_target", "%.1f C", "--.- C", 54, 71, False],
            ["setTextColor", _ui.MUTED, _ui.BACKGROUND],
            ["drawString", "FLOW", 162, 71],
            ["setTextColor", _ui.TEXT, _ui.BACKGROUND],
            ["drawValue", "estimated_flow", "%.1f ml/s est", "--", 198, 71, False],
            ["drawLine", 8, 84, _display_dimensions.WIDTH - 8, 84, _ui.LINE],
        ])
    else:
        commands.extend([
            ["setTextColor", _ui.MUTED, _ui.BACKGROUND],
            ["drawString", "Raw boiler", 8, 54],
            ["setTextColor", ["sensor_fresh", _ui.ACCENT, _ui.AMBER], _ui.BACKGROUND],
            ["drawValue", "sensor_temperature", "%.1f C", "STALE", 92, 54, False],
            ["setTextColor", _ui.MUTED, _ui.BACKGROUND],
            ["drawString", "Brew ref", 8, 71],
            ["setTextColor", _ui.TEXT, _ui.BACKGROUND],
            ["drawValue", "brew_reference", "%.1f C", "--.- C", 92, 71, False],
            ["setTextColor", _ui.MUTED, _ui.BACKGROUND],
            ["drawString", "Steam raw target" if snapshot.get("steam_mode") else "Boiler target", 8, 88],
            ["setTextColor", _ui.TEXT, _ui.BACKGROUND],
            ["drawValue", "boiler_target", "%.1f C", "--.- C", 112, 88, False],
            ["setTextColor", _ui.MUTED, _ui.BACKGROUND],
            ["drawValue", "estimated_flow", "%.1f ml/s est", "--", _display_dimensions.WIDTH - 8, 105, True],
            ["drawLine", 8, 115, _display_dimensions.WIDTH - 8, 115, _ui.LINE],
        ])
    for index, item in enumerate(fields[:3] if isinstance(fields, (list, tuple)) else ()):
        if not isinstance(item, dict):
            continue
        y = layout["row_baseline"] + index * layout["row_step"]
        name = item.get("name", "")
        label = str(item.get("label", name))[:16]
        value = item.get("value")
        if name == "b_f" and _ui._finite(value):
            value_text = "%.0fF / %.1fC ref" % (float(value), float(value) / 1.8)
        elif name == "preheat_kp" and _ui._finite(value):
            value_text = "%.3f" % float(value)
        elif name == "preheat_ki" and _ui._finite(value):
            value_text = "%.6f" % float(value)
        elif isinstance(value, bool):
            value_text = "ON" if value else "OFF"
        elif isinstance(value, int):
            value_text = str(value)
        elif _ui._finite(value):
            value_text = "%.2f" % float(value)
        else:
            value_text = "--"
        label = label[:13] if landscape else label
        commands.extend([
            ["setTextColor", _ui.TEXT, _ui.BACKGROUND],
            ["drawString", label, layout["label_x"], y],
            ["setTextColor", _ui.ACCENT, _ui.BACKGROUND],
            ["drawString", value_text[:16], layout["value_x"],
             y if landscape else y + 14],
            ["setTextColor", _ui.MUTED, _ui.BACKGROUND],
            ["drawCircle", layout["minus_x"],
             y + layout["row_center_offset"], 9, _ui.LINE],
            ["drawString", "-", layout["minus_x"] - 3,
             y + layout["row_center_offset"] - 8],
            ["drawCircle", layout["plus_x"],
             y + layout["row_center_offset"], 9, _ui.LINE],
            ["drawString", "+", layout["plus_x"] - 3,
             y + layout["row_center_offset"] - 8],
        ])
    commands.extend([
        ["drawLine", 0, layout["bottom_bar_y"],
         _display_dimensions.WIDTH - 1, layout["bottom_bar_y"], _ui.LINE],
        ["setTextColor", _ui.MUTED, _ui.BACKGROUND],
        ["drawString", "< Back" if page == 0 else "< Prev", 8, layout["footer_y"]],
        ["drawString", "Page %d/%d" % (page + 1, page_count),
         _display_dimensions.WIDTH // 2 - 24, layout["footer_y"]],
        ["drawRightString", "Next >", _display_dimensions.WIDTH - 8,
         layout["footer_y"]],
        ["drawString", "Swipe left to return to monitor", 8, layout["hint_y"]],
    ])
    reason = ui.get("control_reason") if isinstance(ui, dict) else None
    save_error = ui.get("save_error") if isinstance(ui, dict) else None
    notice = save_error or (reason if reason not in
        (None, "disabled", "waiting_for_brew_start") else None)
    if notice:
        commands.extend([
            ["setTextColor", _ui.AMBER, _ui.BACKGROUND],
            ["drawString", str(notice)[:30], 8,
             180 if landscape else 241],
        ])
    save_state = ui.get("save_state", "idle") if isinstance(ui, dict) else "idle"
    if save_state in ("edited", "saving", "failed"):
        commands.extend([
            ["setTextColor", _ui.AMBER if save_state != "failed" else _ui.HEAT,
             _ui.BACKGROUND],
            ["drawRightString", str(save_state)[:12],
             _display_dimensions.WIDTH - 8, 190 if landscape else 253],
        ])
    return commands
