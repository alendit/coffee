/* Run the original retained model and the real Rust task's model on each
 * observation. Include source gaps, different time bases and multiple
 * completed shots in the one-minute extraction history. */
#include <assert.h>
#include <stdio.h>
#define coffee_display_shot_observation original_observation
#include "original_model.h"
#undef coffee_display_shot_observation

extern bool coffee_display_shot_observation(coffee_display_observation_t *,
    const coffee_brew_request_snapshot_t *, const coffee_shot_live_summary_t *);
extern void coffee_display_update(coffee_display_model_t *,
    const coffee_display_observation_t *, const coffee_shot_live_summary_t *);

static void compare(const coffee_display_model_t *a, const coffee_display_model_t *b, unsigned i) {
    for (unsigned j = 0; j < COFFEE_DISPLAY_FIELD_COUNT; ++j) {
        double x = a->frame.value[j], y = b->frame.value[j];
        if (!(x == y || (isnan(x) && isnan(y)))) {
            fprintf(stderr, "frame %u field %u: %.17g vs %.17g\n", i, j, x, y);
            assert(0);
        }
    }
#define SAME(field) assert(a->field == b->field)
    SAME(frame.view); SAME(frame.temperature_state); SAME(frame.observed_ms);
    SAME(frame.span_ms); SAME(frame.bloom_start_ms); SAME(frame.bloom_end_ms);
    SAME(frame.pump_start_ms); SAME(window_count); SAME(trace_revision);
    SAME(machine_start_us); SAME(plot_start_us); SAME(normal_start_us); SAME(ready);
    SAME(result_since_us); SAME(brew_mode_start_us); SAME(machine_on); SAME(cold);
    SAME(off_since_us); SAME(off_duration_known); SAME(on_since_us);
    SAME(last_observed_us); SAME(cup_us); SAME(weight); SAME(weight_valid);
    for (unsigned j = 0; j < a->window_count; ++j) {
        SAME(windows[j].start_us); SAME(windows[j].end_us); SAME(windows[j].complete);
    }
#undef SAME
    assert(!strcmp(a->shot_id, b->shot_id));
    assert(!memcmp(&a->frame.graph, &b->frame.graph, sizeof(a->frame.graph)));
}

int main(void) {
    coffee_display_model_t before, after;
    coffee_display_model_init(&before);
    coffee_display_model_init(&after);
    coffee_shot_live_summary_t live = {0};
    uint64_t now = 1000000;
    unsigned count = 0;
    for (unsigned run = 0; run < 512; ++run) {
        coffee_brew_request_snapshot_t request = {0};
        request.requested_us = now;
        request.admission_us = now + 100000;
        request.preinfusion_enabled = run % 2;
        snprintf(request.shot_id, sizeof(request.shot_id), "shot-%u", run);
        const uint64_t step = 100000 + (run % 10) * 50000;
        const unsigned end = run % 3 == 0 ? 14 : 230;
        for (unsigned j = 0; j < 256; ++j) {
            request.valid = j <= end && run % 4 != 0;
            if (j == 3) {
                live.phase = COFFEE_SHOT_LIVE_MACHINE;
                live.has_machine_end = 0;
                strcpy(live.shot_id, request.shot_id);
                live.start_monotonic_us = now;
                live.cup_onset_us = now + 10 * step;
                live.preinfusion.has_bloom_start_us = request.preinfusion_enabled;
                live.preinfusion.bloom_start_us = now;
            }
            if (j == 8) {
                live.preinfusion.has_normal_brew_start_us = request.preinfusion_enabled;
                live.preinfusion.normal_brew_start_us = now;
                live.preinfusion.has_bloom_end_us = request.preinfusion_enabled;
                live.preinfusion.bloom_end_us = now;
            }
            if (j == end) {
                live.phase = COFFEE_SHOT_LIVE_TAIL;
                live.has_machine_end = 1;
                live.machine_end_us = now;
            }
            if (j == end + 5) {
                live.phase = COFFEE_SHOT_LIVE_IDLE;
                live.completed.available = 1;
                live.completed.machine_end_us = live.machine_end_us;
                live.completed.tail_end_us = now;
                live.completed.preinfusion = live.preinfusion;
                strcpy(live.completed.shot_id, live.shot_id);
            }
            live.has_cup_onset = j >= 13;
            live.scale_eligible = j % 17 != 0;
            live.has_last_weight_delta = j > 13;
            live.last_weight_delta_cg = j * 13;
            live.review.heater_observations = j;
            live.review.heat_sum = j * 5.5;
            live.review.temperature_intervals = j;
            live.review.temperature_min_c = 88.25f;
            live.review.temperature_max_c = 91.25f;
            live.completed.review = live.review;

            coffee_display_observation_t a = {0}, b = {0};
            a.now_us = b.now_us = now;
            assert(original_observation(&a, &request, &live) ==
                   coffee_display_shot_observation(&b, &request, &live));
            assert(!memcmp(&a, &b, sizeof(a)));
            a.preinfusion_enabled = request.preinfusion_enabled;
            a.sample_age_ms = (run % 7 == 0 && j == 254) ? 5001 : 8;
            a.timer = j < 3 ? COFFEE_MACHINE_TIMER_READY :
                j < end ? COFFEE_MACHINE_TIMER_SHOT : COFFEE_MACHINE_TIMER_LAST_SHOT;
            a.temperature = j % 41 ? 92.5 + (int)(j % 17) - 8 : NAN;
            a.temperature_gap = j % 19 == 0;
            a.target = 92.5;
            a.flow = (j % 31) / 10.0;
            a.scale_gap = j % 23 == 0;
            a.pressure = (j % 173) / 10.0;
            a.pressure_gap = j % 13 == 0;
            a.pump = j % 101;
            a.pressure_commanded = j % 11 != 0;
            a.pressure_target = run % 18;
            a.heater = j % 97 ? j % 101 : NAN;
            a.inlet = (j % 77) / 3.0;
            a.recipe_time = run % 5 == 0 ? NAN : run % 50;
            coffee_display_model_observe(&before, &a);
            coffee_display_model_shot_review(&before, &live);
            coffee_display_update(&after, &a, &live);
            compare(&before, &after, count++);
            now += step;
        }
    }
    printf("PASS display observations, shot windows and graph bytes: %u frames\n", count);
}
