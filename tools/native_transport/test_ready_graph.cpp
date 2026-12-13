#include "ready_graph.h"
#include <assert.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>

static bool first = true;
static int emit(void *, unsigned kind, int x, int y, int x2, int y2,
                 uint16_t color, const char *text) {
    if (kind == COFFEE_CHART_MEASURE) return (int)strlen(text) * 8;
    if (!first) printf(",");
    first = false;
    if (kind == COFFEE_CHART_LINE)
        printf("[\"drawLine\",%d,%d,%d,%d,%u]", x, y, x2, y2, color);
    else if (kind == COFFEE_CHART_DOT)
        printf("[\"fillCircle\",%d,%d,%d,%u]", x, y, x2, color);
    else if (kind == COFFEE_CHART_FONT)
        printf("[\"setFont\",\"%s\"]", text);
    else if (kind == COFFEE_CHART_COLOR)
        printf("[\"setTextColor\",%u,%u]", color, kDisplayBackground);
    else
        printf("[\"%s\",\"%s\",%d,%d]",
               kind == COFFEE_CHART_TEXT ? "drawString" : "drawRightString", text, x, y);
    return 0;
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
    uint64_t times[80];
    size_t count = temperature_count > heater_count ? temperature_count : heater_count;
    bool timed = count && scanf("%" SCNu64, times) == 1;
    if (timed)
        for (size_t i = 1; i < count; ++i)
            assert(scanf("%" SCNu64, &times[i]) == 1);
    printf("[");
    if (timed) {
        const auto chart = coffee_thermal_chart(width, height,
            temperature_count || isfinite(target), heater_count != 0, emit, NULL);
        coffee_temperature_graph_emit(&chart, temperatures, temperature_count,
                                      heaters, heater_count, target, times);
    } else
        coffee_ready_graph_emit(temperatures, temperature_count, heaters,
                                heater_count, target, width, height, emit, NULL);
    printf("]\n");
}
