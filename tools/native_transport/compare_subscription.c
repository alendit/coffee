// Pull the next Rust record each time the upstream callback produces one.
// Both readers use the same detached source but keep independent baselines.
#include <assert.h>
#include <stdio.h>
#include "machine_event_subscription.h"
#include "reference_subscription.inc"

static coffee_machine_event_batch_t batch;
static coffee_machine_subscription_filter_t filter;
static coffee_machine_subscription_baseline_t baseline, reference;
static coffee_subscription_cursor_t walk;
static unsigned records;

static bool compare(void *unused, const coffee_machine_subscription_event_t *expected) {
    (void)unused;
    coffee_machine_subscription_event_t actual;
    assert(coffee_machine_subscription_read(&batch, &filter, &baseline, &walk, &actual) == 1);
    assert(actual.kind == expected->kind && actual.source == expected->source &&
           actual.frame == expected->frame && actual.frame_length == expected->frame_length &&
           actual.view == expected->view && actual.signal_id == expected->signal_id &&
           actual.value == expected->value && actual.previous == expected->previous &&
           actual.sensor_adc == expected->sensor_adc && actual.lost == expected->lost &&
           actual.after_sequence == expected->after_sequence &&
           actual.has_previous == expected->has_previous &&
           actual.value_is_boolean == expected->value_is_boolean &&
           actual.has_sensor_adc == expected->has_sensor_adc);
    records++;
    return true;
}

static void check(uint32_t after) {
    walk = (coffee_subscription_cursor_t){.sequence = after};
    uint32_t cursor = after;
    bool ok = coffee_machine_subscription_process_batch(&batch, after, &filter, &reference,
                                                        compare, NULL, &cursor);
    coffee_machine_subscription_event_t extra;
    assert(coffee_machine_subscription_read(&batch, &filter, &baseline, &walk, &extra)
           == (ok ? 0 : -1));
    assert(!ok || cursor == walk.sequence);
    assert(!memcmp(&reference, &baseline, sizeof(reference)));
}

int main(void) {
    const uint8_t directions[] = {0, 1, 2, 3, 255};
    for (unsigned i = 0; i < COFFEE_MACHINE_EVENT_BATCH_MAX; ++i) {
        coffee_machine_event_t *row = &batch.records[i];
        row->sequence = 10 + i;
        row->direction = i % 2;
        const coffee_builtin_frame_id_t id = (coffee_builtin_frame_id_t)row->direction;
        row->length = row->output_length = coffee_builtin_frames[id].length;
        row->original[0] = row->output[0] = coffee_builtin_frames[id].header;
        row->original[1] = row->original[2] = (i & 2) ? 127 : 0;
        row->output[1] = row->output[2] = 127 - row->original[1];
        row->original[8] = 2;
        row->original[10] = 127;
        assert(coffee_builtin_frame_repair(id, row->original, row->length));
        assert(coffee_builtin_frame_repair(id, row->output, row->output_length));
    }
    batch.records[6].kind = COFFEE_MACHINE_EVENT_GAP;
    batch.records[8].original[1] ^= 1;
    batch.records[9].output_length = 0;
    batch.records[12].direction = 99;
    batch.records[14].kind = 99;
    batch.newest_sequence = 80;
    for (unsigned view = 0; view < 3; view++) {
        for (unsigned kinds = 0; kinds < 32; kinds++) {
            for (unsigned d = 0; d < sizeof(directions); d++) {
                filter = (coffee_machine_subscription_filter_t){
                    directions[d], (1U << COFFEE_BUILTIN_SIGNAL_COUNT) - 1, kinds, view};
                batch.count = COFFEE_MACHINE_EVENT_BATCH_MAX;
                batch.lost = 3;
                check(6);
                batch.lost = 0;
                check(9);
                filter.signal_mask &= 0x555;
                check(9);
                filter.signal_mask = 0;
                check(9);
                batch.count = 0;
                check(25);
            }
        }
    }
    batch.count = 1;
    batch.records[0].length = COFFEE_TRANSPORT_CHUNK_BYTES + 1;
    check(9);
    printf("PASS workspace subscriptions, gaps, cursor and baseline (%u records)\n", records);
    return 0;
}
