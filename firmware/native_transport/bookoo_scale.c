#include "bookoo_scale.h"

#include <string.h>

#define BOOKOO_SERVICE_UUID 0x0FFEU

static uint32_t read_u24_be(const uint8_t *value) {
    return ((uint32_t)value[0] << 16) |
        ((uint32_t)value[1] << 8) | (uint32_t)value[2];
}

static int32_t signed_magnitude(uint8_t sign, uint32_t magnitude) {
    return sign == '-' ? -(int32_t)magnitude : (int32_t)magnitude;
}

bool coffee_scale_decode_frame(const uint8_t *bytes, size_t length,
                               coffee_scale_decoded_t *decoded) {
    if (decoded != NULL) memset(decoded, 0, sizeof(*decoded));
    if (bytes == NULL || decoded == NULL || length != COFFEE_SCALE_FRAME_BYTES ||
        bytes[0] != 0x03 || bytes[1] != 0x0B ||
        (bytes[5] != 1 && bytes[5] != 2) ||
        (bytes[6] != '+' && bytes[6] != '-') ||
        (bytes[10] != '+' && bytes[10] != '-') || bytes[13] > 100) {
        return false;
    }
    uint8_t checksum = 0;
    for (size_t index = 0; index < COFFEE_SCALE_FRAME_BYTES - 1; index++) {
        checksum ^= bytes[index];
    }
    if (checksum != bytes[COFFEE_SCALE_FRAME_BYTES - 1]) return false;

    uint32_t weight = read_u24_be(bytes + 7);
    uint32_t flow = ((uint32_t)bytes[11] << 8) | bytes[12];
    decoded->scale_timer_ms = read_u24_be(bytes + 2);
    decoded->display_unit_code = bytes[5];
    decoded->weight_cg = signed_magnitude(bytes[6], weight);
    decoded->flow_cg_s = signed_magnitude(bytes[10], flow);
    decoded->battery_percent = bytes[13];
    decoded->smoothing = bytes[17];
    decoded->raw_byte_18 = bytes[18];
    return true;
}

void coffee_scale_handoff_init(coffee_scale_handoff_t *handoff) {
    if (handoff != NULL) memset(handoff, 0, sizeof(*handoff));
}

bool coffee_scale_handoff_push(coffee_scale_handoff_t *handoff,
                               const uint8_t *bytes, size_t length,
                               uint64_t received_us, uint32_t generation,
                               uint8_t address_type,
                               const uint8_t address[6]) {
    if (handoff == NULL) return false;
    if (handoff->head - handoff->tail >= COFFEE_SCALE_HANDOFF_CAPACITY) {
        handoff->lost_frames++;
        if (handoff->unreported_lost_first_us == 0)
            handoff->unreported_lost_first_us = received_us;
        handoff->unreported_lost_last_us = received_us;
        return false;
    }
    coffee_scale_raw_frame_t *frame =
        &handoff->frames[handoff->head % COFFEE_SCALE_HANDOFF_CAPACITY];
    memset(frame, 0, sizeof(*frame));
    frame->length = length == COFFEE_SCALE_FRAME_BYTES ?
        COFFEE_SCALE_FRAME_BYTES : (length > UINT8_MAX ? UINT8_MAX : (uint8_t)length);
    if (bytes != NULL && length <= COFFEE_SCALE_FRAME_BYTES) {
        memcpy(frame->bytes, bytes, length);
    }
    frame->address_type = address_type;
    if (address != NULL) memcpy(frame->address, address, sizeof(frame->address));
    frame->received_us = received_us;
    frame->generation = generation;
    handoff->head++;
    return true;
}

size_t coffee_scale_handoff_take(coffee_scale_handoff_t *handoff,
                                 coffee_scale_raw_frame_t *frames,
                                 size_t maximum_frames,
                                 uint32_t *lost_frames,
                                 uint64_t *lost_first_us,
                                 uint64_t *lost_last_us) {
    if (handoff == NULL || (frames == NULL && maximum_frames != 0)) return 0;
    size_t count = 0;
    while (handoff->tail != handoff->head && count < maximum_frames) {
        frames[count++] =
            handoff->frames[handoff->tail % COFFEE_SCALE_HANDOFF_CAPACITY];
        handoff->tail++;
    }
    if (lost_frames != NULL) *lost_frames = handoff->lost_frames;
    if (lost_first_us != NULL)
        *lost_first_us = handoff->unreported_lost_first_us;
    if (lost_last_us != NULL)
        *lost_last_us = handoff->unreported_lost_last_us;
    handoff->unreported_lost_first_us = 0;
    handoff->unreported_lost_last_us = 0;
    return count;
}

