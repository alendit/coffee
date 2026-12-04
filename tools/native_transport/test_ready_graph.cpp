#include "ready_graph.h"
#include <assert.h>
#include <stdio.h>

static bool first = true;
static void emit(void *, unsigned kind, int x, int y, int x2, int y2,
                 uint16_t color, const char *text) {
    if (!first) printf(",");
    first = false;
    if (kind == COFFEE_READY_LINE)
        printf("[\"drawLine\",%d,%d,%d,%d,%u]", x, y, x2, y2, color);
    else if (kind == COFFEE_READY_DOT)
        printf("[\"fillCircle\",%d,%d,%d,%u]", x, y, x2, color);
    else if (kind == COFFEE_READY_FONT)
        printf("[\"setFont\",\"%s\"]", text);
    else if (kind == COFFEE_READY_COLOR)
        printf("[\"setTextColor\",%u,4258]", color);
    else
        printf("[\"%s\",\"%s\",%d,%d]",
               kind == COFFEE_READY_TEXT ? "drawString" : "drawRightString", text, x, y);
}

int main() {
    int width, height;
    size_t temperature_count, heater_count;
    double target, temperatures[80], heaters[80];
    assert(scanf("%d %d %lf %zu %zu", &width, &height, &target,
                 &temperature_count, &heater_count) == 5);
    assert(temperature_count <= 80 && heater_count <= 80);
    for (size_t i = 0; i < temperature_count; ++i)
        assert(scanf("%lf", &temperatures[i]) == 1);
    for (size_t i = 0; i < heater_count; ++i)
        assert(scanf("%lf", &heaters[i]) == 1);
    printf("[");
    coffee_ready_graph_emit(temperatures, temperature_count, heaters,
                            heater_count, target, width, height, emit, NULL);
    printf("]\n");
}
