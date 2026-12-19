#ifndef COFFEE_CONTROL_CORE_H
#define COFFEE_CONTROL_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "transport_core.h"

#define COFFEE_CONTROL_MAX_FRAME_BYTES 64
#define COFFEE_CONTROL_MAX_RULES 8
#define COFFEE_CONTROL_MAX_OWNERS 8
#define COFFEE_CONTROL_MAX_PROGRAM_STEPS 8
#define COFFEE_CONTROL_OBSERVATION_CAPACITY 32
#define COFFEE_CONTROL_POLL_MAX 16
#define COFFEE_CONTROL_SESSION_ID_BYTES 64
#define COFFEE_CONTROL_RUNTIME_ID_BYTES 65
#define COFFEE_CONTROL_PROFILE_REVISION_BYTES 65
#define COFFEE_CONTROL_MIN_HOLD_US 1000U
#define COFFEE_CONTROL_MAX_HOLD_US 250000U
#define COFFEE_CONTROL_MIN_LEASE_MS 10U
#define COFFEE_CONTROL_MAX_LEASE_MS 60000U
#define COFFEE_CONTROL_PLAN_WIRE_MAX_BYTES 4608U
#define COFFEE_CONTROL_SERVICE_WIRE_MAX_BYTES 1024U
#define COFFEE_CONTROL_AUTO_STOP_SHOT_ID_BYTES 33U
#define COFFEE_CONTROL_PROGRAM_FLAG_AUTO_STOP 0x04U
#define COFFEE_CONTROL_RULE_ID_HISTORY 64U
#define COFFEE_CONTROL_REQUEST_RECEIPTS 16U
#define COFFEE_CONTROL_STARTUP_PRIME_PUMP_MASK 0x10U
#define COFFEE_CONTROL_STARTUP_PRIME_VALVE_MASK 0x20U
#define COFFEE_CONTROL_STARTUP_PRIME_MAX_ON_US 3000000U
#define COFFEE_CONTROL_STARTUP_PRIME_SETUP_MAX_US 1000000U
#define COFFEE_CONTROL_STEAM_WATER_LEASE_US 500000ULL

typedef enum {
    COFFEE_CONTROL_ACTION_PASS = 0,
    COFFEE_CONTROL_ACTION_PATCH,
    COFFEE_CONTROL_ACTION_REPLACE,
    COFFEE_CONTROL_ACTION_DROP,
} coffee_control_action_t;

typedef enum {
    COFFEE_CONTROL_OK = 0,
    COFFEE_CONTROL_ERR_INVALID = 1,
    COFFEE_CONTROL_ERR_BUSY = 2,
    COFFEE_CONTROL_ERR_SESSION = 3,
    COFFEE_CONTROL_ERR_EXPIRED = 4,
    COFFEE_CONTROL_ERR_GENERATION = 5,
    COFFEE_CONTROL_ERR_CAPACITY = 6,
    COFFEE_CONTROL_ERR_PROFILE = 7,
    COFFEE_CONTROL_ERR_CONFLICT = 8,
} coffee_control_result_t;

typedef struct {
    uint8_t length;
    uint8_t header;
    uint8_t checksum_start;
    uint8_t checksum_end;
    uint8_t checksum_offset;
    uint8_t checksum_mask;
    uint32_t hold_us;
    uint8_t editable_mask[COFFEE_CONTROL_MAX_FRAME_BYTES];
} coffee_control_descriptor_t;

typedef struct {
    uint32_t id;
    coffee_direction_t direction;
    coffee_control_action_t action;
    uint8_t max_applications; /* zero means unlimited */
    uint8_t applied_count;
    uint8_t match_mask[COFFEE_CONTROL_MAX_FRAME_BYTES];
    uint8_t match_value[COFFEE_CONTROL_MAX_FRAME_BYTES];
    uint8_t edit_mask[COFFEE_CONTROL_MAX_FRAME_BYTES];
    uint8_t edit_value[COFFEE_CONTROL_MAX_FRAME_BYTES];
    uint8_t replacement[COFFEE_CONTROL_MAX_FRAME_BYTES];
} coffee_control_rule_t;

