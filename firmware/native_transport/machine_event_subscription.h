#ifndef COFFEE_MACHINE_EVENT_SUBSCRIPTION_H
#define COFFEE_MACHINE_EVENT_SUBSCRIPTION_H

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "builtin_protocol.h"
#include "transport_core.h"

#define COFFEE_MACHINE_FILTER_FRAME   (1U << 0)
#define COFFEE_MACHINE_FILTER_SIGNAL  (1U << 1)
#define COFFEE_MACHINE_FILTER_CHANGE  (1U << 2)
#define COFFEE_MACHINE_FILTER_RISING  (1U << 3)
#define COFFEE_MACHINE_FILTER_FALLING (1U << 4)
#define COFFEE_MACHINE_FILTER_ALL     ((1U << 5) - 1U)

typedef enum {
    COFFEE_MACHINE_VIEW_ORIGINAL = 0,
    COFFEE_MACHINE_VIEW_OUTPUT = 1,
    COFFEE_MACHINE_VIEW_BOTH = 2,
    COFFEE_MACHINE_VIEW_COUNT = 3,
} coffee_machine_view_t;

typedef enum {
    COFFEE_SUBSCRIPTION_EVENT_SOURCE = 0,
    COFFEE_SUBSCRIPTION_EVENT_SYNTHETIC_GAP,
    COFFEE_SUBSCRIPTION_EVENT_FRAME,
    COFFEE_SUBSCRIPTION_EVENT_SIGNAL,
    COFFEE_SUBSCRIPTION_EVENT_CHANGE,
    COFFEE_SUBSCRIPTION_EVENT_RISING,
    COFFEE_SUBSCRIPTION_EVENT_FALLING,
} coffee_machine_subscription_event_kind_t;

typedef struct {
    uint8_t direction_mask;
    uint32_t signal_mask;
    uint8_t kind_mask;
    uint8_t view;
} coffee_machine_subscription_filter_t;

/* Caller-owned state: separate baselines for original and output views. */
typedef struct {
    uint32_t valid[2];
    uint32_t armed[2];
    uint32_t edge_open[2];
    int32_t values[2][COFFEE_BUILTIN_SIGNAL_COUNT];
} coffee_machine_subscription_baseline_t;

typedef struct {
    coffee_machine_subscription_event_kind_t kind;
    const coffee_machine_event_t *source;
    const uint8_t *frame;
    uint8_t frame_length;
    uint8_t view;
    uint8_t signal_id;
    int32_t value;
    int32_t previous;
    int32_t sensor_adc;
    uint32_t lost;
    uint32_t after_sequence;
    bool has_previous;
    bool value_is_boolean;
    bool has_sensor_adc;
} coffee_machine_subscription_event_t;

typedef bool (*coffee_machine_subscription_emit_fn)(
    void *context, const coffee_machine_subscription_event_t *event);

static inline bool coffee_machine_subscription_wants(
    const coffee_machine_subscription_filter_t *filter, uint8_t kind) {
    return (filter->kind_mask & kind) != 0;
}

static inline bool coffee_machine_subscription_direction_matches(
    const coffee_machine_subscription_filter_t *filter, uint8_t direction) {
    /* 0xff represents an unfiltered direction and preserves unknown values. */
    return filter->direction_mask == 0xffU ||
        (direction < COFFEE_TRANSPORT_PORTS &&
         (filter->direction_mask & (uint8_t)(1U << direction)) != 0);
}

static inline void coffee_machine_subscription_reset_baseline(
    coffee_machine_subscription_baseline_t *baseline) {
    memset(baseline, 0, sizeof(*baseline));
}

static inline bool coffee_machine_subscription_emit_simple(
    coffee_machine_subscription_emit_fn emit, void *context,
    coffee_machine_subscription_event_kind_t kind,
    const coffee_machine_event_t *source) {
    coffee_machine_subscription_event_t event = {0};
    event.kind = kind;
    event.source = source;
    return emit(context, &event);
}

static inline bool coffee_machine_subscription_emit_value(
    coffee_machine_subscription_emit_fn emit, void *context,
    coffee_machine_subscription_event_kind_t kind,
    const coffee_machine_event_t *source, const uint8_t *frame,
    uint8_t frame_length, uint8_t view, uint8_t signal_id,
    int32_t value, int32_t previous, bool has_previous,
    bool value_is_boolean) {
    coffee_machine_subscription_event_t event = {0};
    event.kind = kind;
    event.source = source;
    event.frame = frame;
    event.frame_length = frame_length;
    event.view = view;
    event.signal_id = signal_id;
    event.value = value;
    event.previous = previous;
    event.has_previous = has_previous;
    event.value_is_boolean = value_is_boolean;
    return emit(context, &event);
}

