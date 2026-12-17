/* Host fixture wrapper for the production native subscription processor. */
#include "machine_event_subscription.h"

#include <string.h>

#define COFFEE_TEST_EVENT_CAPACITY \
    (COFFEE_MACHINE_EVENT_BATCH_MAX * 2U * \
     (1U + COFFEE_BUILTIN_SIGNAL_COUNT * 3U) + 1U)

typedef struct {
    uint8_t kind;
    bool source_present;
    uint32_t sequence;
    uint32_t frame_id;
    uint8_t source_kind;
    uint8_t direction;
    uint8_t action;
    uint8_t capture_flags;
    uint8_t timing_flags;
    uint8_t view;
    uint8_t signal_id;
    uint8_t frame_length;
    uint8_t original_length;
    uint8_t output_length;
    uint8_t owner_count;
    uint16_t tx_fifo_enqueued;
    uint32_t source_lost;
    uint32_t lost;
    uint32_t after_sequence;
    uint64_t rx_us;
    uint64_t tx_fifo_enqueued_us;
    uint64_t frame_ready_us;
    uint64_t rule_processed_us;
    uint64_t tx_lock_wait_us;
    int32_t value;
    int32_t previous;
    int32_t sensor_adc;
    bool has_previous;
    bool value_is_boolean;
    bool has_sensor_adc;
    uint8_t original[COFFEE_TRANSPORT_CHUNK_BYTES];
    uint8_t output[COFFEE_TRANSPORT_CHUNK_BYTES];
    uint8_t frame[COFFEE_TRANSPORT_CHUNK_BYTES];
    uint32_t owner_ids[COFFEE_CAPTURE_OWNER_CAPACITY];
} coffee_test_machine_event_t;

static coffee_machine_event_batch_t s_batch;

void coffee_test_machine_batch_reset(uint32_t newest_sequence, uint32_t lost) {
    memset(&s_batch, 0, sizeof(s_batch));
    s_batch.newest_sequence = newest_sequence;
    s_batch.lost = lost;
}

int coffee_test_machine_batch_push_frame(
    uint32_t sequence, uint8_t direction, uint32_t frame_id,
    uint8_t action, uint64_t rx_us, const uint8_t *original,
    size_t original_length, const uint8_t *output, size_t output_length) {
    if (s_batch.count >= COFFEE_MACHINE_EVENT_BATCH_MAX ||
        direction >= COFFEE_TRANSPORT_PORTS || original == NULL ||
        original_length > COFFEE_TRANSPORT_CHUNK_BYTES ||
        output == NULL || output_length > COFFEE_TRANSPORT_CHUNK_BYTES) {
        return 0;
    }
    coffee_machine_event_t *event = &s_batch.records[s_batch.count++];
    memset(event, 0, sizeof(*event));
    event->sequence = sequence;
    event->frame_id = frame_id;
    event->kind = COFFEE_MACHINE_EVENT_FRAME;
    event->direction = direction;
    event->action = action;
    event->length = (uint8_t)original_length;
    event->output_length = (uint8_t)output_length;
    event->timing_flags = COFFEE_TIMING_RX;
    event->rx_us = rx_us;
    memcpy(event->original, original, original_length);
    memcpy(event->output, output, output_length);
    if (sequence > s_batch.newest_sequence) {
        s_batch.newest_sequence = sequence;
    }
    return 1;
}

int coffee_test_machine_batch_push_gap(uint32_t sequence, uint32_t lost,
                                       uint8_t direction, uint64_t rx_us) {
    if (s_batch.count >= COFFEE_MACHINE_EVENT_BATCH_MAX ||
        direction >= COFFEE_TRANSPORT_PORTS) return 0;
    coffee_machine_event_t *event = &s_batch.records[s_batch.count++];
    memset(event, 0, sizeof(*event));
    event->sequence = sequence;
    event->kind = COFFEE_MACHINE_EVENT_GAP;
    event->direction = direction;
    event->lost = lost;
    event->timing_flags = COFFEE_TIMING_RX;
    event->rx_us = rx_us;
    if (sequence > s_batch.newest_sequence) {
        s_batch.newest_sequence = sequence;
    }
    return 1;
}

typedef struct {
    coffee_test_machine_event_t *events;
    size_t capacity;
    size_t count;
} coffee_test_event_sink_t;

