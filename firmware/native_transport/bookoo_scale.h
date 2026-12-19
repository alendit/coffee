#ifndef COFFEE_BOOKOO_SCALE_H
#define COFFEE_BOOKOO_SCALE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define COFFEE_SCALE_FRAME_BYTES 20U
#define COFFEE_SCALE_HANDOFF_CAPACITY 8U

typedef struct {
    int32_t weight_cg;
    int32_t flow_cg_s;
    uint32_t scale_timer_ms;
    uint8_t display_unit_code;
    uint8_t battery_percent;
    uint8_t smoothing;
    uint8_t raw_byte_18;
} coffee_scale_decoded_t;

typedef struct {
    uint8_t bytes[COFFEE_SCALE_FRAME_BYTES];
    uint8_t length;
    uint8_t address_type;
    uint8_t address[6];
    uint64_t received_us;
    uint32_t generation;
} coffee_scale_raw_frame_t;

typedef struct {
    bool valid;
    coffee_scale_decoded_t decoded;
    int32_t filtered_weight_cg;
    uint64_t received_us;
    uint32_t generation;
    uint32_t sequence;
    uint32_t invalid_frames;
    uint32_t stale_generation_frames;
    uint32_t lost_frames;
} coffee_scale_snapshot_t;

typedef enum {
    COFFEE_SHOT_SCALE_SAMPLE = 1,
    COFFEE_SHOT_SCALE_QUALITY = 2,
} coffee_shot_scale_kind_t;

typedef enum {
    COFFEE_SHOT_SCALE_REASON_NONE = 0,
    COFFEE_SHOT_SCALE_REASON_MALFORMED = 1,
    COFFEE_SHOT_SCALE_REASON_STALE_GENERATION = 2,
    COFFEE_SHOT_SCALE_REASON_HANDOFF_LOSS = 3,
    COFFEE_SHOT_SCALE_REASON_CALLBACK_LOSS = 4,
    COFFEE_SHOT_SCALE_REASON_DISCONNECT = 5,
    COFFEE_SHOT_SCALE_REASON_HOST_FAILURE = 6,
    COFFEE_SHOT_SCALE_REASON_DEVICE_SELECTION = 7,
    COFFEE_SHOT_SCALE_REASON_TARE_REQUEST = 8,
    COFFEE_SHOT_SCALE_REASON_TARE_TRANSPORT_COMPLETE = 9,
    COFFEE_SHOT_SCALE_REASON_TARE_VERIFIED = 10,
    COFFEE_SHOT_SCALE_REASON_TARE_UNKNOWN = 11,
    COFFEE_SHOT_SCALE_REASON_INGRESS_LOSS = 12,
    COFFEE_SHOT_SCALE_REASON_GENERATION_CHANGE = 13,
    COFFEE_SHOT_SCALE_REASON_STREAM_READY = 14,
    COFFEE_SHOT_SCALE_REASON_TARE_SUBMITTED = 15,
    COFFEE_SHOT_SCALE_REASON_DISCONTINUITY = 16,
    COFFEE_SHOT_SCALE_REASON_GAP = 17,
} coffee_shot_scale_reason_t;

/* Detail on a TARE_SUBMITTED event. */
enum { COFFEE_SHOT_SCALE_TARE_AT_SHOT_START = 1 };

enum {
    COFFEE_SHOT_SCALE_QUALITY_MALFORMED = 1U << 0,
    COFFEE_SHOT_SCALE_QUALITY_STALE_GENERATION = 1U << 1,
    COFFEE_SHOT_SCALE_QUALITY_HANDOFF_LOSS = 1U << 2,
    COFFEE_SHOT_SCALE_QUALITY_CALLBACK_LOSS = 1U << 3,
    COFFEE_SHOT_SCALE_QUALITY_DISCONNECT = 1U << 4,
    COFFEE_SHOT_SCALE_QUALITY_HOST_FAILURE = 1U << 5,
    COFFEE_SHOT_SCALE_QUALITY_DEVICE_SELECTION = 1U << 6,
    COFFEE_SHOT_SCALE_QUALITY_TARE = 1U << 7,
    COFFEE_SHOT_SCALE_QUALITY_INGRESS_LOSS = 1U << 8,
    COFFEE_SHOT_SCALE_QUALITY_GENERATION_GAP = 1U << 9,
    COFFEE_SHOT_SCALE_QUALITY_DISCONTINUITY = 1U << 10,
    COFFEE_SHOT_SCALE_QUALITY_GAP = 1U << 11,
    COFFEE_SHOT_SCALE_QUALITY_TAIL_TIMEOUT = 1U << 12,
    COFFEE_SHOT_SCALE_QUALITY_TAIL_INTERRUPTED = 1U << 13,
};

typedef struct {
    uint8_t kind;
    uint8_t reason;
    uint8_t address_type;
    uint8_t display_unit_code;
    uint8_t battery_percent;
    uint8_t smoothing;
    uint8_t raw_byte_18;
    uint8_t reserved;
    uint8_t address[6];
    uint32_t generation;
    uint32_t scale_sequence;
    uint32_t count;
    uint32_t request_id;
    int32_t detail_status;
    uint32_t quality_flags;
    uint64_t received_us;
    uint64_t loss_first_us;
    uint64_t loss_last_us;
    int32_t weight_cg;
    int32_t filtered_weight_cg;
    int32_t reported_flow_cg_s;
    uint32_t scale_timer_ms;
} coffee_shot_scale_event_t;