static inline bool coffee_machine_subscription_emit_frame(
    coffee_machine_subscription_emit_fn emit, void *context,
    const coffee_machine_event_t *source, const uint8_t *frame,
    uint8_t frame_length, uint8_t view, bool has_sensor_adc,
    int32_t sensor_adc) {
    coffee_machine_subscription_event_t event = {0};
    event.kind = COFFEE_SUBSCRIPTION_EVENT_FRAME;
    event.source = source;
    event.frame = frame;
    event.frame_length = frame_length;
    event.view = view;
    event.has_sensor_adc = has_sensor_adc;
    event.sensor_adc = sensor_adc;
    return emit(context, &event);
}

static inline bool coffee_machine_subscription_process_frame(
    const coffee_machine_event_t *source,
    const coffee_machine_subscription_filter_t *filter,
    coffee_machine_subscription_baseline_t *baseline,
    coffee_machine_subscription_emit_fn emit, void *context) {
    static const uint8_t view_order[] = {
        COFFEE_MACHINE_VIEW_ORIGINAL, COFFEE_MACHINE_VIEW_OUTPUT,
    };
    const uint8_t direction = source->direction;
    coffee_builtin_frame_id_t frame_id;
    bool wants_values = filter->signal_mask != 0 &&
        (filter->kind_mask & (COFFEE_MACHINE_FILTER_SIGNAL |
                              COFFEE_MACHINE_FILTER_CHANGE |
                              COFFEE_MACHINE_FILTER_RISING |
                              COFFEE_MACHINE_FILTER_FALLING)) != 0;

    if (source->length > COFFEE_TRANSPORT_CHUNK_BYTES ||
        source->output_length > COFFEE_TRANSPORT_CHUNK_BYTES) {
        return false;
    }
    if (!coffee_machine_subscription_direction_matches(filter, direction)) {
        return true;
    }
    if (direction == COFFEE_DIR_LCC_TO_GICAR) {
        frame_id = COFFEE_BUILTIN_FRAME_LCC_COMMAND;
    } else if (direction == COFFEE_DIR_GICAR_TO_LCC) {
        frame_id = COFFEE_BUILTIN_FRAME_GICAR_REPLY;
    } else {
        frame_id = COFFEE_BUILTIN_FRAME_ID_COUNT;
        wants_values = false;
    }

    const unsigned view_count = filter->view == COFFEE_MACHINE_VIEW_BOTH ? 2U : 1U;
    for (unsigned selected = 0; selected < view_count; ++selected) {
        const uint8_t view = filter->view == COFFEE_MACHINE_VIEW_BOTH ?
            view_order[selected] : filter->view;
        const uint8_t *frame = view == COFFEE_MACHINE_VIEW_OUTPUT ?
            source->output : source->original;
        const uint8_t frame_length = view == COFFEE_MACHINE_VIEW_OUTPUT ?
            source->output_length : source->length;
        const unsigned baseline_view = view == COFFEE_MACHINE_VIEW_OUTPUT ? 1U : 0U;
        int32_t values[COFFEE_BUILTIN_SIGNAL_COUNT] = {0};
        uint32_t decoded_mask = 0;
        int32_t sensor_adc = -1;
        bool decoded = wants_values &&
            frame_id != COFFEE_BUILTIN_FRAME_ID_COUNT &&
            coffee_builtin_frame_decode_with_sensor_adc(
                frame_id, frame, frame_length, values, &decoded_mask,
                &sensor_adc);

        if (coffee_machine_subscription_wants(filter,
                COFFEE_MACHINE_FILTER_FRAME) &&
            !coffee_machine_subscription_emit_frame(
                emit, context, source, frame, frame_length, view,
                decoded && frame_id == COFFEE_BUILTIN_FRAME_GICAR_REPLY,
                sensor_adc)) {
            return false;
        }
        if (!decoded) continue;

        for (unsigned ordinal = 0;
             ordinal < COFFEE_BUILTIN_SIGNAL_COUNT; ++ordinal) {
            const coffee_builtin_signal_id_t signal_id =
                coffee_builtin_signal_order[ordinal];
            const uint32_t signal_bit = (uint32_t)1U << signal_id;
            const coffee_builtin_signal_descriptor_t *descriptor =
                coffee_builtin_signal_descriptor(signal_id);
            if ((filter->signal_mask & signal_bit) == 0 ||
                (decoded_mask & signal_bit) == 0) continue;

            const int32_t value = values[signal_id];
            const bool value_is_boolean = descriptor->encoding ==
                COFFEE_BUILTIN_ENCODING_BOOLEAN;
            const bool previous_valid =
                (baseline->valid[baseline_view] & signal_bit) != 0;
            const int32_t previous = baseline->values[baseline_view][signal_id];

            if (coffee_machine_subscription_wants(
                    filter, COFFEE_MACHINE_FILTER_SIGNAL) &&
                !coffee_machine_subscription_emit_value(
                    emit, context, COFFEE_SUBSCRIPTION_EVENT_SIGNAL, source,
                    frame, frame_length, view, signal_id, value, previous,
                    false, value_is_boolean)) {
                return false;
            }
            if (previous_valid && previous != value &&
                coffee_machine_subscription_wants(
                    filter, COFFEE_MACHINE_FILTER_CHANGE) &&
                !coffee_machine_subscription_emit_value(
                    emit, context, COFFEE_SUBSCRIPTION_EVENT_CHANGE, source,
                    frame, frame_length, view, signal_id, value, previous,
                    true, value_is_boolean)) {
                return false;
            }

            if (value_is_boolean) {
                const bool armed =
                    (baseline->armed[baseline_view] & signal_bit) != 0;
                const bool edge_open =
                    (baseline->edge_open[baseline_view] & signal_bit) != 0;
                if (value == 0) {
                    if (edge_open && coffee_machine_subscription_wants(
                            filter, COFFEE_MACHINE_FILTER_FALLING) &&
                        !coffee_machine_subscription_emit_value(
                            emit, context, COFFEE_SUBSCRIPTION_EVENT_FALLING,
                            source, frame, frame_length, view, signal_id,
                            value, previous, false, true)) {
                        return false;
                    }
                    baseline->armed[baseline_view] |= signal_bit;
                    baseline->edge_open[baseline_view] &= ~signal_bit;
                } else if (previous_valid && previous == 0 && armed) {
                    if (coffee_machine_subscription_wants(
                            filter, COFFEE_MACHINE_FILTER_RISING) &&
                        !coffee_machine_subscription_emit_value(
                            emit, context, COFFEE_SUBSCRIPTION_EVENT_RISING,
                            source, frame, frame_length, view, signal_id,
                            value, previous, false, true)) {
                        return false;
                    }
                    baseline->armed[baseline_view] &= ~signal_bit;
                    baseline->edge_open[baseline_view] |= signal_bit;
                }
            } else {
                baseline->armed[baseline_view] &= ~signal_bit;
                baseline->edge_open[baseline_view] &= ~signal_bit;
            }
            baseline->values[baseline_view][signal_id] = value;
            baseline->valid[baseline_view] |= signal_bit;
        }
    }
    return true;
}