static bool coffee_test_emit(void *context,
                             const coffee_machine_subscription_event_t *event) {
    coffee_test_event_sink_t *sink = context;
    if (sink->count >= sink->capacity) return false;
    coffee_test_machine_event_t *output = &sink->events[sink->count++];
    memset(output, 0, sizeof(*output));
    output->kind = (uint8_t)event->kind;
    output->view = event->view;
    output->signal_id = event->signal_id;
    output->frame_length = event->frame_length;
    output->value = event->value;
    output->previous = event->previous;
    output->sensor_adc = event->sensor_adc;
    output->lost = event->lost;
    output->after_sequence = event->after_sequence;
    output->has_previous = event->has_previous;
    output->value_is_boolean = event->value_is_boolean;
    output->has_sensor_adc = event->has_sensor_adc;
    if (event->frame != NULL && event->frame_length <=
            COFFEE_TRANSPORT_CHUNK_BYTES) {
        memcpy(output->frame, event->frame, event->frame_length);
    }
    if (event->source != NULL) {
        const coffee_machine_event_t *source = event->source;
        output->source_present = true;
        output->sequence = source->sequence;
        output->frame_id = source->frame_id;
        output->source_kind = source->kind;
        output->direction = source->direction;
        output->action = source->action;
        output->capture_flags = source->capture_flags;
        output->timing_flags = source->timing_flags;
        output->tx_fifo_enqueued = source->tx_fifo_enqueued;
        output->source_lost = source->lost;
        output->rx_us = source->rx_us;
        output->tx_fifo_enqueued_us = source->tx_fifo_enqueued_us;
        output->frame_ready_us = source->frame_ready_us;
        output->rule_processed_us = source->rule_processed_us;
        output->tx_lock_wait_us = source->tx_lock_wait_us;
        output->original_length = source->length <=
            COFFEE_TRANSPORT_CHUNK_BYTES ? source->length :
            COFFEE_TRANSPORT_CHUNK_BYTES;
        output->output_length = source->output_length <=
            COFFEE_TRANSPORT_CHUNK_BYTES ? source->output_length :
            COFFEE_TRANSPORT_CHUNK_BYTES;
        output->owner_count = source->owner_count <=
            COFFEE_CAPTURE_OWNER_CAPACITY ? source->owner_count :
            COFFEE_CAPTURE_OWNER_CAPACITY;
        memcpy(output->original, source->original, output->original_length);
        memcpy(output->output, source->output, output->output_length);
        memcpy(output->owner_ids, source->owner_ids,
               output->owner_count * sizeof(source->owner_ids[0]));
    }
    return true;
}

size_t coffee_test_machine_baseline_size(void) {
    return sizeof(coffee_machine_subscription_baseline_t);
}

size_t coffee_test_machine_event_size(void) {
    return sizeof(coffee_test_machine_event_t);
}

int coffee_test_machine_events_filtered(
    uint32_t after_sequence, uint8_t limit, uint8_t direction_mask,
    uint32_t signal_mask, uint8_t kind_mask, uint8_t view,
    const uint8_t *baseline_input, size_t baseline_input_length,
    uint8_t *baseline_output, size_t baseline_output_capacity,
    coffee_test_machine_event_t *events, size_t event_capacity,
    size_t *event_count, uint32_t *cursor, uint32_t *lost,
    uint32_t *newest_sequence) {
    if (limit == 0 || limit > COFFEE_MACHINE_EVENT_BATCH_MAX ||
        baseline_output == NULL || events == NULL || event_count == NULL ||
        cursor == NULL || lost == NULL || newest_sequence == NULL ||
        baseline_output_capacity < sizeof(coffee_machine_subscription_baseline_t) ||
        (baseline_input_length != 0 &&
         (baseline_input == NULL || baseline_input_length !=
          sizeof(coffee_machine_subscription_baseline_t)))) {
        return 0;
    }
    coffee_machine_subscription_baseline_t baseline = {0};
    if (baseline_input_length != 0) {
        memcpy(&baseline, baseline_input, sizeof(baseline));
    }
    coffee_machine_event_batch_t batch = s_batch;
    batch.count = 0;
    for (unsigned index = 0; index < s_batch.count && batch.count < limit;
         ++index) {
        const coffee_machine_event_t *event = &s_batch.records[index];
        if (event->sequence > after_sequence) {
            batch.records[batch.count++] = *event;
        }
    }
    coffee_machine_subscription_filter_t filter = {
        direction_mask, signal_mask, kind_mask, view,
    };
    coffee_test_event_sink_t sink = {events, event_capacity, 0};
    coffee_subscription_cursor_t walk = {.sequence = after_sequence};
    coffee_machine_subscription_event_t event;
    int32_t step;
    while ((step = coffee_machine_subscription_read(
            &batch, &filter, &baseline, &walk, &event)) > 0) {
        if (!coffee_test_emit(&sink, &event)) return 0;
    }
    if (step < 0) return 0;
    memcpy(baseline_output, &baseline, sizeof(baseline));
    *event_count = sink.count;
    *cursor = walk.sequence;
    *lost = batch.lost;
    *newest_sequence = batch.newest_sequence;
    return 1;
}
