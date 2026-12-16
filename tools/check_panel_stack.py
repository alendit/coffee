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


def bind(platform):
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
    for offset in range(52, 72, 4):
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


def initial(name):
    if (name == "coffee_canvas_draw"
            or name.startswith(BASE) and name[len(BASE):].split("(")[0] in CANVAS_METHODS
            or name.startswith(("_ZN4lgfx2v18LGFXBase", "(anonymous namespace)::display_render_pass(",
                                "_ZN12_GLOBAL__N_121display_ota_draw_text"))):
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
    return (name.startswith(DUMMY) and frame == 32 and op in ("s32i", "s32i.n")
            and args == ["a8", "a1", "32"])


def store(frame, op, args, facts):
    src, base, immediate = args
    offset = int(immediate, 0)
    pixel = frame.name.startswith(COPY)
    if base != "a2":
        raise ValueError("unexpected graphics constructor store")
    key = (PIXELS, offset & ~3) if pixel else (SPRITE, 52 + (offset & ~3))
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


def compute(op, args, facts):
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
