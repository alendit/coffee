#ifndef COFFEE_BOOKOO_SCALE_ATT_TRACE_H
#define COFFEE_BOOKOO_SCALE_ATT_TRACE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define COFFEE_SCALE_ATT_TRACE_CAPACITY 512U
#define COFFEE_SCALE_ATT_TRACE_MAX_PDU_BYTES 527U
#define COFFEE_SCALE_ATT_TRACE_MAX_DURATION_MS 45000U
#define COFFEE_SCALE_ATT_TRACE_PAGE_RECORDS 4U
#define COFFEE_SCALE_ATT_TRACE_PAGE_BYTES 512U
#define COFFEE_SCALE_ATT_TRACE_PENDING_RESULT INT32_MIN

typedef enum {
    COFFEE_SCALE_ATT_TRACE_EMPTY = 0,
    COFFEE_SCALE_ATT_TRACE_ARMED,
    COFFEE_SCALE_ATT_TRACE_CAPTURING,
    COFFEE_SCALE_ATT_TRACE_STOPPED,
    COFFEE_SCALE_ATT_TRACE_DISCONNECTED,
    COFFEE_SCALE_ATT_TRACE_EXPIRED,
    COFFEE_SCALE_ATT_TRACE_FULL,
} coffee_scale_att_trace_state_t;

typedef enum {
    COFFEE_SCALE_ATT_TRACE_RX = 1,
    COFFEE_SCALE_ATT_TRACE_TX = 2,
} coffee_scale_att_trace_direction_t;

enum {
    COFFEE_SCALE_ATT_TRACE_FLAG_TRUNCATED = 1U << 0,
    COFFEE_SCALE_ATT_TRACE_FLAG_COPY_FAILED = 1U << 1,
    COFFEE_SCALE_ATT_TRACE_FLAG_RESULT_PENDING = 1U << 2,
    COFFEE_SCALE_ATT_TRACE_FLAG_NO_PDU = 1U << 3,
    COFFEE_SCALE_ATT_TRACE_FLAG_COPY_PENDING = 1U << 4,
};

typedef int (*coffee_scale_att_trace_copy_fn)(void *context, size_t length,
                                              uint8_t *destination);

typedef struct {
    uint64_t time_us;
    uint32_t connection_generation;
    uint32_t pdu_length;
    uint16_t connection_handle;
    uint16_t cid;
    uint16_t captured_length;
    int32_t result;
    uint8_t direction;
    uint8_t flags;
    uint8_t pdu[COFFEE_SCALE_ATT_TRACE_MAX_PDU_BYTES];
} coffee_scale_att_trace_record_t;

typedef struct {
    coffee_scale_att_trace_record_t *records;
    uint64_t arm_deadline_us;
    uint64_t armed_at_us;
    uint64_t connection_birth_at_us;
    uint64_t connected_at_us;
    uint64_t stopped_at_us;
    uint64_t gattc_timeout_at_us;
    uint64_t completion_serial;
    uint32_t capture_id;
    uint32_t connection_generation;
    uint32_t record_count;
    uint32_t dropped_packets;
    uint32_t truncated_packets;
    uint32_t copy_failures;
    uint32_t stale_completions;
    uint16_t writers;
    uint16_t capacity;
    uint16_t connection_handle;
    uint16_t disconnect_status;
    uint16_t gattc_timeout_handle;
    uint16_t gattc_timeout_cid;
    uint32_t gattc_timeout_generation;
    int32_t gattc_timeout_status;
    int32_t terminate_result;
    uint8_t state;
    uint8_t gattc_timeout_opcode;
    uint8_t gattc_timeout_reason;
    bool connection_birth_seen;
    bool gattc_timeout_seen;
} coffee_scale_att_trace_t;