typedef struct {
    bool enabled[COFFEE_TRANSPORT_PORTS];
    coffee_control_descriptor_t descriptors[COFFEE_TRANSPORT_PORTS];
    uint8_t rule_count[COFFEE_TRANSPORT_PORTS];
    coffee_control_rule_t rules[COFFEE_TRANSPORT_PORTS]
                               [COFFEE_CONTROL_MAX_RULES];
    uint32_t generation;
} coffee_control_plan_t;

typedef enum {
    COFFEE_CONTROL_REQUEST_NEW = 0,
    COFFEE_CONTROL_REQUEST_DUPLICATE = 1,
    COFFEE_CONTROL_REQUEST_CONFLICT = -1,
    COFFEE_CONTROL_REQUEST_TOO_OLD = -2,
    COFFEE_CONTROL_REQUEST_SESSION = -3,
} coffee_control_request_result_t;

typedef struct {
    bool valid;
    bool duplicate; /* set only on a returned replay snapshot */
    uint8_t operation;
    uint8_t state;
    uint8_t error;
    uint8_t control_result;
    uint8_t direction;
    uint32_t request_id;
    uint8_t fingerprint[32];
    uint32_t generation;
    uint32_t boundary_frame_id;
    uint16_t bytes_enqueued;
    uint64_t lease_expires_us;
} coffee_control_request_receipt_t;

typedef struct {
    char session_id[COFFEE_CONTROL_SESSION_ID_BYTES];
    uint32_t watermark;
    uint8_t next;
    coffee_control_request_receipt_t receipts[COFFEE_CONTROL_REQUEST_RECEIPTS];
} coffee_control_request_ledger_t;

typedef struct {
    uint32_t sequence;
    uint32_t frame_id;
    uint32_t generation;
    uint32_t rule_id;
    uint8_t direction;
    uint8_t action;
    uint8_t length;
    uint64_t rx_us;
    uint8_t original[COFFEE_CONTROL_MAX_FRAME_BYTES];
} coffee_control_observation_t;

typedef struct {
    bool ready;
    bool control_action;
    bool dropped;
    bool service_action;
    uint8_t service_owner_count;
    uint32_t service_owner_ids[COFFEE_CONTROL_MAX_OWNERS];
    uint8_t direction;
    uint8_t length;
    uint8_t output_length;
    uint8_t action;
    uint8_t output_flags;
    uint32_t frame_id;
    uint32_t generation;
    uint32_t rule_id;
    uint32_t request_id;
    bool injection;
    bool startup_prime;
    bool startup_prime_off;
    uint32_t steam_water_generation;
    bool preinfusion_frame;
    bool preinfusion_stop;
    uint32_t preinfusion_generation;
    char preinfusion_shot_id[COFFEE_CONTROL_AUTO_STOP_SHOT_ID_BYTES];
    bool tx_succeeded;
    uint32_t startup_prime_generation;
    uint64_t rx_us;
    uint64_t frame_ready_us;
    uint64_t rule_processed_us;
    uint64_t tx_lock_wait_us;
    uint64_t tx_fifo_enqueued_us;
    uint8_t timing_flags;
    coffee_control_descriptor_t descriptor;
    uint8_t original[COFFEE_CONTROL_MAX_FRAME_BYTES];
    uint8_t output[COFFEE_CONTROL_MAX_FRAME_BYTES];
    char session_id[COFFEE_CONTROL_SESSION_ID_BYTES];
} coffee_control_event_t;

typedef struct {
    uint32_t duration_frames;
    uint8_t values[COFFEE_CONTROL_MAX_FRAME_BYTES];
} coffee_control_program_step_t;

typedef enum {
    COFFEE_CONTROL_SERVICE_CLAIM = 1,
    COFFEE_CONTROL_SERVICE_PROGRAM = 2,
    COFFEE_CONTROL_SERVICE_CANCEL = 3,
    COFFEE_CONTROL_SERVICE_RENEW = 4,
    COFFEE_CONTROL_SERVICE_RELEASE = 5,
} coffee_control_service_operation_t;