/* A single callback observation. Rust classifies and queues a detached copy. */
bool coffee_submit_scale_quality(uint8_t reason, uint64_t received_us,
    uint32_t generation, uint32_t sequence, uint8_t address_type,
    const uint8_t address[6], uint32_t request_id, int32_t detail_status);

/* Provenance for the accepted sample that produced a live shot delta. */
typedef struct {
    uint8_t valid;
    uint8_t flow_valid;
    uint8_t address_type;
    uint8_t address[6];
    uint32_t generation;
    uint32_t sequence;
    uint32_t flow_epoch;
    uint64_t received_us;
    int32_t filtered_weight_cg;
    int32_t reported_flow_cg_s;
} coffee_shot_stop_scale_sample_t;

/* Published live quality and sample generation share one lock in the owner.
 * Invalidations preserve the last decoded values internally but never expose
 * them as a fresh live sample. */
typedef struct {
    bool connected;
    uint32_t generation;
    coffee_scale_snapshot_t sample;
} coffee_scale_live_t;

/* The callback owns only this bounded raw handoff under a short critical
 * section. Detach a batch under that same section, then process it unlocked. */
typedef struct {
    coffee_scale_raw_frame_t frames[COFFEE_SCALE_HANDOFF_CAPACITY];
    uint32_t head;
    uint32_t tail;
    uint32_t lost_frames;
    uint64_t unreported_lost_first_us;
    uint64_t unreported_lost_last_us;
} coffee_scale_handoff_t;

#ifndef ESP_PLATFORM
/* Differential host fixture only. On the controller Rust owns this state. */
typedef struct {
    uint32_t generation;
    uint32_t invalid_frames;
    uint32_t stale_generation_frames;
    coffee_scale_snapshot_t latest;
    int32_t weight_history[3];
    uint8_t weight_history_count;
    uint8_t weight_history_next;
} coffee_scale_processor_t;

typedef enum {
    COFFEE_SCALE_PROCESS_VALID = 0,
    COFFEE_SCALE_PROCESS_INVALID = 1,
    COFFEE_SCALE_PROCESS_STALE_GENERATION = 2,
} coffee_scale_process_result_t;

bool coffee_scale_decode_frame(const uint8_t *bytes, size_t length,
                               coffee_scale_decoded_t *decoded);
#endif
void coffee_scale_handoff_init(coffee_scale_handoff_t *handoff);
bool coffee_scale_handoff_push(coffee_scale_handoff_t *handoff,
                                const uint8_t *bytes, size_t length,
                                uint64_t received_us, uint32_t generation,
                                uint8_t address_type,
                                const uint8_t address[6]);
size_t coffee_scale_handoff_take(coffee_scale_handoff_t *handoff,
                                 coffee_scale_raw_frame_t *frames,
                                 size_t maximum_frames,
                                 uint32_t *lost_frames,
                                 uint64_t *lost_first_us,
                                 uint64_t *lost_last_us);
#ifndef ESP_PLATFORM
void coffee_scale_processor_init(coffee_scale_processor_t *processor);
uint32_t coffee_scale_processor_new_generation(
    coffee_scale_processor_t *processor);
void coffee_scale_processor_process(coffee_scale_processor_t *processor,
                                   const coffee_scale_raw_frame_t *frames,
                                   size_t count, uint32_t lost_frames);
coffee_scale_process_result_t coffee_scale_processor_process_one(
    coffee_scale_processor_t *processor,
    const coffee_scale_raw_frame_t *frame,
    uint32_t lost_frames,
    coffee_scale_snapshot_t *snapshot);
bool coffee_scale_record_event_from_frame(
    const coffee_scale_raw_frame_t *frame,
    coffee_scale_process_result_t result,
    const coffee_scale_snapshot_t *snapshot,
    coffee_shot_scale_event_t *event);
void coffee_scale_processor_snapshot(const coffee_scale_processor_t *processor,
                                     coffee_scale_snapshot_t *snapshot);
#endif
void coffee_scale_live_init(coffee_scale_live_t *live);
void coffee_scale_live_connect(coffee_scale_live_t *live, uint32_t generation);
void coffee_scale_live_invalidate(coffee_scale_live_t *live);
void coffee_scale_live_disconnect(coffee_scale_live_t *live);
#ifndef ESP_PLATFORM
bool coffee_scale_live_publish(coffee_scale_live_t *live, bool owner_ready,
                               const coffee_scale_snapshot_t *snapshot);
#endif
void coffee_scale_live_snapshot(const coffee_scale_live_t *live,
                                bool owner_ready,
                                coffee_scale_snapshot_t *snapshot);

/* Parse only bounded advertisement bytes outside the NimBLE callback. Names
 * are NUL-terminated ASCII and never exceed name_capacity - 1 bytes. */
bool coffee_scale_parse_advertisement(const uint8_t *data, size_t length,
                                      char *name, size_t name_capacity,
                                      bool *has_scale_service);

#ifdef __cplusplus
}
#endif

#endif
