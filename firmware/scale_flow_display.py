"""Bounded CoreS3 rendering for the shared scale-reported flow history."""
import math


FLOW_HISTORY_WINDOW_US = 60000000
MAX_FLOW_POINTS = 60


def _number(value):
    if isinstance(value, bool) or not isinstance(value, (int, float)):
        return None
    try:
        number = float(value)
        return number if math.isfinite(number) else None
    except (TypeError, ValueError, OverflowError):
        return None


def _bounds(graph, now_us):
    cutoff = now_us - FLOW_HISTORY_WINDOW_US
    for point in graph[-MAX_FLOW_POINTS:]:
        if not isinstance(point, (list, tuple)) or len(point) < 2:
            continue
        at_us = point[0]
        value = _number(point[1])
        if not isinstance(at_us, int) or isinstance(at_us, bool) or \
                at_us < cutoff or at_us > now_us or value is None:
            continue
        return 0.0, 2.5
    return None


def _y(value, bounds, top, height):
    minimum, maximum = bounds
    scaled = max(0.0, min(1.0, (value - minimum) / (maximum - minimum)))
    return top + height - int(scaled * height + 0.5)


def draw(commands, graph, now_us, left, width, top, height,
         flow_color, muted_color, background, axis_color):
    """Append independent g/s axes and a 60-second trace."""
    commands.extend([
        ["drawLine", left, top, left + width, top, axis_color],
        ["drawLine", left, top + height, left + width, top + height,
         axis_color],
    ])
    if isinstance(now_us, bool) or not isinstance(now_us, int):
        bounds = None
    else:
        bounds = _bounds(graph, now_us)
    if bounds is None:
        commands.extend([
            ["setTextColor", muted_color, background],
            ["drawString", "Flow -- g/s", 4, top - 8],
        ])
        return

    commands.extend([
        ["setTextColor", flow_color, background],
        ["drawString", "Flow g/s", 4, top - 8],
        ["drawRightString", "%.1f" % bounds[1], 312, top - 8],
        ["drawRightString", "%.1f" % bounds[0], 312, top + height - 8],
        ["setTextColor", muted_color, background],
    ])
    cutoff = now_us - FLOW_HISTORY_WINDOW_US
    previous = None
    for point in graph[-MAX_FLOW_POINTS:]:
        if not isinstance(point, (list, tuple)) or len(point) < 2:
            previous = None
            continue
        at_us = point[0]
        flow = _number(point[1])
        if not isinstance(at_us, int) or isinstance(at_us, bool) or \
                at_us < cutoff or at_us > now_us:
            previous = None
            continue
        if flow is None:
            continue
        x = left + (at_us - cutoff) * width // FLOW_HISTORY_WINDOW_US
        y = _y(flow, bounds, top, height)
        if previous is None:
            commands.append(["fillCircle", x, y, 1, flow_color])
        else:
            commands.append(["drawLine", previous[0], previous[1], x, y,
                             flow_color])
        previous = (x, y)