typedef struct {
    coffee_control_service_operation_t operation;
    uint32_t owner_id;
    uint32_t lease_ms;
    uint32_t after_frames;
    bool enabled[COFFEE_TRANSPORT_PORTS];
    coffee_control_descriptor_t descriptors[COFFEE_TRANSPORT_PORTS];
    uint8_t masks[COFFEE_TRANSPORT_PORTS][COFFEE_CONTROL_MAX_FRAME_BYTES];
    uint8_t direction;
    bool repeat;
    bool hold;
    uint8_t step_count;
    coffee_control_program_step_t steps[COFFEE_CONTROL_MAX_PROGRAM_STEPS];
    bool auto_stop;
    uint32_t auto_stop_run_generation;
    uint32_t auto_stop_lifecycle_epoch;
    char auto_stop_shot_id[COFFEE_CONTROL_AUTO_STOP_SHOT_ID_BYTES];
} coffee_control_service_request_t;

typedef struct {
    uint8_t count;
    uint32_t lost;
    coffee_control_observation_t records[COFFEE_CONTROL_POLL_MAX];
} coffee_control_poll_t;

// The device allocates this owner once, in external RAM. Rust alone defines
// the layout. Never copy a live owner or let a handle escape control_lock.
typedef struct coffee_control_core coffee_control_core_t;
#ifndef ESP_PLATFORM
// Standalone host fixtures reserve the original RAM budget without an allocator.
struct coffee_control_core { uint64_t storage[33176 / sizeof(uint64_t)]; };
#endif

typedef struct {
    uint64_t lease_expires_us;
    uint32_t service_generation;
    uint32_t prime_generation;
    uint32_t water_generation;
    bool session_active;
    bool prime_active;
    bool prime_held;
} coffee_control_authority_t;

typedef struct {
    uint8_t enabled;
    uint32_t adopted_generation;
    uint32_t malformed;
    uint32_t hold_expired;
    uint32_t matches;
    uint32_t edits;
    uint32_t drops;
    uint64_t expiry_service_delay_us;
    bool injection_pending;
    uint8_t injection_state;
    uint32_t injection_request_id;
    uint64_t injection_deadline_us;
} coffee_uart_control_direction_status_t;

typedef struct {
    bool active;
    bool expired;
    uint32_t run_generation;
    uint32_t generation;
    uint32_t observation_lost;
    uint64_t lease_expires_us;
    uint64_t now_us;
    uint64_t lease_expiry_service_delay_us;
    coffee_uart_control_direction_status_t directions[COFFEE_TRANSPORT_PORTS];
} coffee_uart_control_status_t;

// These are caller-owned, fixed-size allocations shared with Rust.
#if defined(__cplusplus) || __STDC_VERSION__ >= 201112L
#ifdef __cplusplus
#define COFFEE_CONTROL_SIZE(t, n) static_assert(sizeof(t) == n, #t)
#else
#define COFFEE_CONTROL_SIZE(t, n) _Static_assert(sizeof(t) == n, #t)
#endif
COFFEE_CONTROL_SIZE(coffee_uart_control_status_t, 152);
COFFEE_CONTROL_SIZE(coffee_control_authority_t, 24);
COFFEE_CONTROL_SIZE(coffee_control_plan_t, 5540);
COFFEE_CONTROL_SIZE(coffee_control_service_request_t, 896);
COFFEE_CONTROL_SIZE(coffee_control_request_ledger_t, 1096);
COFFEE_CONTROL_SIZE(coffee_control_event_t, 432);
COFFEE_CONTROL_SIZE(coffee_control_poll_t, 1544);
#undef COFFEE_CONTROL_SIZE
#endif