static inline bool coffee_machine_subscription_process_batch(
    const coffee_machine_event_batch_t *batch, uint32_t after_sequence,
    const coffee_machine_subscription_filter_t *filter,
    coffee_machine_subscription_baseline_t *baseline,
    coffee_machine_subscription_emit_fn emit, void *context,
    uint32_t *cursor) {
    const uint32_t valid_signal_mask =
        ((uint32_t)1U << COFFEE_BUILTIN_SIGNAL_COUNT) - 1U;
    if (batch == NULL || filter == NULL || baseline == NULL || emit == NULL ||
        cursor == NULL || batch->count > COFFEE_MACHINE_EVENT_BATCH_MAX ||
        filter->view >= COFFEE_MACHINE_VIEW_COUNT ||
        (filter->kind_mask & (uint8_t)~COFFEE_MACHINE_FILTER_ALL) != 0 ||
        (filter->signal_mask & ~valid_signal_mask) != 0) {
        return false;
    }

    uint32_t next_cursor = after_sequence;
    if (batch->lost != 0) {
        coffee_machine_subscription_event_t gap = {0};
        gap.kind = COFFEE_SUBSCRIPTION_EVENT_SYNTHETIC_GAP;
        gap.lost = batch->lost;
        gap.after_sequence = after_sequence;
        coffee_machine_subscription_reset_baseline(baseline);
        if (!emit(context, &gap)) return false;
    }

    for (unsigned index = 0; index < batch->count; ++index) {
        const coffee_machine_event_t *source = &batch->records[index];
        if (source->sequence > next_cursor) next_cursor = source->sequence;
        if (source->kind == COFFEE_MACHINE_EVENT_GAP) {
            coffee_machine_subscription_reset_baseline(baseline);
            if (!coffee_machine_subscription_emit_simple(
                    emit, context, COFFEE_SUBSCRIPTION_EVENT_SOURCE, source)) {
                return false;
            }
        } else if (source->kind == COFFEE_MACHINE_EVENT_FRAME) {
            if (!coffee_machine_subscription_process_frame(
                    source, filter, baseline, emit, context)) {
                return false;
            }
        } else if (!coffee_machine_subscription_emit_simple(
                       emit, context, COFFEE_SUBSCRIPTION_EVENT_SOURCE,
                       source)) {
            return false;
        }
    }
    if (batch->count == 0 && batch->lost == 0 &&
        batch->newest_sequence > next_cursor) {
        next_cursor = batch->newest_sequence;
    }
    *cursor = next_cursor;
    return true;
}

#endif
