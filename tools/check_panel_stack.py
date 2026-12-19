"""Virtual dispatch and row scratch on the CoreS3 display owner's private sprite."""

GFX = "lgfx::v1::"
BASE = GFX + "LGFXBase::"
SPRITE, PANEL, FONT, PIXELS, OWNER = range(-1105, -1100)
BITS = 16
EDGE = 320  # Both orientations of the CoreS3 320 x 240 RGB565 framebuffer.
FILL = GFX + "Panel_Sprite::writeFillRectPreclipped("
ALPHA = "void " + GFX + "IPanel::effect<lgfx::v1::effect_fill_alpha>("
COLOR = GFX + "color_conv_t::setColorDepth("
COPY = GFX + "pixelcopy_t::pixelcopy_t("
GLCD_DRAW = GFX + "GLCDfont::drawChar("
DUMMY = GFX + "IFont::drawCharDummy("
WIDTH = "_ZN4lgfx2v18LGFXBase10text_width"
CANVAS_METHODS = {
    "decodeUTF8", "drawCircle", "fillCircle", "draw_string", "setClipRect", "map_gradient",
    "writeFillRect", "drawEllipseArc", "draw_wedgeline", "writeFastHLine", "writeFastVLine",
    "fill_arc_helper", "draw_gradient_wedgeline", "setFont", "drawLine", "drawRect", "fillRect",
    "read_rect", "textWidth",
}


