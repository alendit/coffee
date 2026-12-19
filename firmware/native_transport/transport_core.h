#ifndef COFFEE_TRANSPORT_CORE_H
#define COFFEE_TRANSPORT_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define COFFEE_TRANSPORT_PORTS 2
#define COFFEE_TRANSPORT_CHUNK_BYTES 64
#define COFFEE_CAPTURE_OWNER_CAPACITY 8
#define COFFEE_MACHINE_EVENT_CAPACITY 32
#define COFFEE_MACHINE_EVENT_BATCH_MAX 16
#define COFFEE_MACHINE_EVENT_FRAME 0
#define COFFEE_MACHINE_EVENT_GAP 1
#define COFFEE_TIMING_RX 0x01U
#define COFFEE_TIMING_FRAME_READY 0x02U
#define COFFEE_TIMING_RULE_PROCESSED 0x04U
#define COFFEE_TIMING_TX_LOCK_WAIT 0x08U
#define COFFEE_TIMING_TX_ENQUEUE 0x10U
#define COFFEE_INSTALL_PARTIAL 1
// Shared ABI with the fixed-size capture ring in Rust.
#define COFFEE_CAPTURE_RING_CAPACITY 32

typedef enum {
    COFFEE_STATE_STOPPED = 0,
    COFFEE_STATE_STARTING,
    COFFEE_STATE_RUNNING,
    COFFEE_STATE_STOPPING,
    COFFEE_STATE_FAULT,
} coffee_state_t;

typedef enum {
    COFFEE_OK = 0,
    COFFEE_ERR_BUSY = 1,
    COFFEE_ERR_INSTALL = 2,
    COFFEE_ERR_WORKER_CREATE = 3,
    COFFEE_ERR_WORKER_STOP = 4,
    COFFEE_ERR_TX_DRAIN = 5,
    COFFEE_ERR_DRIVER_DELETE = 6,
    COFFEE_ERR_TX_IO = 7,
    COFFEE_ERR_TX_STALLED = 8,
    COFFEE_ERR_CANCELLED = 9,
    COFFEE_ERR_INVALID_WRITE = 10,
    COFFEE_ERR_CONTROL_OWNS_TARGET = 11,
} coffee_error_t;

typedef enum {
    COFFEE_DIR_LCC_TO_GICAR = 0,
    COFFEE_DIR_GICAR_TO_LCC = 1,
} coffee_direction_t;

typedef struct {
    uint8_t pending_total;
    uint8_t pending_by_direction[COFFEE_TRANSPORT_PORTS];
    uint8_t submitters[COFFEE_TRANSPORT_PORTS];
} coffee_generated_admission_t;

typedef enum {
    COFFEE_ORIGIN_MIRRORED = 0,
    COFFEE_ORIGIN_GENERATED = 1,
    COFFEE_ORIGIN_CONTROL = 2,
} coffee_capture_origin_t;

typedef struct {
    uint8_t id;
    int rx;
    int tx;
    int baudrate;
    int bits;
    int parity;
    int stop;
    bool invert_rx;
    bool invert_tx;
} coffee_uart_config_t;

typedef enum {
    COFFEE_CAPTURE_COMPLETE = 0,
    COFFEE_CAPTURE_PARTIAL = 1,
    COFFEE_CAPTURE_TX_ERROR = 2,
    COFFEE_CAPTURE_TX_STALLED = 3,
    COFFEE_CAPTURE_CANCELLED = 4,
} coffee_capture_flags_t;

typedef struct {
    uint32_t sequence;
    uint8_t direction;
    uint8_t origin;
    uint8_t flags;
    uint16_t length;
    uint16_t tx_fifo_enqueued;
    uint64_t rx_read_us;
    uint64_t tx_fifo_enqueued_us;
    uint64_t frame_ready_us;
    uint64_t rule_processed_us;
    uint64_t tx_lock_wait_us;
    uint8_t timing_flags;
    uint8_t bytes[COFFEE_TRANSPORT_CHUNK_BYTES];
    uint8_t record_type;
    uint8_t control_action;
    uint8_t output_length;
    uint8_t output_bytes[COFFEE_TRANSPORT_CHUNK_BYTES];
    uint32_t frame_id;
    uint32_t control_generation;
    uint32_t control_rule_id;
    uint32_t control_request_id;
    char control_session_id[64];
    uint8_t control_owner_count;
    uint32_t control_owner_ids[COFFEE_CAPTURE_OWNER_CAPACITY];
} coffee_capture_record_t;

typedef struct {
    coffee_capture_record_t records[COFFEE_CAPTURE_RING_CAPACITY];
    uint8_t head;
    uint8_t tail;
    uint8_t count;
    uint32_t dropped;
} coffee_capture_ring_t;

