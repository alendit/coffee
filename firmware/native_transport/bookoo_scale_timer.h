#ifndef COFFEE_BOOKOO_SCALE_TIMER_H
#define COFFEE_BOOKOO_SCALE_TIMER_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define COFFEE_BOOKOO_TIMER_SHOT_ID_BYTES 33U
#define COFFEE_BOOKOO_TIMER_EVENT_QUEUE_CAPACITY 8U

typedef enum {
    COFFEE_BOOKOO_TIMER_PHASE_NONE = 0,
    COFFEE_BOOKOO_TIMER_PHASE_SHOT_START = 1,
    COFFEE_BOOKOO_TIMER_PHASE_START = 2,
    COFFEE_BOOKOO_TIMER_PHASE_END = 3,
} coffee_bookoo_timer_phase_t;

/* A shot-start event may also carry a ready normal-brew start. */
#define COFFEE_BOOKOO_TIMER_EVENT_START_READY 0x01U

typedef struct {
    uint8_t phase;
    uint8_t flags;
    uint8_t reserved[2];
    uint32_t lifecycle_epoch;
    uint64_t shot_start_us;
    /* With START_READY, this is the normal-brew boundary. */
    uint64_t phase_boundary_us;
    uint64_t phase_at_us;
    char shot_id[COFFEE_BOOKOO_TIMER_SHOT_ID_BYTES];
} coffee_bookoo_timer_event_t;

typedef struct {
    uint32_t lifecycle_epoch;
    uint64_t shot_start_us;
    uint64_t phase_start_us;
    uint8_t active;
    uint8_t reset_sent;
    uint8_t started;
    uint8_t ended;
    uint8_t provisional_seen;
    char shot_id[COFFEE_BOOKOO_TIMER_SHOT_ID_BYTES];
} coffee_bookoo_timer_phase_observer_t;

#ifdef ESP_PLATFORM
typedef struct { uint64_t opaque[73]; } coffee_bookoo_timer_event_queue_t;
#else
typedef struct {
    coffee_bookoo_timer_event_t events[
        COFFEE_BOOKOO_TIMER_EVENT_QUEUE_CAPACITY];
    uint8_t head;
    uint8_t tail;
    uint8_t count;
    uint32_t dropped;
} coffee_bookoo_timer_event_queue_t;
#endif

typedef enum {
    COFFEE_BOOKOO_TIMER_COMMAND_NONE = 0,
    COFFEE_BOOKOO_TIMER_COMMAND_RESET = 1,
    COFFEE_BOOKOO_TIMER_COMMAND_START = 2,
    COFFEE_BOOKOO_TIMER_COMMAND_STOP = 3,
} coffee_bookoo_timer_command_t;

typedef enum {
    COFFEE_BOOKOO_TIMER_COMMAND_NOT_REQUESTED = 0,
    COFFEE_BOOKOO_TIMER_COMMAND_QUEUED = 1,
    COFFEE_BOOKOO_TIMER_COMMAND_SUBMITTED = 2,
    COFFEE_BOOKOO_TIMER_COMMAND_TRANSPORT_COMPLETE = 3,
    COFFEE_BOOKOO_TIMER_COMMAND_ERROR = 4,
    COFFEE_BOOKOO_TIMER_COMMAND_UNKNOWN = 5,
} coffee_bookoo_timer_command_state_t;

typedef enum {
    COFFEE_BOOKOO_TIMER_STATE_NONE = 0,
    COFFEE_BOOKOO_TIMER_STATE_QUEUED = 1,
    COFFEE_BOOKOO_TIMER_STATE_SUBMITTED = 2,
    COFFEE_BOOKOO_TIMER_STATE_RUNNING_UNCONFIRMED = 3,
    COFFEE_BOOKOO_TIMER_STATE_STOP_QUEUED = 4,
    COFFEE_BOOKOO_TIMER_STATE_STOP_SUBMITTED = 5,
    COFFEE_BOOKOO_TIMER_STATE_COMPLETE = 6,
    COFFEE_BOOKOO_TIMER_STATE_SKIPPED = 7,
    COFFEE_BOOKOO_TIMER_STATE_ERROR = 8,
    COFFEE_BOOKOO_TIMER_STATE_UNKNOWN = 9,
    COFFEE_BOOKOO_TIMER_STATE_WAITING_FOR_START = 10,
} coffee_bookoo_timer_state_t;

