#ifndef COFFEE_BOOKOO_SCALE_LIFECYCLE_H
#define COFFEE_BOOKOO_SCALE_LIFECYCLE_H

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    COFFEE_SCALE_DISABLED = 0,
    COFFEE_SCALE_QUEUED,
    COFFEE_SCALE_STARTING,
    COFFEE_SCALE_HOST_SYNC,
    COFFEE_SCALE_SCANNING,
    COFFEE_SCALE_SELECTABLE,
    COFFEE_SCALE_CONNECTING,
    COFFEE_SCALE_DISCOVERING,
    COFFEE_SCALE_SUBSCRIBING,
    COFFEE_SCALE_READY,
    COFFEE_SCALE_RECONNECTING,
    COFFEE_SCALE_FAILED,
} coffee_scale_owner_state_t;

typedef enum {
    COFFEE_SCALE_STAGE_NONE = 0,
    COFFEE_SCALE_STAGE_MANAGER_TASK,
    COFFEE_SCALE_STAGE_NIMBLE_INIT,
    COFFEE_SCALE_STAGE_HOST_TASK,
    COFFEE_SCALE_STAGE_HOST_SYNC,
    COFFEE_SCALE_STAGE_SCAN,
    COFFEE_SCALE_STAGE_CONNECT,
    COFFEE_SCALE_STAGE_MTU_EXCHANGE,
    COFFEE_SCALE_STAGE_SERVICE_DISCOVERY,
    COFFEE_SCALE_STAGE_CHARACTERISTIC_DISCOVERY,
    COFFEE_SCALE_STAGE_CCCD_DISCOVERY,
    COFFEE_SCALE_STAGE_SUBSCRIBE,
    COFFEE_SCALE_STAGE_NOTIFY,
    COFFEE_SCALE_STAGE_TARE_WRITE,
    COFFEE_SCALE_STAGE_CONNECT_CALL,
    COFFEE_SCALE_STAGE_CONNECT_EVENT,
} coffee_scale_owner_stage_t;

typedef enum {
    COFFEE_SCALE_TARE_NONE = 0,
    COFFEE_SCALE_TARE_QUEUED,
    COFFEE_SCALE_TARE_SUBMITTED,
    COFFEE_SCALE_TARE_TRANSPORT_COMPLETE,
    COFFEE_SCALE_TARE_VERIFIED,
    COFFEE_SCALE_TARE_UNKNOWN,
} coffee_scale_tare_state_t;

typedef struct {
    void *context;
    int (*nimble_init)(void *context);
    int (*host_task_start)(void *context);
} coffee_scale_start_ops_t;

typedef struct {
    coffee_scale_owner_state_t state;
    coffee_scale_owner_stage_t stage;
    int error_code;
    bool start_requested;
    uint8_t reconnect_attempts;
} coffee_scale_lifecycle_t;

#define COFFEE_SCALE_RECONNECT_BACKOFF_FIRST_MS 500U
#define COFFEE_SCALE_RECONNECT_BACKOFF_SECOND_MS 1500U
#define COFFEE_SCALE_RECONNECT_BACKOFF_MAX_MS 30000U

void coffee_scale_lifecycle_init(coffee_scale_lifecycle_t *lifecycle);
bool coffee_scale_lifecycle_take_connection_attempt(
    uint32_t *pending_generation, uint32_t event_generation);
bool coffee_scale_lifecycle_request_start(coffee_scale_lifecycle_t *lifecycle);
bool coffee_scale_lifecycle_begin_activation(
    coffee_scale_lifecycle_t *lifecycle);
bool coffee_scale_lifecycle_nimble_init_result(
    coffee_scale_lifecycle_t *lifecycle, int result);
bool coffee_scale_lifecycle_host_task_result(
    coffee_scale_lifecycle_t *lifecycle, int result);
bool coffee_scale_lifecycle_activate(coffee_scale_lifecycle_t *lifecycle,
                                     const coffee_scale_start_ops_t *ops);
bool coffee_scale_lifecycle_on_sync(coffee_scale_lifecycle_t *lifecycle);
bool coffee_scale_lifecycle_expire_startup(
    coffee_scale_lifecycle_t *lifecycle, int timeout_error);
bool coffee_scale_lifecycle_transition(coffee_scale_lifecycle_t *lifecycle,
                                       coffee_scale_owner_state_t next,
                                       coffee_scale_owner_stage_t stage);
void coffee_scale_lifecycle_fail(coffee_scale_lifecycle_t *lifecycle,
                                 coffee_scale_owner_stage_t stage,
                                 int error_code);
bool coffee_scale_lifecycle_reconnect_failed(
    coffee_scale_lifecycle_t *lifecycle);
uint32_t coffee_scale_lifecycle_reconnect_delay_ms(
    const coffee_scale_lifecycle_t *lifecycle);
uint64_t coffee_scale_lifecycle_schedule_reconnect_retry_us(
    coffee_scale_lifecycle_t *lifecycle, uint64_t now_us);
bool coffee_scale_tare_request_allowed(coffee_scale_tare_state_t state,
                                       uint32_t request_id,
                                       uint32_t acknowledge_id);
bool coffee_scale_tare_verify_candidate(
    coffee_scale_tare_state_t state, uint32_t sample_generation,
    uint32_t sample_sequence, uint64_t sample_received_us,
    int32_t sample_weight_cg, uint32_t tare_generation,
    uint32_t tare_sequence_at_transport, uint64_t tare_transport_us);
bool coffee_scale_tare_disposition_unknown_on_disconnect(
    coffee_scale_tare_state_t state);

#endif
