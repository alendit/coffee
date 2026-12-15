"""M5Unified touch polling on the supported CoreS3 board."""
import re

TOUCH_UPDATE = "m5::Touch_Class::update(unsigned long)"
RAW = "getTouchRaw(lgfx::v1::touch_point_t*, unsigned int)"
PANEL_READ = "lgfx::v1::Panel_Device::" + RAW
TOUCH_READ = "m5gfx::Touch_M5StackCoreS3::" + RAW
POLL, GRAPHICS, PANEL, SENSOR = -10, -11, -12, -13


def bind(platform):
    # The proof assumes successful CoreS3 autodetection, without a
    # replacement display or a subsequent change of the touch bus. Check
    # the actual table pointers, address points, setup and virtual targets.
    panel = platform.by_name["vtable for m5gfx::Panel_M5StackCoreS3"][0] + 8
    touch = platform.by_name["vtable for m5gfx::Touch_M5StackCoreS3"][0] + 8
    start, size = platform.by_name["m5gfx::M5GFX::autodetect(bool, lgfx::boards::board_t)"]
    instructions = platform.read(platform.elf, start, start + size)

    # Pin the path that installs the panel and touch sensor.
    def unique(expression):
        matches = list(re.finditer(expression, instructions))
        if len(matches) != 1:
            raise ValueError(f"unverified CoreS3 setup: {expression}")
        return matches[0]

    panel_init = unique(rf"l32r\s+a12, .*\({panel:x} .*?\n.*mov\.n\s+a11, a7\n.*s32i\.n\s+a12, a6, 0\n")
    touch_init = unique(rf"l32r\s+a9, .*\({touch:x} .*?\n.*l32r\s+a10, .*\n.*s32i\.n\s+a9, a7, 0\n")
    # The panel may be busy writing SPI data when touch is sampled.
    # This board uses an independent I2C bus, so bus_shared is false.
    config = unique(r"movi\.n\s+a8, 0\n.*s16i\s+a8, a7, 36\n.*s32i\.n\s+a9, a7, 12\n.*s8i\s+a8, a7, 16\n")
    install = "lgfx::v1::Panel_Device::setTouch(lgfx::v1::ITouch*)"
    address = platform.by_name[install][0]
    attach = unique(rf"mov\.n\s+a11, a7\n.*l32i\.n\s+a10, a6, 8\n.*call8\s+{address:x} ")
    if not (panel_init.start() < touch_init.start() < config.start() < attach.start()
            and platform._body(install)[1] == ("s32i", "a3, a2, 68")):
        raise ValueError("unverified CoreS3 attachment")
    for base, slot, name in ((panel, 148, PANEL_READ), (touch, 24, TOUCH_READ)):
        target = platform._word(platform.elf, base + slot)
        if target != platform.by_name[name][0]:
            raise ValueError(f"unverified CoreS3 virtual call to {name}")
        platform.tables[base, slot] = {target}
    platform.tables[POLL, 12] = {GRAPHICS}
    platform.tables[GRAPHICS, 4] = {PANEL}
    platform.tables[PANEL, 0] = {panel}
    platform.tables[PANEL, 68] = {SENSOR}
    platform.tables[SENSOR, 0] = {touch}