typedef enum {
    COFFEE_BOOKOO_TIMER_REASON_NONE = 0,
    COFFEE_BOOKOO_TIMER_REASON_OWNER_NOT_READY = 1,
    COFFEE_BOOKOO_TIMER_REASON_LATE_CONNECTION = 2,
    COFFEE_BOOKOO_TIMER_REASON_EVENT_QUEUE_FULL = 3,
    COFFEE_BOOKOO_TIMER_REASON_INVALID_EVENT = 4,
    COFFEE_BOOKOO_TIMER_REASON_ENDED_BEFORE_START = 5,
    COFFEE_BOOKOO_TIMER_REASON_TRANSPORT_ERROR = 6,
    COFFEE_BOOKOO_TIMER_REASON_DISCONNECT = 7,
    COFFEE_BOOKOO_TIMER_REASON_WRITE_TIMEOUT = 8,
    COFFEE_BOOKOO_TIMER_REASON_CONNECTION_CHANGED = 9,
} coffee_bookoo_timer_reason_t;

typedef struct {
    uint8_t state;
    uint8_t last_command;
    uint8_t reset_state;
    uint8_t start_state;
    uint8_t stop_state;
    uint8_t reason;
    uint32_t lifecycle_epoch;
    uint32_t connection_generation;
    uint32_t request_id;
    int32_t transport_status;
    uint64_t phase_boundary_us;
    uint64_t phase_at_us;
    uint64_t machine_end_us;
    uint64_t submitted_us;
    uint64_t completed_us;
    char shot_id[COFFEE_BOOKOO_TIMER_SHOT_ID_BYTES];
} coffee_bookoo_timer_status_t;

#ifdef ESP_PLATFORM
typedef struct { uint64_t opaque[18]; } coffee_bookoo_timer_owner_t;
#else
typedef struct {
    coffee_bookoo_timer_status_t status;
    uint8_t active;
    uint8_t ended;
    uint8_t start_may_have_reached;
    uint8_t inflight_command;
    uint8_t address_type;
    uint8_t address[6];
    uint64_t deadline_us;
    uint64_t shot_start_us;
    uint32_t next_request_id;
} coffee_bookoo_timer_owner_t;
#endif

/* native_start_qualified is supplied only for a committed native START after
 * cleaning admission, never for an arbitrary already-active machine shot. */
bool coffee_bookoo_timer_phase_observe(
    coffee_bookoo_timer_phase_observer_t *observer,
    const char *shot_id, uint32_t lifecycle_epoch, bool live_machine,
    bool cleaning_qualification_pending, uint64_t observed_at_us,
    uint64_t shot_start_us, bool preinfusion_enabled,
    uint8_t preinfusion_failure_reason, bool has_normal_brew_start,
    uint64_t normal_brew_start_us, bool has_machine_end,
    uint64_t machine_end_us, bool native_start_qualified,
    coffee_bookoo_timer_event_t *event);

typedef struct {
    uint64_t ready_us;
    uint32_t generation;
    uint8_t address_type, address[6];
    bool ready;
} coffee_timer_link_t;

coffee_timer_link_t coffee_scale_timer_link_locked(void);
bool coffee_timer_admit(coffee_bookoo_timer_owner_t *, coffee_bookoo_timer_event_queue_t *,
    const coffee_bookoo_timer_event_t *, bool online, uint64_t now_us,
    uint64_t timeout_us, int32_t invalid_state);
bool coffee_timer_drain(coffee_bookoo_timer_owner_t *, coffee_bookoo_timer_event_queue_t *,
    const coffee_timer_link_t *, uint64_t now_us, uint64_t timeout_us);