typedef struct {
    uint32_t sequence;
    uint32_t frame_id;
    uint8_t kind;
    uint8_t direction;
    uint8_t action;
    uint8_t capture_flags;
    uint8_t length;
    uint8_t output_length;
    uint16_t tx_fifo_enqueued;
    uint32_t lost;
    uint64_t rx_us;
    uint64_t tx_fifo_enqueued_us;
    uint64_t frame_ready_us;
    uint64_t rule_processed_us;
    uint64_t tx_lock_wait_us;
    uint8_t timing_flags;
    uint8_t original[COFFEE_TRANSPORT_CHUNK_BYTES];
    uint8_t output[COFFEE_TRANSPORT_CHUNK_BYTES];
    uint8_t owner_count;
    uint32_t owner_ids[COFFEE_CAPTURE_OWNER_CAPACITY];
} coffee_machine_event_t;

typedef struct {
    uint8_t count;
    uint32_t newest_sequence;
    uint32_t lost;
    coffee_machine_event_t records[COFFEE_MACHINE_EVENT_BATCH_MAX];
} coffee_machine_event_batch_t;

typedef struct {
    coffee_machine_event_t records[COFFEE_MACHINE_EVENT_CAPACITY];
    uint8_t head;
    uint8_t count;
    uint32_t sequence;
    uint32_t lost;
} coffee_machine_event_ring_t;

typedef struct {
    coffee_state_t state;
    uint8_t installed_mask;
    uint8_t worker_mask;
    bool reserved;
    bool fault_latched;
    bool tx_drain_complete;
    bool tx_wire_completion_unknown;
    uint32_t abandoned_bytes;
    coffee_error_t last_error;
} coffee_lifecycle_t;

// A stride mismatch here would let Rust overwrite the next C object.
#if defined(__cplusplus) || __STDC_VERSION__ >= 201112L
#ifdef __cplusplus
#define COFFEE_TRANSPORT_SIZE(t, n) static_assert(sizeof(t) == n, #t)
#else
#define COFFEE_TRANSPORT_SIZE(t, n) _Static_assert(sizeof(t) == n, #t)
#endif
COFFEE_TRANSPORT_SIZE(coffee_capture_record_t, 304);
COFFEE_TRANSPORT_SIZE(coffee_capture_ring_t, 9736);
COFFEE_TRANSPORT_SIZE(coffee_machine_event_t, 232);
COFFEE_TRANSPORT_SIZE(coffee_machine_event_batch_t, 3728);
COFFEE_TRANSPORT_SIZE(coffee_machine_event_ring_t, 7440);
COFFEE_TRANSPORT_SIZE(coffee_lifecycle_t, 20);
COFFEE_TRANSPORT_SIZE(coffee_uart_config_t, 32);
#undef COFFEE_TRANSPORT_SIZE
#endif

typedef enum {
    COFFEE_RESERVATION_NONE = 0,
    COFFEE_RESERVATION_PRECLAIMED,
    COFFEE_RESERVATION_LIFECYCLE,
} coffee_reservation_state_t;

typedef struct {
    coffee_reservation_state_t state;
} coffee_reservation_t;

typedef struct {
    int (*reserve_both)(void *context);
    int (*install_port)(void *context, unsigned port, const void *config);
    int (*create_worker)(void *context, unsigned direction);
    void (*request_stop)(void *context);
    int (*join_worker)(void *context, unsigned direction, uint32_t timeout_ms);
    int (*drain_tx)(void *context, unsigned port, uint32_t timeout_ms);
    int (*delete_driver)(void *context, unsigned port);
    void (*release_both)(void *context);
} coffee_lifecycle_ops_t;

typedef bool (*coffee_reservation_claim_fn)(void *context);
typedef void (*coffee_reservation_release_fn)(void *context);
typedef void (*coffee_lifecycle_publish_fn)(
    void *context, const coffee_lifecycle_t *snapshot);

typedef int (*coffee_tx_write_some_fn)(void *context, const uint8_t *bytes,
                                      size_t length);
typedef bool (*coffee_tx_abort_fn)(void *context);
typedef void (*coffee_tx_pause_fn)(void *context);
typedef bool (*coffee_tx_lock_fn)(void *context, uint32_t wait_steps);
typedef void (*coffee_tx_unlock_fn)(void *context);

typedef enum {
    COFFEE_FORWARD_COMPLETE = 0,
    COFFEE_FORWARD_IO_ERROR,
    COFFEE_FORWARD_STALLED,
    COFFEE_FORWARD_CANCELLED,
    COFFEE_FORWARD_INVALID_WRITE,
    COFFEE_FORWARD_LOCK_TIMEOUT,
    COFFEE_FORWARD_CONTROL_OWNED,
} coffee_forward_result_t;

