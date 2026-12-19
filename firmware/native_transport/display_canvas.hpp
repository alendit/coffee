#ifndef COFFEE_DISPLAY_CANVAS_HPP
#define COFFEE_DISPLAY_CANVAS_HPP
#include "display_chart.h"

extern "C" int coffee_canvas_draw(void *opaque, const coffee_chart_mark_t *mark,
                                    const char *caption) {
    const auto &m = *mark;
    const int x = m.x, y = m.y, x2 = m.x2, y2 = m.y2;
    const uint16_t color = m.color;
    const char *text = caption ? caption : m.text;
    auto &canvas = *static_cast<M5Canvas *>(opaque);
    switch (m.op) {
        case COFFEE_CHART_FACE:
            display_set_font(canvas, x == 0 ? COFFEE_DISPLAY_UI_FONT_FONT0 :
                x == 9 ? COFFEE_DISPLAY_UI_FONT_DEJAVU9 :
                x == 12 ? COFFEE_DISPLAY_UI_FONT_DEJAVU12 :
                x == 18 ? COFFEE_DISPLAY_UI_FONT_DEJAVU18 :
                x == 24 ? COFFEE_DISPLAY_UI_FONT_DEJAVU24 : COFFEE_DISPLAY_UI_FONT_DEJAVU40);
            break;
        case COFFEE_CHART_CLEAR:
            canvas.fillSprite(color);
            canvas.setTextWrap(false);
            break;
        case COFFEE_CHART_OUTLINE: canvas.drawRect(x, y, x2, y2, color); break;
        case COFFEE_CHART_PIXEL: canvas.drawPixel(x, y, color); break;
        case COFFEE_CHART_SMOOTH: canvas.drawSmoothLine(x, y, x2, y2, color); break;
        case COFFEE_CHART_RECT: canvas.fillRect(x, y, x2, y2, color); break;
        case COFFEE_CHART_MEASURE: return canvas.textWidth(text);
        case COFFEE_CHART_LINE: canvas.drawLine(x, y, x2, y2, color); break;
        case COFFEE_CHART_DOT: canvas.fillCircle(x, y, x2, color); break;
        case COFFEE_CHART_FONT: canvas.setFont(&fonts::DejaVu12); break;
        case COFFEE_CHART_COLOR: canvas.setTextColor(color, kDisplayBackground); break;
        case COFFEE_CHART_TEXT: canvas.drawString(text, x, y); break;
        case COFFEE_CHART_TEXT_RIGHT: canvas.drawRightString(text, x, y); break;
    }
    return 0;
}

static coffee_canvas_t display_surface(M5Canvas &canvas) {
    return {&canvas,
#ifndef ESP_PLATFORM
            coffee_canvas_draw,
#endif
            nullptr, static_cast<uint16_t>(canvas.width()), static_cast<uint16_t>(canvas.height())};
}

#endif