uint8_t coffee_timer_prepare(coffee_bookoo_timer_owner_t *, const coffee_timer_link_t *,
    bool busy, uint64_t now_us, uint64_t timeout_us, int32_t invalid_state, uint8_t payload[6]);
bool coffee_timer_receipt(coffee_bookoo_timer_owner_t *, uint32_t generation,
    uint8_t kind, const uint8_t address[6], uint8_t submitted,
    int32_t result, uint64_t now_us);
uint32_t coffee_timer_snapshot(const coffee_bookoo_timer_owner_t *,
    const coffee_bookoo_timer_event_queue_t *, coffee_bookoo_timer_status_t *);

#ifndef ESP_PLATFORM
// Fine-grained transitions are exposed only for differential host replay.
void coffee_bookoo_timer_event_queue_init(
    coffee_bookoo_timer_event_queue_t *queue);
bool coffee_bookoo_timer_event_queue_push(
    coffee_bookoo_timer_event_queue_t *queue,
    const coffee_bookoo_timer_event_t *event);
bool coffee_bookoo_timer_event_queue_pop(
    coffee_bookoo_timer_event_queue_t *queue,
    coffee_bookoo_timer_event_t *event);

void coffee_bookoo_timer_owner_init(coffee_bookoo_timer_owner_t *owner);
void coffee_bookoo_timer_skip(coffee_bookoo_timer_owner_t *owner,
    const coffee_bookoo_timer_event_t *event, uint8_t reason);
bool coffee_bookoo_timer_begin(coffee_bookoo_timer_owner_t *owner,
    const coffee_bookoo_timer_event_t *event, uint64_t ready_at_us,
    uint32_t connection_generation, uint8_t address_type,
    const uint8_t address[6], uint64_t now_us, uint64_t timeout_us);
bool coffee_bookoo_timer_start(coffee_bookoo_timer_owner_t *owner,
    const coffee_bookoo_timer_event_t *event);
bool coffee_bookoo_timer_end(coffee_bookoo_timer_owner_t *owner,
    const coffee_bookoo_timer_event_t *event, uint64_t now_us,
    uint64_t timeout_us);
uint8_t coffee_bookoo_timer_next_command(
    const coffee_bookoo_timer_owner_t *owner);
bool coffee_bookoo_timer_mark_submitted(coffee_bookoo_timer_owner_t *owner,
    uint8_t command, uint64_t now_us, uint64_t timeout_us);
bool coffee_bookoo_timer_complete(coffee_bookoo_timer_owner_t *owner,
    uint8_t command, int32_t transport_status, uint64_t now_us);
#endif
bool coffee_bookoo_timer_expire(coffee_bookoo_timer_owner_t *owner,
    uint64_t now_us);
void coffee_bookoo_timer_connection_lost(
    coffee_bookoo_timer_owner_t *owner, uint32_t connection_generation,
    int32_t transport_status);
#ifndef ESP_PLATFORM
bool coffee_bookoo_timer_link_matches(
    const coffee_bookoo_timer_owner_t *owner,
    uint32_t connection_generation, uint8_t address_type,
    const uint8_t address[6]);
bool coffee_bookoo_timer_is_active(
    const coffee_bookoo_timer_owner_t *owner);
#endif
bool coffee_bookoo_timer_write_pending(
    const coffee_bookoo_timer_owner_t *owner);
uint64_t coffee_bookoo_timer_deadline_us(
    const coffee_bookoo_timer_owner_t *owner);
#ifndef ESP_PLATFORM
bool coffee_bookoo_timer_command_payload(uint8_t command, uint8_t out[6]);
#endif
const char *coffee_bookoo_timer_state_name(uint8_t state);
const char *coffee_bookoo_timer_command_state_name(uint8_t state);
const char *coffee_bookoo_timer_command_name(uint8_t command);
const char *coffee_bookoo_timer_reason_name(uint8_t reason);

#ifdef __cplusplus
}
#endif

#endif