#ifdef __cplusplus
extern "C" {
#endif

extern const size_t coffee_control_core_bytes;
coffee_control_authority_t coffee_control_authority(const coffee_control_core_t *core);
uint8_t coffee_control_owner_mask(const coffee_control_core_t *core, uint32_t owner);
bool coffee_control_session_matches(const coffee_control_core_t *core, const char *id);
bool coffee_control_active_session(const coffee_control_core_t *core,
    char out[COFFEE_CONTROL_SESSION_ID_BYTES]);
void coffee_control_revoke_runtime(coffee_control_core_t *core, const char *id);
#ifndef ESP_PLATFORM
bool coffee_control_detach(coffee_control_core_t *core, coffee_control_request_ledger_t *ledger);
#endif
void coffee_control_sync_receipt(const coffee_control_core_t *core,
    coffee_control_request_ledger_t *ledger, unsigned direction);
void coffee_control_snapshot(const coffee_control_core_t *core,
    uint64_t now_us, coffee_uart_control_status_t *out);
bool coffee_control_auto_stop_valid(const coffee_control_core_t *core,
    const coffee_control_service_request_t *request, uint8_t offset, uint8_t mask);
void coffee_control_core_init(coffee_control_core_t *core);
#ifndef ESP_PLATFORM
coffee_control_result_t coffee_control_open(
    coffee_control_core_t *core, const char *session_id,
    const char *runtime_id, const char *profile_revision,
    uint32_t run_generation, uint64_t now_us, uint32_t lease_ms);
coffee_control_result_t coffee_control_open_with_role(
    coffee_control_core_t *core, const char *session_id,
    const char *runtime_id, const char *profile_revision,
    uint32_t run_generation, uint64_t now_us, uint32_t lease_ms,
    bool service_session);
#endif
bool coffee_control_admit(
    coffee_control_core_t *core, coffee_control_request_ledger_t *ledger,
    const char session_id[COFFEE_CONTROL_SESSION_ID_BYTES],
    const char runtime_id[COFFEE_CONTROL_RUNTIME_ID_BYTES],
    const char profile_revision[COFFEE_CONTROL_PROFILE_REVISION_BYTES],
    uint32_t run_generation, uint64_t now_us, uint32_t lease_ms,
    bool service_session, bool *wake);
coffee_control_result_t coffee_control_startup_prime_claim(
    coffee_control_core_t *core, uint64_t now_us, uint32_t setup_timeout_us,
    uint32_t *generation_out);
coffee_control_result_t coffee_control_startup_prime_start(
    coffee_control_core_t *core, uint32_t generation, uint64_t now_us,
    uint32_t on_us);
bool coffee_control_startup_prime_current(
    const coffee_control_core_t *core, uint32_t generation,
    uint64_t now_us);
bool coffee_control_startup_prime_release(
    coffee_control_core_t *core, uint32_t generation, uint64_t now_us,
    bool queue_safe_off);
void coffee_control_startup_prime_preempt(
    coffee_control_core_t *core);
bool coffee_control_startup_prime_generated_command_allowed(
    coffee_control_core_t *core, coffee_direction_t direction,
    uint64_t now_us);
coffee_control_result_t coffee_control_close(coffee_control_core_t *core,
                                               const char *session_id);
coffee_control_result_t coffee_control_publish(
    coffee_control_core_t *core, const char *session_id,
    const coffee_control_plan_t *plan, uint32_t expected_generation,
    uint64_t now_us, uint32_t *generation_out);
coffee_control_result_t coffee_control_service_claim(
    coffee_control_core_t *core, const char *session_id, uint32_t owner_id,
    const bool enabled[COFFEE_TRANSPORT_PORTS],
    const coffee_control_descriptor_t descriptors[COFFEE_TRANSPORT_PORTS],
    const uint8_t masks[COFFEE_TRANSPORT_PORTS][COFFEE_CONTROL_MAX_FRAME_BYTES],
    uint64_t now_us, uint32_t lease_ms);
coffee_control_result_t coffee_control_service_program(
    coffee_control_core_t *core, const char *session_id, uint32_t owner_id,
    coffee_direction_t direction, uint32_t after_frames, bool repeat,
    bool hold, uint8_t step_count,
    const coffee_control_program_step_t *steps, uint64_t now_us);
/* Select the on_value for an elapsed-time window at each candidate start. */
coffee_control_result_t coffee_control_service_program_window(
    coffee_control_core_t *core, const char *session_id, uint32_t owner_id,
    coffee_direction_t direction, uint64_t origin_us, uint32_t period_us,
    uint32_t on_us, uint8_t value_offset, uint8_t on_value,
    uint64_t now_us);
coffee_control_result_t coffee_control_service_cancel(
    coffee_control_core_t *core, const char *session_id, uint32_t owner_id,
    uint64_t now_us);
coffee_control_result_t coffee_control_service_renew(
    coffee_control_core_t *core, const char *session_id, uint32_t owner_id,
    uint64_t now_us, uint32_t lease_ms, uint64_t *expires_us_out);
coffee_control_result_t coffee_control_service_release(
    coffee_control_core_t *core, const char *session_id, uint32_t owner_id,
    uint64_t now_us);
coffee_control_result_t coffee_control_service_cleaning_handoff(
    coffee_control_core_t *core, const char *session_id,
    const coffee_control_descriptor_t *gicar_descriptor, uint64_t now_us);
coffee_control_result_t coffee_control_renew(
    coffee_control_core_t *core, const char *session_id,
    uint64_t now_us, uint32_t lease_ms, uint64_t *expires_us_out);
coffee_control_result_t coffee_control_inject(
    coffee_control_core_t *core, const char *session_id,
    coffee_direction_t direction, const uint8_t *frame, size_t length,
    uint32_t request_id, uint64_t now_us, uint32_t deadline_ms);
#ifndef ESP_PLATFORM
bool coffee_control_take_injection(coffee_control_core_t *core,
                                   coffee_direction_t direction,
                                   uint32_t boundary_frame_id,
                                   uint64_t now_us,
                                   coffee_control_event_t *event);
void coffee_control_finish_injection(coffee_control_core_t *core,
                                     coffee_direction_t direction,
                                     uint32_t request_id, size_t enqueued,
                                     bool complete, bool cancelled);
#endif
bool coffee_control_validate_descriptor(
    const coffee_control_descriptor_t *descriptor);
#ifndef ESP_PLATFORM
bool coffee_control_validate_frame(
    const coffee_control_descriptor_t *descriptor,
    const uint8_t *frame, size_t length);
#endif
bool coffee_control_decode_plan(const uint8_t *bytes, size_t length,
                                coffee_control_plan_t *plan);
bool coffee_control_decode_service_request(
    const uint8_t *bytes, size_t length,
    coffee_control_service_request_t *request);
coffee_control_result_t coffee_control_apply_service_request(
    coffee_control_core_t *core, const char *session_id,
    const coffee_control_service_request_t *request, uint64_t now_us,
    uint64_t *expires_us_out);
// Publish under the control lock. Rust takes the state lock only to
// commit the derived routes. Readers already hold the state lock.
#ifdef ESP_PLATFORM
void coffee_control_publish_routes(const coffee_control_core_t *core);
void coffee_uart_lock_state(bool enter);
#else
void coffee_control_publish_routes(const coffee_control_core_t *core, void (*lock)(bool));
#endif
uint8_t coffee_control_owned_mask(void);
#ifndef ESP_PLATFORM
bool coffee_control_direction_enabled(const coffee_control_core_t *core,
                                      coffee_direction_t direction);
#endif
bool coffee_control_steam_water_mode_update(coffee_control_core_t *core,
    bool active, uint64_t now_us);
coffee_control_result_t coffee_control_preinfusion_update(
    coffee_control_core_t *core, const char *shot_id, uint32_t generation,
    uint32_t path_owner_id, bool active, bool pump_enabled, uint64_t now_us);
coffee_control_result_t coffee_control_preinfusion_stop_request(
    coffee_control_core_t *core, const char *shot_id, uint32_t generation,
    uint64_t now_us);
#ifndef ESP_PLATFORM
bool coffee_control_service_direction(coffee_control_core_t *core,
                                      coffee_direction_t direction,
                                      uint64_t now_us,
                                      coffee_control_event_t *event);
bool coffee_control_feed_byte(coffee_control_core_t *core,
                              coffee_direction_t direction, uint8_t byte,
                              uint64_t now_us, coffee_control_event_t *event,
                              bool *input_consumed);
#endif
bool coffee_control_authorize_event(coffee_control_core_t *core,
                                    coffee_control_event_t *event,
                                    uint64_t now_us);
void coffee_control_complete_event(coffee_control_core_t *core,
                                   const coffee_control_event_t *event);
coffee_control_result_t coffee_control_poll(
    coffee_control_core_t *core, uint8_t limit, coffee_control_poll_t *poll);
uint32_t coffee_control_generation(const coffee_control_core_t *core);
#ifndef ESP_PLATFORM
bool coffee_control_request_ledger_reset(
    coffee_control_request_ledger_t *ledger, const char *session_id);
#endif
coffee_control_request_result_t coffee_control_request_begin(
    coffee_control_request_ledger_t *ledger, const char *session_id,
    uint8_t operation, uint32_t request_id, const uint8_t fingerprint[32],
    coffee_control_request_receipt_t **receipt_out);
coffee_control_request_receipt_t *coffee_control_request_find(
    coffee_control_request_ledger_t *ledger, const char *session_id,
    uint32_t request_id);

#ifdef __cplusplus
}
#endif

#endif