void coffee_scale_processor_init(coffee_scale_processor_t *processor) {
    if (processor != NULL) memset(processor, 0, sizeof(*processor));
}

uint32_t coffee_scale_processor_new_generation(
    coffee_scale_processor_t *processor) {
    if (processor == NULL) return 0;
    processor->generation++;
    if (processor->generation == 0) processor->generation = 1;
    processor->weight_history_count = 0;
    processor->weight_history_next = 0;
    processor->latest.valid = false;
    processor->latest.generation = processor->generation;
    processor->latest.sequence = 0;
    return processor->generation;
}

static int32_t median3(int32_t a, int32_t b, int32_t c) {
    if (a > b) { int32_t swap = a; a = b; b = swap; }
    if (b > c) { int32_t swap = b; b = c; c = swap; }
    if (a > b) b = a;
    return b;
}

static int32_t filter_weight(coffee_scale_processor_t *processor,
                             int32_t weight_cg) {
    if (processor->weight_history_count == 0) {
        processor->weight_history[0] = weight_cg;
        processor->weight_history[1] = weight_cg;
        processor->weight_history[2] = weight_cg;
        processor->weight_history_count = 1;
        processor->weight_history_next = 1;
    } else {
        processor->weight_history[processor->weight_history_next] = weight_cg;
        processor->weight_history_next =
            (uint8_t)((processor->weight_history_next + 1U) % 3U);
        if (processor->weight_history_count < 3) processor->weight_history_count++;
    }
    return median3(processor->weight_history[0], processor->weight_history[1],
                   processor->weight_history[2]);
}

coffee_scale_process_result_t coffee_scale_processor_process_one(
    coffee_scale_processor_t *processor,
    const coffee_scale_raw_frame_t *frame,
    uint32_t lost_frames,
    coffee_scale_snapshot_t *snapshot) {
    if (processor == NULL || frame == NULL) return COFFEE_SCALE_PROCESS_INVALID;
    coffee_scale_process_result_t result = COFFEE_SCALE_PROCESS_VALID;
    if (frame->generation != processor->generation) {
        processor->stale_generation_frames++;
        result = COFFEE_SCALE_PROCESS_STALE_GENERATION;
    } else {
        coffee_scale_decoded_t decoded;
        if (!coffee_scale_decode_frame(frame->bytes, frame->length, &decoded)) {
            processor->invalid_frames++;
            result = COFFEE_SCALE_PROCESS_INVALID;
        } else {
            processor->latest.valid = true;
            processor->latest.decoded = decoded;
            processor->latest.filtered_weight_cg =
                filter_weight(processor, decoded.weight_cg);
            processor->latest.received_us = frame->received_us;
            processor->latest.generation = frame->generation;
            processor->latest.sequence++;
        }
    }
    processor->latest.invalid_frames = processor->invalid_frames;
    processor->latest.stale_generation_frames =
        processor->stale_generation_frames;
    processor->latest.lost_frames = lost_frames;
    if (snapshot != NULL) *snapshot = processor->latest;
    return result;
}

bool coffee_scale_record_event_from_frame(
    const coffee_scale_raw_frame_t *frame,
    coffee_scale_process_result_t result,
    const coffee_scale_snapshot_t *snapshot,
    coffee_shot_scale_event_t *event) {
    if (frame == NULL || event == NULL || frame->received_us == 0 ||
        (result == COFFEE_SCALE_PROCESS_VALID &&
         (snapshot == NULL || !snapshot->valid ||
          snapshot->received_us != frame->received_us ||
          snapshot->generation != frame->generation))) return false;
    memset(event, 0, sizeof(*event));
    event->received_us = frame->received_us;
    event->address_type = frame->address_type;
    memcpy(event->address, frame->address, sizeof(event->address));
    event->generation = frame->generation;
    event->scale_sequence = snapshot == NULL ? 0 : snapshot->sequence;
    if (result == COFFEE_SCALE_PROCESS_VALID) {
        event->kind = COFFEE_SHOT_SCALE_SAMPLE;
        event->weight_cg = snapshot->decoded.weight_cg;
        event->filtered_weight_cg = snapshot->filtered_weight_cg;
        event->reported_flow_cg_s = snapshot->decoded.flow_cg_s;
        event->scale_timer_ms = snapshot->decoded.scale_timer_ms;
        event->display_unit_code = snapshot->decoded.display_unit_code;
        event->battery_percent = snapshot->decoded.battery_percent;
        event->smoothing = snapshot->decoded.smoothing;
        event->raw_byte_18 = snapshot->decoded.raw_byte_18;
        return true;
    }
    event->kind = COFFEE_SHOT_SCALE_QUALITY;
    event->count = 1;
    if (result == COFFEE_SCALE_PROCESS_STALE_GENERATION) {
        event->reason = COFFEE_SHOT_SCALE_REASON_STALE_GENERATION;
        event->quality_flags = COFFEE_SHOT_SCALE_QUALITY_STALE_GENERATION;
    } else if (result == COFFEE_SCALE_PROCESS_INVALID) {
        event->reason = COFFEE_SHOT_SCALE_REASON_MALFORMED;
        event->quality_flags = COFFEE_SHOT_SCALE_QUALITY_MALFORMED;
    } else {
        return false;
    }
    return true;
}