typedef struct {
    uint64_t arm_deadline_us;
    uint64_t armed_at_us;
    uint64_t connection_birth_at_us;
    uint64_t connected_at_us;
    uint64_t stopped_at_us;
    uint64_t gattc_timeout_at_us;
    uint32_t capture_id;
    uint32_t connection_generation;
    uint32_t record_count;
    uint32_t dropped_packets;
    uint32_t truncated_packets;
    uint32_t copy_failures;
    uint32_t stale_completions;
    uint16_t capacity;
    uint16_t connection_handle;
    uint16_t disconnect_status;
    uint16_t gattc_timeout_handle;
    uint16_t gattc_timeout_cid;
    uint32_t gattc_timeout_generation;
    int32_t gattc_timeout_status;
    int32_t terminate_result;
    uint8_t state;
    uint8_t gattc_timeout_opcode;
    uint8_t gattc_timeout_reason;
    bool connection_birth_seen;
    bool gattc_timeout_seen;
} coffee_scale_att_trace_snapshot_t;

void coffee_scale_att_trace_init(coffee_scale_att_trace_t *trace);
bool coffee_scale_att_trace_set_storage(
    coffee_scale_att_trace_t *trace, coffee_scale_att_trace_record_t *records,
    uint16_t capacity);
bool coffee_scale_att_trace_arm(coffee_scale_att_trace_t *trace,
                                uint32_t capture_id, uint64_t now_us,
                                uint32_t duration_ms);
bool coffee_scale_att_trace_connected(coffee_scale_att_trace_t *trace,
                                      uint16_t connection_handle,
                                      uint32_t connection_generation,
                                      uint64_t now_us);
bool coffee_scale_att_trace_bind_birth(coffee_scale_att_trace_t *trace,
                                       uint16_t connection_handle,
                                       uint32_t connection_generation,
                                       uint64_t now_us);
uint64_t coffee_scale_att_trace_reserve_packet(
    coffee_scale_att_trace_t *trace, uint64_t time_us, uint8_t direction,
    uint16_t connection_handle, uint32_t connection_generation, uint16_t cid,
    size_t pdu_length, uint8_t **destination, uint16_t *copy_length);
bool coffee_scale_att_trace_complete_copy(coffee_scale_att_trace_t *trace,
                                          uint64_t cookie, bool copied);
uint64_t coffee_scale_att_trace_begin_packet(
    coffee_scale_att_trace_t *trace, uint64_t time_us, uint8_t direction,
    uint16_t connection_handle, uint32_t connection_generation, uint16_t cid,
    size_t pdu_length, coffee_scale_att_trace_copy_fn copy, void *context);
uint64_t coffee_scale_att_trace_receive_fault(
    coffee_scale_att_trace_t *trace, uint64_t time_us,
    uint16_t connection_handle, uint32_t connection_generation, uint16_t cid,
    int32_t result);
bool coffee_scale_att_trace_finish_packet(coffee_scale_att_trace_t *trace,
                                          uint64_t cookie, int32_t result);
bool coffee_scale_att_trace_stop(coffee_scale_att_trace_t *trace,
                                 uint64_t now_us);
bool coffee_scale_att_trace_disconnected(coffee_scale_att_trace_t *trace,
                                        uint64_t now_us,
                                        uint16_t connection_handle,
                                        uint32_t connection_generation,
                                        uint16_t status);
bool coffee_scale_att_trace_expire(coffee_scale_att_trace_t *trace,
                                  uint64_t now_us);
bool coffee_scale_att_trace_next_deadline(
    const coffee_scale_att_trace_t *trace, uint64_t *deadline_us);
bool coffee_scale_att_trace_record_gattc_timeout(
    coffee_scale_att_trace_t *trace, uint64_t now_us,
    uint16_t connection_handle, uint16_t cid, uint8_t opcode,
    uint32_t connection_generation, int32_t timeout_status,
    uint8_t requested_reason, int32_t terminate_result);
void coffee_scale_att_trace_snapshot(
    const coffee_scale_att_trace_t *trace,
    coffee_scale_att_trace_snapshot_t *snapshot);
size_t coffee_scale_att_trace_copy_page(
    const coffee_scale_att_trace_t *trace, uint32_t capture_id,
    uint32_t cursor, coffee_scale_att_trace_record_t *records,
    size_t record_capacity, uint32_t *next_cursor);
bool coffee_scale_att_trace_page_complete(
    const coffee_scale_att_trace_t *trace, uint32_t cursor);
const char *coffee_scale_att_trace_state_name(uint8_t state);

#endif
