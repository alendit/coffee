"""Current logical CoreS3 canvas geometry, supplied by the display owner."""

DEFAULT_ROTATION = 1
ROTATION_COUNT = 4
PORTRAIT_WIDTH = 240
PORTRAIT_HEIGHT = 320
LANDSCAPE_WIDTH = 320
LANDSCAPE_HEIGHT = 240
MAX_FRAME_BYTES = PORTRAIT_WIDTH * PORTRAIT_HEIGHT * 3

ROTATION = DEFAULT_ROTATION
WIDTH = LANDSCAPE_WIDTH
HEIGHT = LANDSCAPE_HEIGHT
GENERATION = 0


def dimensions_for_rotation(rotation):
    if isinstance(rotation, bool) or not isinstance(rotation, int) or \
            not 0 <= rotation < ROTATION_COUNT:
        raise ValueError("display rotation must be an integer from 0 to 3")
    if rotation & 1:
        return LANDSCAPE_WIDTH, LANDSCAPE_HEIGHT
    return PORTRAIT_WIDTH, PORTRAIT_HEIGHT


def configure(rotation, width=None, height=None, generation=0):
    """Install one detached geometry snapshot for UI composition and touch."""
    global ROTATION, WIDTH, HEIGHT, GENERATION
    expected_width, expected_height = dimensions_for_rotation(rotation)
    if width is not None and width != expected_width:
        raise ValueError("display width does not match its rotation")
    if height is not None and height != expected_height:
        raise ValueError("display height does not match its rotation")
    if isinstance(generation, bool) or not isinstance(generation, int) or \
            generation < 0:
        generation = 0
    ROTATION, WIDTH, HEIGHT, GENERATION = (
        rotation, expected_width, expected_height, generation)
    return WIDTH, HEIGHT


def configure_from_snapshot(snapshot):
    geometry = snapshot.get("display_geometry") \
        if isinstance(snapshot, dict) else None
    if not isinstance(geometry, dict):
        return WIDTH, HEIGHT
    try:
        return configure(geometry.get("rotation"), geometry.get("width"),
                         geometry.get("height"),
                         geometry.get("generation", 0))
    except (TypeError, ValueError):
        return WIDTH, HEIGHT


def configure_from_touch(value):
    """Install native touch geometry and report whether it changed."""
    if not isinstance(value, dict):
        return False
    try:
        rotation = value.get("display_rotation")
        width = value.get("display_width")
        height = value.get("display_height")
        if width is None or height is None:
            width, height = dimensions_for_rotation(rotation)
        generation = value.get("display_geometry_generation", 0)
        before = (ROTATION, WIDTH, HEIGHT, GENERATION)
        configure(rotation, width, height, generation)
        return before != (ROTATION, WIDTH, HEIGHT, GENERATION)
    except (TypeError, ValueError):
        return False


def history_navigation(width=None):
    width = WIDTH if width is None else width
    return {"up_x": width - 96, "down_x": width - 14,
            "y": (240 if width == LANDSCAPE_WIDTH else 320) - 16, "hit_radius": 14}


def review_stage_strip():
    """Same plot margins and stage center as coffee_display_chart_layout."""
    return 52, WIDTH - 64, 90 if WIDTH > HEIGHT else 100


def settings_layout():
    """Shared draw/touch geometry for the on-device settings page."""
    if WIDTH > HEIGHT:
        return {
            "landscape": True,
            "bottom_bar_y": HEIGHT - 40,
            "footer_y": HEIGHT - 31,
            "hint_y": HEIGHT - 15,
            "row_baseline": 91,
            "row_step": 31,
            "row_center_offset": 10,
            "minus_x": WIDTH - 76,
            "plus_x": WIDTH - 32,
            "label_x": 8,
            "value_x": 96,
            "row_control_radius": 15,
        }
    return {
        "landscape": False,
        "bottom_bar_y": HEIGHT - 54,
        "footer_y": HEIGHT - 44,
        "hint_y": HEIGHT - 21,
        "row_baseline": 118,
        "row_step": 46,
        "row_center_offset": 22,
        "minus_x": 174,
        "plus_x": 214,
        "label_x": 8,
        "value_x": 8,
        "row_control_radius": 15,
    }


def task_button_hit_top(height=None):
    """Top edge of the visible task-view action strip."""
    return (HEIGHT if height is None else height) - 31
