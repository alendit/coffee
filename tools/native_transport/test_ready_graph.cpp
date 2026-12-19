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
    coffee_chart_readings_t data = {
        target, 0, temperatures, heaters, timed ? times : nullptr, nullptr,
        static_cast<uint16_t>(temperature_count), static_cast<uint16_t>(heater_count),
        temperature_count || isfinite(target), heater_count != 0};
    coffee_chart_preview_t batch = {};
    do {
        coffee_graph_preview_batch(&batch, width, height, &data);
        for (size_t j = 0; j < COFFEE_PREVIEW_BATCH && batch.offset < batch.total; ++j) {
            const auto &m = batch.commands[j];
            emit(nullptr, m.op, m.x, m.y, m.x2, m.y2, m.color, m.text);
            ++batch.offset;
        }
    } while (batch.offset < batch.total);
    printf("]\n");
}
