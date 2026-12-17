// Compare complete response bytes and resumable page cursors. The same
// client runs against upstream and the new storage owner in separate builds.
#include "shot_json.h"
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <initializer_list>

static char bytes[32768];
static unsigned comparisons;

static void emit(size_t capacity, size_t length, uint32_t next, uint8_t eof) {
    assert(!length || (length < capacity && bytes[length] == 0));
    assert(bytes[capacity] == '#');
    std::printf("%zu %zu %u %u ", capacity, length, next, eof);
    std::fwrite(bytes, 1, length, stdout);
    std::putchar('\n');
    ++comparisons;
}

template<class T>
static void record(const T &r, size_t (*encode)(const T *,char *,size_t)) {
    const size_t size = encode(&r, bytes, sizeof(bytes));
    assert(size && size + 2 < sizeof(bytes));
    for (size_t cap : {size_t(0), size_t(1), size, size + 1, size + 2}) {
        bytes[cap] = '#';
        emit(cap, encode(&r, bytes, cap), 0, 0);
    }
}

template<class T>
static void page(const T &data,
        size_t (*encode)(const T *,uint32_t,char *,size_t,uint32_t *,uint8_t *)) {
    for (uint32_t offset : {7U, 98U, UINT32_MAX-1}) {
        uint32_t cursor = 0;
        uint8_t last = 0;
        const size_t full = encode(&data, offset, bytes, sizeof(bytes), &cursor, &last);
        assert(full + 2 < sizeof(bytes));
        for (size_t capacity = 0; capacity <= full+2; ) {
            bytes[capacity] = '#';
            cursor = 0x1234;
            last = 42;
            const size_t size = encode(&data, offset, bytes, capacity, &cursor, &last);
            emit(capacity, size, cursor, last);
            capacity += (capacity < 70 || capacity + 12 >= full) ? 1 : 7;
        }
    }
}

int main() {
    coffee_shot_recipe_page_t recipes{};
    coffee_shot_sample_page_t samples{};
    coffee_shot_pressure_page_t pressures{};
    coffee_shot_scale_page_t scales{};
    coffee_shot_statistics_page_t stats{};
    coffee_shot_review_t review{};
    coffee_shot_page_t shots{};
    review.revision = UINT32_MAX;
    review.scores[0] = -1;
    review.scores[2] = 9;
    std::strcpy(review.notes, "café \\ \"\t\n\x1f");
    record(review, coffee_shot_json_review);
    stats.snapshot_rowid = INT64_MAX;
    stats.has_more = 1;
    stats.count = 2;
    stats.shots[0].has_dry_dose = 1;
    stats.shots[0].dry_dose_g = 18.25f;
    stats.shots[1].start_utc_us = INT64_MIN;
    std::strcpy(stats.shots[1].id, "last");
    record(stats, coffee_shot_json_shot_statistics_page);
    recipes.count = shots.count = 4;
    recipes.eof = shots.eof = 1;
    for (unsigned i = 0; i < recipes.count; ++i) {
        auto &r = recipes.recipes[i];
        r.profile_kind = i % 3;
        r.target_output_g = 45.625f;
        r.target_time_s = 1e-5f;
        r.grind_letter = '"';
        r.preinfusion_enabled = i % 2;
        r.bloom_duration_s = i ? -0.0f : INFINITY;
        std::strcpy(r.name, "beans\ncafé");
        record(r, coffee_shot_json_recipe);
        auto &s = shots.shots[i];
        s.recipe = r;
        s.status = i+1;
        s.has_scale_tail_reason = 1;
        s.scale_tail_reason = i + 5;
        s.has_end = s.has_scale_baseline = i%2;
        s.has_start_utc = 1;
        s.start_utc_us = INT64_MIN;
        s.end_monotonic_us = UINT64_MAX;
        s.preinfusion.failure_reason = i+1;
        s.profile_trace_count = 7;
        for (unsigned j = 0; j < s.profile_trace_count; ++j) {
            s.profile_trace[j].reason = j;
            s.profile_trace[j].pump = j;
            s.profile_trace[j].target = j ? NAN : 12.5f;
        }
        record(s, coffee_shot_json_shot_detail);
    }
    const size_t cap = sizeof(bytes)-1;
    bytes[cap] = '#';
    emit(cap, coffee_shot_json_shot_page(&shots, 7, bytes, cap), 0, 0);
    page(recipes, coffee_shot_json_recipe_page_bounded);
    scales.count = pressures.count = samples.count = samples.thermal_count = 6;
    scales.eof = samples.eof = samples.thermal_eof = 1;
    for (unsigned i = 0; i < 6; ++i) {
        auto &s = samples.samples[i];
        s.temperature_valid = s.pump_strength_percent_valid = 1;
        s.temperature_mean_c = i ? 93.25f : NAN;
        s.pump_strength_percent = 99+i;
        s.start_us = UINT64_MAX;
        auto &t = samples.thermal_samples[i].sample;
        t.sensor_temperature_valid = t.water_load_valid = i%2;
        t.sensor_temperature_milli_c = INT32_MIN;
        auto &e = scales.events[i].event;
        e.kind = i%2+1;
        e.reason = 12+i;
        e.address[5] = 0xfa;
        e.loss_last_us = e.weight_cg = i;
        auto &p = pressures.events[i].event;
        p.kind = i%2+1;
        p.reason = i;
        p.i2c_operation = i%3;
        p.i2c_error_code = -1;
        p.quality_flags = 1;
        p.has_sample = p.has_filtered_pressure = i%3;
        p.adc_code = INT16_MIN;
    }
    page(samples, coffee_shot_json_sample_page_bounded);
    page(samples, coffee_shot_json_sample_page_columns_bounded);
    page(samples, coffee_shot_json_thermal_page_columns_bounded);
    page(scales, coffee_shot_json_scale_event_page_bounded);
    page(scales, coffee_shot_json_scale_event_page_columns_bounded);
    page(pressures, coffee_shot_json_pressure_event_page_bounded);
    page(pressures, coffee_shot_json_pressure_event_page_columns_bounded);
    return comparisons ? 0 : 1;
}