def table(platform, cls, methods):
    address, size = platform.by_name["vtable for " + cls]
    words = platform.words(platform.elf, address, size)
    for offset, method in methods.items():
        target = words[2 + offset // 4]
        if (offset % 4 or target not in platform.symbols
                or not platform.symbols[target][1].startswith(method + "(")):
            raise ValueError(f"unverified {cls} method {method} at {offset}")
        platform.tables[address + 8, offset] = {target}
    return address + 8


# Supported object identities. The touch verifier checks the board probe and
# the LCD receiver. The canvas is private to the display task through teardown.
BUS, LIGHT, SPEAKER, EMPTY_REF, CANVAS_PAGE = range(-1125, -1120)
SHARED = "std::__shared_count<(__gnu_cxx::_Lock_policy)2>::~__shared_count()"
PLAY = "m5::Speaker_Class::_play_raw("
ARC = BASE + "drawEllipseArc("
AMP = "m5::M5Unified::_speaker_enabled_cb_cores3(void*, bool)"
OPEN = "(anonymous namespace)::display_open(coffee_display_timing::Exchange&)"
BEGIN = "_ZN2m513Speaker_Class5beginEv$part$0"
MIXER = "m5::Speaker_Class::spk_task(void*)"
MIXER_STACK = 3072
I2S = -1126


def bind_board(p, rules, touch):
    def addr(key):
        return p.by_name[key][0]

    names = {a: n for n, (a, _) in p.by_name.items()}
    names.update({0x400011f4: "memcpy", 0x400011e8: "memset"})
    t = p.tables
    # IDF exposes the same AHB constructor under both names. The I2S
    # driver calls the generic name and the DMA verifier binds the AHB one.
    if p.by_name["gdma_new_channel"] != p.by_name["gdma_new_ahb_channel"]:
        raise ValueError("unverified I2S DMA channel constructor")
    # CoreS3 attaches a Bus_SPI and its own light controller to the LCD.
    device = GFX + "Panel_Device::"
    lcd = GFX + "Panel_LCD::"
    core = "m5gfx::Panel_M5StackCoreS3"
    bus = GFX + "Bus_SPI"
    backlight = "m5gfx::Light_M5StackCoreS3"
    slots = {8: "beginTransaction", 12: "endTransaction", 28: "setRotation",
             32: "setSleep", 60: "waitDisplay", 84: "setWindow", 96: "writeImage",
             104: "writePixels", 176: "getMadCtl", 180: "update_madctl", 184: "getColMod"}
    targets = {offset: lcd + method for offset, method in slots.items()}
    targets.update({16: device + "setBrightness", 44: device + "writeData", 68: device + "display",
                    156: core + "::cs_control"})
    if t[touch.PANEL, 0] != {table(p, core, targets)}:
        raise ValueError("display and touch on different controllers")
    t[addr("M5"), 8] = {touch.PANEL}
    t[touch.PANEL, 60] = {BUS}
    t[touch.PANEL, 64] = {LIGHT}
    slots = {36: "beginTransaction", 40: "endTransaction", 44: "wait", 48: "busy",
             56: "addDMAQueue", 60: "execDMAQueue", 64: "getDMABuffer",
             68: "reserveDMABuffer", 72: "flush", 76: "writeCommand", 80: "writeData",
             88: "writePixels", 92: "writeBytes"}
    t[BUS, 0] = {table(p, bus, {k: bus + "::" + v for k, v in slots.items()})}
    t[LIGHT, 0] = {table(p, backlight, {12: backlight + "::setBrightness"})}
    for cls in (core, bus, backlight):
        names[addr("vtable for " + cls) + 8] = cls
    setup = rules._instructions(p, "m5gfx::M5GFX::autodetect(bool, lgfx::boards::board_t)", names)
    rules._require(setup, f"l32r a8,{bus}|l32r a5,?|s32i a8,a7,0", "LCD bus")
    rules._require(setup, f"l32r a12,{core}|mov a11,a7|s32i a12,a6,0|s16i a9,a6,28|"
                   f"s8i a8,a6,53|s8i a9,a6,46|s8i a8,a6,24|mov a10,a6|call8 {device}setBus(lgfx::v1::IBus*)",
                   "CoreS3 LCD")
    rules._require(rules._instructions(p, device + "setBus(lgfx::v1::IBus*)", names),
                   "moveqz a3,a8,a3|s32i a3,a2,60|retw", "LCD bus assignment")
    rules._require(setup, f"l32r a8,{backlight}|l32i a5,a1,0x284|mov a7,a10|mov a11,a10|"
                   "movi a10,0x120|s32i a8,a7,0", "CoreS3 light")
    rules._require(setup, "l32i a6,a1,0x28c|movi a10,40|l32i a8,a6,8|s32i a7,a8,64",
                   "CoreS3 light assignment")

    # The display owns a single aligned sprite. Verify its offset from
    # the PSRAM allocation against the constructor and final vptr store.
    canvas = table(p, "m5gfx::M5Canvas", {8: GFX + "LGFX_Sprite::getPalette_impl"})
    t[SPRITE, 0] = {canvas}
    names[canvas] = "canvas"
    names[addr("vtable for " + GFX + "Panel_Sprite") + 8] = "sprite"
    t["panel", "delete"] = {addr("vTaskDelete")}
    names[addr("vtable for " + GFX + "LGFXBase") + 8] = "base"
    names[addr("vtable for " + GFX + "PointerWrapper") + 8] = "wrapper"
    names[addr("vtable for " + GFX + "LGFX_Sprite") + 8] = "sprite_base"
    code = rules._instructions(p, OPEN, names, blocks=True)
    # GCC keeps the allocation in a2 and the sprite at +0x7b68 in a7.
    # Bind the page and zero register independently of the flag spill.
    # A shorter startup failure path lets GCC keep the page in a3.
    roles = [(page, zero) for page, zero in (("a3", "a4"), ("a4", "a6"), ("a6", "a4"))
             if f"addmi {page},a10,0x7b00" in code and f"s32i {zero},a5,96" in code]
    if len(roles) != 1:
        raise ValueError("unverified empty sprite resources")
    page, zero = roles[0]
    spills = [slot for slot in (48, 52)
              if f"s32i a15,a1,{slot}" in code and f"l32i a15,a1,{slot}" in code]
    if len(spills) != 1:
        raise ValueError("unverified empty sprite resources")
    spill = spills[0]
    rules._require(code, "movi a10,1|l32r a8,heap_caps_calloc|callx8 a8|mov a2,a10|bnez a10",
                   "display allocation")
    rules._require(code, f"movi a7,104|addmi {page},a10,0x7b00|addmi a7,a7,0x7b00|add a7,a10,a7|"
                   f"movi a12,255|movi a11,0|addi a10,{page},104|l32r a8,memset|callx8 a8|"
                   f"l32r a8,base|movi {zero},0|movi a14,-1|s32i a8,{page},104",
                   "canvas initialization")
    # Without the frame timestamps in PSRAM, GCC can prepare the model
    # pointer here instead of a zero for clearing the two timestamps.
    if code.count("l32r a9,canvas") != 1:
        raise ValueError("unverified canvas address setup")
    at = code.index("l32r a9,canvas")
    if code[at + 1:at + 3] not in (
            ["mov a10,a2", f"s32i a9,{page},104"],
            ["movi a10,0", f"s32i a9,{page},104"]):
        raise ValueError("unverified canvas address setup")
    rules._require(code, "l32r a10,sprite|movi a14,-1|s32i a10,a5,104", "sprite method table")
    rules._require(code, f"addmi a9,a7,0x100|l16ui a11,{page},180|s32i a9,{page},108|mov a10,a7",
                   "sprite attachment")
    # Follow the saved initialization flag from MOVI through its spill
    # and reload. The calls may clobber a15. Require the entire sequence
    # so another store cannot overwrite the saved word in between.
    rules._require(code, "addmi a5,a2,0x7c00|movi a15,1|slli a10,a10,23|l32r a11,?|"
                   "s32i a10,a8,8|s32i a10,a8,12|s8i a15,a8,24|movi a12,14|addi a10,a5,20|"
                   f"s32i a15,a1,{spill}|l32r a8,memcpy|callx8 a8|"
                   f"l32r a10,lgfx::v1::fonts::Font0|movi a11,0|s32i a10,{page},0x124|"
                   f"s32i {zero},a5,44|s32i {zero},a5,48|s32i {zero},a5,52|s32i {zero},a5,56|"
                   "movi a12,17|addi a10,a5,60|l32r a8,memset|callx8 a8|"
                   f"l32r a10,wrapper|l32i a15,a1,{spill}|s32i a10,a5,60|l32r a10,sprite_base|"
                   f"s32i {zero},a5,80|s32i {zero},a5,84|s32i {zero},a5,88|s32i {zero},a5,92|"
                   f"s32i {zero},a5,96|s8i a15,a5,100|s32i a10,{page},104",
                   "empty sprite resources")
    clear = code.index("l32r a8,base") + 2
    end = code.index(f"s32i {zero},a5,96")
    if clear >= end or [op for op in code[clear:end] if not op.startswith(("s8i ", "s16i ", "s32i "))
                        and op.split(" ", 1)[-1].split(",")[0] in ("a2", page, zero, "a5", "a7")] != [
                            "addmi a5,a2,0x7c00"]:
        raise ValueError("unverified sprite initialization registers")
    for (base, offset), targets in list(t.items()):
        if base == SPRITE:
            t[CANVAS_PAGE, 104 + offset] = targets
    # On a failed sprite allocation the destructor releases three
    # initially empty shared references. Require the exact receiver of
    # each call before using the null control-block fact.
    t[EMPTY_REF, 0] = {0}
    p.inputs[addr(SHARED)] = {"a2": frozenset([EMPTY_REF])}
    for name, (pc, _) in p.by_name.items():
        if name.startswith(PLAY):
            p.inputs[pc] = {"stack_arg4": True}
        if name.startswith(ARC):
            p.inputs[pc] = {"stack_arg0": True}

    # M5Unified's CoreS3 audio configuration installs the internal amp.
    audio = rules._instructions(p, "m5::M5Unified::_begin_audio(m5::M5Unified::config_t&)", names)
    rules._require(audio, "movi a10,34|l32r a9," + AMP.replace(" ", "") +
                   "|movi a5,1|movi a4,4", "CoreS3 speaker")
    rules._require(audio, "s32i a9,a6,0x3a8|l32i a9,a1,124", "speaker callback")
    rules._require(audio, "s32i a2,a6,0x3ac|movi a12,44", "speaker context")
    t[SPEAKER, 0x334] = {addr(AMP)}
    t["panel", "create"] = {addr("xTaskCreatePinnedToCore")}
    t["panel", "mixer"] = {addr(MIXER)}

    # The channel methods are installed by i2s_new_channel and fixed
    # until deletion. Charge both TX and RX implementations on all calls.
    construct = rules._instructions(p, "i2s_new_channel", names, blocks=True)
    rules._require(construct,
                   "l32r a10,i2s_tx_channel_start|s16i a11,a9,32|s32i a10,a9,140|"
                   "l32r a10,i2s_tx_channel_stop|s32i a12,a9,20|s32i a10,a9,144|s32i a9,a3,0",
                   "I2S TX callbacks")
    rules._require(construct,
                   "l32r a10,i2s_rx_channel_start|movi a13,1|s32i a10,a9,140|"
                   "ssl a12|sll a11,a13|l32r a10,i2s_rx_channel_stop|movi a6,14|"
                   "moveqz a11,a6,a12|s32i a15,a9,8|s32i a11,a9,56|s32i a14,a9,20|"
                   "s32i a7,a9,24|s32i a10,a9,144|s32i a9,a4,0", "I2S RX callbacks")
    for offset, method in ((140, "start"), (144, "stop")):
        t[I2S, offset] = {addr(f"i2s_{kind}_channel_{method}") for kind in ("tx", "rx")}


def check_mixer_call(frame, targets, facts, pc):
    if (frame.name in ("coffee_panel_abort", MIXER) and targets & frame.tables["panel", "delete"]
            and facts.get("a10") != frozenset([0])):
        raise ValueError(f"unverified display task deletion at {pc:#x}")
    if frame.name == BEGIN and targets & frame.tables["panel", "create"]:
        if (facts.get("a10") != frame.tables["panel", "mixer"]
                or facts.get("a12") != frozenset([MIXER_STACK])):
            raise ValueError(f"unverified speaker task allocation at {pc:#x}")



def bind(platform, rules, touch):
    t = platform.tables
    # The task creates a single M5Canvas, never installs a runtime font or
    # an emoji callback, and draws text with the linked ROM fonts only.
    sprite = GFX + "Panel_Sprite"
    methods = {8: "beginTransaction", 12: "endTransaction", 20: "setColorDepth",
               28: "setRotation", 68: "display", 88: "drawPixelPreclipped",
               92: "writeFillRectPreclipped", 96: "writeImage", 116: "readRect"}
    slots = {off: sprite + "::" + method for off, method in methods.items()}
    slots[128] = GFX + "IPanel::writeFillRectAlphaPreclipped"
    t[PANEL, 0] = {table(platform, sprite, slots)}
    t[SPRITE, 4] = {PANEL}
    t[SPRITE, 188] = {FONT}
    t[SPRITE, 192] = t[SPRITE, 200] = {0}

    fonts = []
    for cls in ("GLCDfont", "GFXfont"):
        face = GFX + cls
        default = GFX + "BaseFont" if cls == "GLCDfont" else face
        fonts.append(table(platform, face, {
            4: default + "::getDefaultMetric", 8: face + "::updateFontMetric",
            16: face + "::drawChar",
        }))
    t[FONT, 0] = set(fonts)
    faces = set()
    for i, face in enumerate(("Font0", "DejaVu9", "DejaVu12", "DejaVu18", "DejaVu24",
                              "DejaVu40", "DejaVu56")):
        addr = platform.by_name[GFX + "fonts::" + face][0]
        if platform._word(platform.elf, addr) != fonts[int(i > 0)]:
            raise ValueError(f"unverified font {face}")
        t[addr, 0] = {fonts[int(i > 0)]}
        faces.add(addr)

    # Charge all linked variants. Check actual stores in both constructors
    # during the graph walk, including null initialization of pixelcopy_t.
    for offset, operation in ((52, "copy_"), (56, "skip_")):
        t[PIXELS, offset] = {a for n, (a, _) in platform.by_name.items()
                             if n.startswith((GFX + "pixelcopy_t::" + operation,
                                              "unsigned long " + GFX + "pixelcopy_t::" + operation))}
    converters = {a for n, (a, _) in platform.by_name.items()
                  if n.startswith(("unsigned long " + GFX + "color_convert<", GFX + "no_convert(",
                                   GFX + "getSwap", GFX + "convert_uint32_to_palette"))}
    for offset in range(48, 68, 4):
        t[SPRITE, offset] = converters
    for name, (pc, _) in platform.by_name.items():
        if name.startswith(ALPHA):
            platform.inputs[pc] = {"a5": frozenset([1]), "a6": frozenset([1])}
        elif name.startswith(BASE + "draw_string("):
            platform.inputs[pc] = {"a7": frozenset([0])}
        elif name.startswith(BASE + "setFont("):
            platform.inputs[pc] = {"a3": frozenset(faces)}
        elif name.startswith((BASE + "textWidth(", WIDTH)):
            platform.inputs[pc] = {"a4": frozenset([FONT])}
        elif name.startswith(DUMMY):
            platform.inputs[pc] = {"stack_arg0": True}

    bind_board(platform, rules, touch)


def verify_capture(p, xt):
    """Check that the Rust service passes the task's private canvas to readRectRGB."""
    service = "coffee_display_capture_service"
    rgb = p.by_name["coffee_display_capture_rgb"][0]
    start, size = p.by_name[service]
    # The ordinary platform walk checks a10 at the panel -> Rust call
    # and resolves the palette slot in the RGB adapter. It normally
    # reuses the Rust call graph, so also check the intervening handoff.
    for pc in (start, rgb):
        p.inputs[pc] = {"a2": frozenset([SPRITE])}
    block = p._blocks(p.elf, start + size)
    frame, = p.frames[start]
    info = p.frame_type(service, p.noreturn, p.tables, p.inputs)
    calls = xt.calls(block(start), start, size, frame, service, disassemble_at=block,
                     platform=info)
    if rgb not in calls:
        raise ValueError("missing screenshot canvas handoff")


def initial(name, touch):
    def receiver(value):
        return {"a2": frozenset([value])}

    if name == "coffee_panel_service":
        return receiver(OWNER)
    if name.startswith((BASE + "pushImage(", BASE + "setRotation(")):
        return receiver(touch.GRAPHICS)
    if name.startswith((GFX + "IPanel::startWrite(", GFX + "IPanel::endWrite(")):
        return {"a2": frozenset([PANEL, touch.PANEL])}
    if name.startswith((GFX + "Panel_LCD::", "_ZN4lgfx2v19Panel_LCD15end_transaction",
                        GFX + "Panel_ILI9342::", "m5gfx::Panel_M5StackCoreS3::",
                        GFX + "Panel_Device::")):
        result = receiver(touch.PANEL)
        if name.startswith(GFX + "Panel_LCD::writeImage("):
            result["a7"] = frozenset([PIXELS])
        return result
    if name.startswith(GFX + "Bus_SPI::"):
        result = receiver(BUS)
        if name.startswith(GFX + "Bus_SPI::writePixels("):
            result["a3"] = frozenset([PIXELS])
        return result
    if name.startswith((BEGIN, "m5::Speaker_Class::begin(", "m5::Speaker_Class::end(")):
        return receiver(SPEAKER)
    if name.startswith(BASE + "~LGFXBase("):
        return receiver(SPRITE)
    if (name in {"coffee_canvas_draw", "coffee_display_primitive"}
            or name.startswith(BASE) and name[len(BASE):].split("(")[0] in CANVAS_METHODS
            or name.startswith(("_ZN4lgfx2v18LGFXBase", "(anonymous namespace)::display_render_pass(",
                                GFX + "LGFX_Sprite::"))):
        return {"a2": frozenset([SPRITE])}
    if name.startswith((GLCD_DRAW, GFX + "GFXfont::drawChar(", DUMMY)):
        return {"a3": frozenset([SPRITE])}
    if name.startswith((GFX + "Panel_Sprite::", GFX + "IPanel::", ALPHA)):
        args = {"a2": frozenset([PANEL])}
        if name.startswith(GFX + "Panel_Sprite::readRect("):
            args[48] = frozenset([PIXELS])  # Argument seven in caller's frame.
        if name.startswith(GFX + "Panel_Sprite::writeImage("):
            args["a7"] = frozenset([PIXELS])
        return args
    return {}


def incoming(name, frame, op, args):
    if op not in ("s32i", "s32i.n"):
        return False
    return ((name.startswith(DUMMY) and frame == 32 and args == ["a8", "a1", "32"])
            or (name.startswith(ARC) and frame == 64 and args == ["a8", "a1", "64"])
            or (name.startswith(PLAY) and frame == 80 and args == ["a10", "a1", "84"]))


def store(frame, op, args, facts):
    src, base, immediate = args
    offset = int(immediate, 0)
    pixel = frame.name.startswith(COPY)
    if base != "a2":
        raise ValueError("unexpected graphics constructor store")
    key = (PIXELS, offset & ~3) if pixel else (SPRITE, 48 + (offset & ~3))
    if key in frame.tables:
        value = facts.get(src)
        if (op not in ("s32i", "s32i.n") or offset % 4 or not isinstance(value, frozenset)
                or not value <= frame.tables[key] | ({0} if pixel else set())):
            raise ValueError(f"unknown graphics converter at {offset}")
        facts["converter", offset] = True


def returned(name, facts):
    for offset in ((52, 56) if name.startswith(COPY) else range(0, 20, 4)):
        if not facts.get(("converter", offset)):
            raise ValueError(f"uninitialized graphics converter at {offset}")


def compute(name, op, args, facts):
    if name == "coffee_panel_service":
        # GCC can form owner + 0x7b68 by computing the offset first.
        if op in ("movi", "movi.n") and int(args[1], 0) == 104:
            return "canvas_low"
        if op == "addmi" and args[2] == "0x7b00" and facts.get(args[1]) == "canvas_low":
            return "canvas_offset"
        if (op in ("add", "add.n") and facts.get(args[1]) == frozenset([OWNER])
                and facts.get(args[2]) == "canvas_offset"):
            return frozenset([SPRITE])
        if (op == "addmi" and args[2] == "0x7b00"
                and facts.get(args[1]) == frozenset([OWNER])):
            return frozenset([CANVAS_PAGE])
        if (op in ("addi", "addi.n") and args[2] == "104"
                and facts.get(args[1]) == frozenset([CANVAS_PAGE])):
            return frozenset([SPRITE])
    if name.startswith(BASE + "~LGFXBase("):
        if op in ("movi", "movi.n") and int(args[1], 0) in (200, 208, 248):
            return "shared_offset"
        if (op in ("add", "add.n") and facts.get(args[2]) == "shared_offset"
                and facts.get(args[1]) == frozenset([SPRITE])):
            return frozenset([EMPTY_REF])
    if op in ("movi.n", "movi") and args[1] in ("0", "1"):
        return frozenset([int(args[1])])
    if op in ("add.n", "add"):
        for i, j in ((1, 2), (2, 1)):
            if facts.get(args[i]) == frozenset([0]):
                return facts.get(args[j])
    if op in ("movnez", "moveqz"):
        x, y = facts.get(args[0]), facts.get(args[1])
        if isinstance(x, frozenset) and isinstance(y, frozenset):
            return x | y
    return None

def check(name, code, xt):
    if name.startswith((COLOR, COPY)) and any(
            op in xt.WRITES and args[0] == "a2" or op in ("call8", "callx8")
            for _, op, args in code.values()):
        raise ValueError("unexpected graphics constructor")
    if name.startswith(GLCD_DRAW):
        # The only address-taken stack expression indexes a local palette.
        # Check that this address is consumed by a load, then overwritten.
        accesses = [(pc, end, op, args) for pc, (end, op, args) in code.items()
                    if op in xt.WRITES and "a1" in args[1:]
                    and op not in ("l8ui", "l16ui", "l16si", "l32i", "l32i.n", "lsi")]
        if len(accesses) == 1:
            _, end, op, args = accesses[0]
            mid, op2, args2 = code[end]
            if ((op, args) == ("addx4", ["a9", "a6", "a1"])
                    and (op2, args2) == ("sub", ["a14", "a8", "a12"])
                    and code[mid][1:] == ("l32i", ["a9", "a9", "16"])):
                return
        raise ValueError("unverified GLCD palette index")
    if name.startswith(GFX + "Panel_Sprite::readRect("):
        if code[min(code)][1:] != ("entry", ["a1", "48"]):
            raise ValueError("unverified pixel copy argument")


def row_limit(name):
    if name.startswith(FILL):
        return EDGE * BITS // 8
    return 16 if name.startswith(ALPHA) else 0


def scratch(name, code, xt):
    """Bound the rounded RGB row on every predecessor of the single MOVSP.

    The private sprite has a 16 bit write depth. Both dimensions are
    preclipped to the panel, including after a rotation. For the alpha
    path bind() separately requires width and height 1 on every call.
    Propagate nonnegative upper bounds only through monotone operations.
    Reject a second allocation, even on a loop backedge.
    """
    fill = name.startswith(FILL)
    frame, edge = (48, EDGE) if fill else (224, 1)
    maximum = row_limit(name)
    start = min(code)
    if code[start][1:] != ("entry", ["a1", str(frame)]):
        raise ValueError("unexpected graphics frame")
    moves = [pc for pc, (_, op, _) in code.items() if op == "movsp"]
    if len(moves) != 1:
        raise ValueError("unexpected number of row allocations")
    move = moves[0]
    fp = False
    states = {start: [{"a5": edge, "a6": edge, "a2": "panel"}]}
    sizes = set()
    rounding = [("srli", ["a8", "a8", "4"]), ("slli", ["a8", "a8", "4"]),
                ("sub", ["a8", "a1", "a8"]), ("movsp", ["a1", "a8"])]
    if [code[move + offset][1:] for offset in (-9, -6, -3, 0)
            if move + offset in code] != rounding:
        raise ValueError("unverified graphics alignment")
    for pc, (end, op, args) in sorted(code.items()):
        if op in xt.WRITES and args[0] == "a7":
            if fp or op != "mov.n" or args[1] != "a1" or pc > move:
                raise ValueError("unverified graphics frame pointer")
            fp = True
        if op in xt.STORES and args[1] == "a7":
            if (not fp or op not in ("s32i", "s32i.n")
                    or not 0 <= int(args[2], 0) <= frame - 20 or int(args[2], 0) % 4):
                raise ValueError("invalid graphics frame store")
        branch = op in xt.BRANCHES or op == "j"
        target = int(args[-1].split()[0], 16) if branch else None
        if branch and move - 9 < target <= move:
            raise ValueError("bypassed graphics alignment")
        if (branch and target <= min(pc, move)
                or op in ("loop", "loopnez") and pc <= move or op == "jx"):
            raise ValueError("cyclic graphics allocation")
        if pc > move:
            continue
        if op in ("call8", "callx8", "retw", "retw.n"):
            if end <= move and (op.startswith("retw") or code[end][1] == "j"
                                and int(code[end][2][-1].split()[0], 16) > move):
                continue
            raise ValueError("unexpected call before graphics allocation")
        for incoming in states.get(pc, ()):
            out = incoming.copy()
            if op in xt.WRITES:
                reg, src = args[:2]
                out.pop(reg, None)
                x = incoming.get(src)
                y = incoming.get(args[2]) if len(args) > 2 else None
                if op == "mov.n" or op == "or" and src == args[2]:
                    if x is not None:
                        out[reg] = x
                    if reg == "a7":
                        out["fp"] = True
                elif fill and op == "l8ui" and x == "panel" and args[2] == "20":
                    out[reg] = BITS
                elif op in ("mull", "addx2") and isinstance(x, int) and isinstance(y, int):
                    out[reg] = x * y if op == "mull" else 2 * x + y
                elif op in ("addi", "addi.n", "srli", "slli") and isinstance(x, int):
                    k = int(args[2], 0)
                    if 0 <= k < 32:
                        out[reg] = x >> k if op == "srli" else x << k if op == "slli" else x + k
                elif op == "sub" and src == "a1" and isinstance(y, int):
                    out[reg] = ("sp", y)
                if isinstance(out.get(reg), int) and out[reg] >= 2**32:
                    raise ValueError("row size overflow")
            elif op == "movsp":
                if (not out.get("fp") or args[0] != "a1"
                        or incoming.get(args[1]) != ("sp", maximum)):
                    raise ValueError("unbounded graphics row")
                sizes.add(maximum)
                continue
            elif op not in xt.BRANCHES | xt.STORES | {"entry", "j", "nop", "nop.n"}:
                raise ValueError(f"unexpected {op} before row allocation")
            if branch:
                states.setdefault(target, []).append(out)
            if op != "j":
                states.setdefault(end, []).append(out)
    if sizes != {maximum}:
        raise ValueError("missing row allocation")
    return maximum
