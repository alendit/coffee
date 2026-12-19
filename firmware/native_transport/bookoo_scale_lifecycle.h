#ifndef COFFEE_BOOKOO_SCALE_LIFECYCLE_H
#define COFFEE_BOOKOO_SCALE_LIFECYCLE_H

#include <stdbool.h>
#include <stddef.h>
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
    coffee_scale_owner_state_t state;
    coffee_scale_owner_stage_t stage;
    int error_code;
    bool start_requested;
    uint8_t reconnect_attempts;
} coffee_scale_lifecycle_t;

typedef struct {
    coffee_scale_lifecycle_t status;
    uint64_t startup_us;
    uint64_t stage_us;
    coffee_scale_owner_stage_t runtime_stage;
    int32_t runtime_error;
} coffee_scale_lifecycle_snapshot_t;

// The owner lock must be held during each _locked call. Snapshots are
// detached and may be formatted after releasing the lock.
#ifdef __cplusplus
extern "C" {
#endif
uint64_t coffee_scale_startup_timeout_us(void);
#ifndef __XTENSA__
bool coffee_scale_lifecycle_begin_attempt_locked(uint32_t generation);
#endif
bool coffee_scale_lifecycle_pending_locked(uint32_t generation);
// Detached view. Read and consume while holding the BLE owner lock.
typedef struct {
    uint32_t generation, sequence;
    uint16_t handle, command;
    bool connected, disconnecting, terminating, ready;
} coffee_scale_link_view_t;
coffee_scale_link_view_t coffee_scale_link_locked(void);
typedef struct {
    uint32_t callbacks, matches, rejections, copies_failed, handoffs_failed, ingress;
    uint16_t connection, attribute, length, ingress_connection, ingress_attribute;
    uint8_t reason;
} coffee_scale_notifications_t;
void coffee_scale_ingress_locked(uint16_t connection, uint16_t attribute);
bool coffee_scale_notify_locked(uint32_t generation, uint16_t connection,
    uint16_t attribute, size_t length, bool present);
void coffee_scale_notify_failed_locked(bool copied);
void coffee_scale_notifications_locked(coffee_scale_notifications_t *out);
#ifndef __XTENSA__
bool coffee_scale_finish_connection_locked(uint16_t handle, uint32_t generation, bool success);
#endif
bool coffee_scale_record_mtu_locked(uint16_t handle, uint32_t generation,
    uint16_t channel, uint16_t att, uint16_t mtu, uint64_t received);
#ifndef __XTENSA__
uint16_t coffee_scale_peer_mtu_locked(uint16_t handle, uint32_t generation,
    uint16_t att, uint64_t *observed);
#endif
bool coffee_scale_fence_locked(uint16_t handle, uint32_t generation);
#ifndef __XTENSA__
bool coffee_scale_disconnected_locked(uint16_t handle, uint32_t generation, int32_t status);
#endif
enum {
    SCALE_RECOVERY_IGNORE, SCALE_RECOVERY_RESET, SCALE_RECOVERY_WAIT,
    SCALE_RECOVERY_TERMINATE, SCALE_RECOVERY_RETRY,
};
#ifndef __XTENSA__
uint8_t coffee_scale_recover_locked(int32_t error, uint64_t now, bool retry);
#endif
void coffee_scale_missed_locked(bool advertisement, uint64_t received_us);
void coffee_scale_drops_locked(uint32_t *callbacks, uint32_t *advertisements);
#ifndef __XTENSA__
void coffee_scale_detach_losses_locked(uint32_t *cursor, uint64_t *first, uint64_t *last);
#endif
void coffee_scale_lifecycle_snapshot_locked(coffee_scale_lifecycle_snapshot_t *out);
coffee_scale_owner_state_t coffee_scale_lifecycle_state_locked(void);
bool coffee_scale_lifecycle_request_start_locked(uint64_t now);
void coffee_scale_lifecycle_start_error_locked(int32_t error, uint64_t now);
uint64_t coffee_scale_lifecycle_remaining_locked(uint64_t now);
#ifndef __XTENSA__
bool coffee_scale_lifecycle_on_sync_locked(uint64_t now);
void coffee_scale_lifecycle_discovery_locked(uint32_t stage, uint64_t now);
#endif
bool coffee_scale_lifecycle_expire_startup_locked(uint64_t now, int32_t error);
#ifndef __XTENSA__
void coffee_scale_lifecycle_fail_locked(uint32_t stage, int32_t error);
#endif
#ifndef __XTENSA__
bool coffee_scale_lifecycle_transition_locked(uint32_t next, uint32_t stage, uint64_t now);
#endif
#ifndef __XTENSA__
uint64_t coffee_scale_lifecycle_retry_deadline_locked(void);
#endif
#ifndef __XTENSA__
bool coffee_scale_lifecycle_take_retry_locked(uint64_t now);
#endif
#ifndef ESP_PLATFORM
bool coffee_scale_lifecycle_take_connection_attempt_locked(uint32_t generation, bool success);
bool coffee_scale_lifecycle_reconnect_locked(int32_t error, uint64_t now);
uint64_t coffee_scale_lifecycle_schedule_reconnect_retry_us_locked(uint64_t now);
void coffee_scale_lifecycle_cancel_retry_locked(void);
bool coffee_scale_lifecycle_begin_activation_locked(uint64_t now);
bool coffee_scale_lifecycle_host_allowed_locked(void);
bool coffee_scale_lifecycle_nimble_init_result_locked(int32_t result, uint64_t now);
bool coffee_scale_lifecycle_host_task_result_locked(int32_t result, uint64_t now);
void coffee_scale_lifecycle_reset_host(void);
bool coffee_scale_lifecycle_transition(coffee_scale_lifecycle_t *view,
                                       coffee_scale_owner_state_t next,
                                       coffee_scale_owner_stage_t stage);
#endif
#ifdef __cplusplus
}
#endif

#endif