void coffee_scale_processor_process(coffee_scale_processor_t *processor,
                                    const coffee_scale_raw_frame_t *frames,
                                    size_t count, uint32_t lost_frames) {
    if (processor == NULL || (frames == NULL && count != 0)) return;
    for (size_t index = 0; index < count; index++) {
        (void)coffee_scale_processor_process_one(processor, &frames[index],
                                                 lost_frames, NULL);
    }
}

void coffee_scale_processor_snapshot(const coffee_scale_processor_t *processor,
                                     coffee_scale_snapshot_t *snapshot) {
    if (processor == NULL || snapshot == NULL) return;
    *snapshot = processor->latest;
}

void coffee_scale_live_init(coffee_scale_live_t *live) {
    if (live != NULL) memset(live, 0, sizeof(*live));
}

void coffee_scale_live_connect(coffee_scale_live_t *live, uint32_t generation) {
    if (live == NULL) return;
    memset(&live->sample, 0, sizeof(live->sample));
    live->connected = true;
    live->generation = generation;
    live->sample.generation = generation;
}

void coffee_scale_live_invalidate(coffee_scale_live_t *live) {
    if (live != NULL) live->sample.valid = false;
}

void coffee_scale_live_disconnect(coffee_scale_live_t *live) {
    if (live == NULL) return;
    live->connected = false;
    coffee_scale_live_invalidate(live);
}

bool coffee_scale_live_publish(coffee_scale_live_t *live, bool owner_ready,
                               const coffee_scale_snapshot_t *snapshot) {
    if (live == NULL || snapshot == NULL || !live->connected || !owner_ready ||
        snapshot->generation != live->generation) return false;
    live->sample = *snapshot;
    return true;
}

void coffee_scale_live_snapshot(const coffee_scale_live_t *live,
                                bool owner_ready,
                                coffee_scale_snapshot_t *snapshot) {
    if (live == NULL || snapshot == NULL) return;
    *snapshot = live->sample;
    snapshot->valid = live->connected && owner_ready && live->sample.valid &&
        live->sample.generation == live->generation;
}

bool coffee_scale_parse_advertisement(const uint8_t *data, size_t length,
                                      char *name, size_t name_capacity,
                                      bool *has_scale_service) {
    if (name == NULL || name_capacity == 0 || has_scale_service == NULL ||
        (data == NULL && length != 0)) return false;
    name[0] = '\0';
    *has_scale_service = false;
    size_t offset = 0;
    while (offset < length) {
        uint8_t field_length = data[offset++];
        if (field_length == 0) break;
        if (field_length < 1 || field_length > length - offset) return false;
        uint8_t type = data[offset];
        const uint8_t *value = data + offset + 1;
        size_t value_length = field_length - 1;
        if ((type == 0x02 || type == 0x03) && (value_length % 2) == 0) {
            for (size_t index = 0; index < value_length; index += 2) {
                uint16_t uuid = (uint16_t)value[index] |
                    (uint16_t)((uint16_t)value[index + 1] << 8);
                if (uuid == BOOKOO_SERVICE_UUID) *has_scale_service = true;
            }
        } else if ((type == 0x08 || type == 0x09) && name[0] == '\0') {
            size_t copy_length = value_length < name_capacity - 1 ?
                value_length : name_capacity - 1;
            for (size_t index = 0; index < copy_length; index++) {
                uint8_t character = value[index];
                name[index] = character >= 0x20 && character <= 0x7E ?
                    (char)character : '?';
            }
            name[copy_length] = '\0';
        }
        offset += field_length;
    }
    return true;
}