typedef void (*coffee_tx_finish_fn)(void *context,
                                    coffee_forward_result_t result,
                                    size_t enqueued);

#ifdef __cplusplus
extern "C" {
#endif

bool coffee_capture_ring_push(coffee_capture_ring_t *ring,
                              const coffee_capture_record_t *record);
bool coffee_capture_ring_pop(coffee_capture_ring_t *ring,
                             coffee_capture_record_t *record);
bool coffee_machine_event_ring_push(coffee_machine_event_ring_t *ring,
                                    const coffee_machine_event_t *event);
bool coffee_machine_event_ring_read(
    const coffee_machine_event_ring_t *ring, uint32_t after_sequence,
    uint8_t limit, coffee_machine_event_batch_t *batch);
#ifndef ESP_PLATFORM
size_t coffee_capture_record_jsonl(const coffee_capture_record_t *record,
                                   const char *runtime_id,
                                   const char *profile_revision,
                                   const char *firmware_revision,
                                   const char *transport_revision,
                                   char *line, size_t capacity);
#endif
bool coffee_owner_claim_mask(uint32_t current_mask, uint32_t occupied_mask,
                             uint32_t requested_mask, uint32_t allowed_mask,
                             uint32_t *new_mask);
#ifndef ESP_PLATFORM
bool coffee_validate_uart_pair(const coffee_uart_config_t ports[2],
                               uint64_t allowed_gpio_mask,
                               uint32_t minimum_baudrate,
                               uint32_t maximum_baudrate);
bool coffee_profile_revision_matches(const char *actual, const char *expected);
#endif
bool coffee_validate_egress_bytes(coffee_direction_t direction,
                                  const uint8_t *bytes, size_t length);
bool coffee_generated_admission_reserve(
    coffee_generated_admission_t *admission, coffee_direction_t direction,
    uint8_t limit);
void coffee_generated_admission_submission_complete(
    coffee_generated_admission_t *admission, coffee_direction_t direction,
    bool queue_send_succeeded);
void coffee_generated_admission_dequeued(
    coffee_generated_admission_t *admission, coffee_direction_t direction);

#ifndef ESP_PLATFORM
coffee_forward_result_t coffee_forward_chunk(
    const uint8_t *bytes, size_t length, uint32_t max_wait_steps,
    coffee_tx_write_some_fn write_some, coffee_tx_abort_fn should_abort,
    coffee_tx_pause_fn pause, void *context, size_t *enqueued);
#endif
coffee_forward_result_t coffee_forward_serialized_chunk(
    coffee_direction_t direction, const uint8_t *bytes, size_t length,
    uint32_t lock_wait_steps,
    uint32_t tx_wait_steps,
#ifndef ESP_PLATFORM
    coffee_tx_lock_fn lock,
    coffee_tx_unlock_fn unlock, coffee_tx_write_some_fn write_some,
    coffee_tx_abort_fn should_abort, coffee_tx_pause_fn pause,
    coffee_tx_finish_fn finish,
#endif
    void *context, size_t *enqueued);

#ifndef ESP_PLATFORM
void coffee_lifecycle_init(coffee_lifecycle_t *lifecycle);
#endif
int coffee_reservation_preclaim(coffee_reservation_t *reservation,
                                coffee_reservation_claim_fn claim,
                                void *context);
bool coffee_reservation_transfer_to_lifecycle(
    coffee_reservation_t *reservation);
void coffee_reservation_release(coffee_reservation_t *reservation,
                                coffee_reservation_release_fn release,
                                void *context);
#ifndef ESP_PLATFORM
int coffee_lifecycle_start(coffee_lifecycle_t *lifecycle,
                           const coffee_lifecycle_ops_t *ops, void *context,
                           const void *port_configs[COFFEE_TRANSPORT_PORTS]);
int coffee_lifecycle_start_with_snapshot(
    coffee_lifecycle_t *lifecycle, const coffee_lifecycle_ops_t *ops,
    void *context, const void *port_configs[COFFEE_TRANSPORT_PORTS],
    coffee_lifecycle_publish_fn publish, void *publish_context);
int coffee_lifecycle_stop(coffee_lifecycle_t *lifecycle,
                          const coffee_lifecycle_ops_t *ops, void *context,
                          uint32_t worker_timeout_ms,
                          uint32_t tx_drain_timeout_ms);
void coffee_lifecycle_fault(coffee_lifecycle_t *lifecycle,
                            coffee_error_t error);
#endif

#ifdef __cplusplus
}
#endif

#endif
