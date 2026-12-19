#ifndef COFFEE_BOOKOO_SCALE_LINK_DIAG_H
#define COFFEE_BOOKOO_SCALE_LINK_DIAG_H

#include <stdbool.h>
#include <stdint.h>

#define COFFEE_SCALE_LINK_DIAG_CAPACITY 16U
#define COFFEE_SCALE_LINK_DIAG_BYTES_MAX 832U

typedef enum {
    COFFEE_SCALE_LINK_DIAG_CONNECT = 1,
    COFFEE_SCALE_LINK_DIAG_CONN_UPDATE_REQUEST,
    COFFEE_SCALE_LINK_DIAG_L2CAP_UPDATE_REQUEST,
    COFFEE_SCALE_LINK_DIAG_CONN_UPDATE,
    COFFEE_SCALE_LINK_DIAG_ENCRYPTION_CHANGE,
    COFFEE_SCALE_LINK_DIAG_TERMINATE_ATTEMPT,
    COFFEE_SCALE_LINK_DIAG_TERMINATE_FAILURE,
    COFFEE_SCALE_LINK_DIAG_DISCONNECT,
} coffee_scale_link_diag_kind_t;

typedef enum {
    COFFEE_SCALE_LINK_DIAG_ORIGIN_NONE = 0,
    COFFEE_SCALE_LINK_DIAG_ORIGIN_RECONNECT_ERROR,
    COFFEE_SCALE_LINK_DIAG_ORIGIN_MANUAL_SCAN,
    COFFEE_SCALE_LINK_DIAG_ORIGIN_SELECT,
} coffee_scale_link_diag_origin_t;

enum {
    COFFEE_SCALE_LINK_DIAG_ACTUAL_VALID = 1U << 0,
    COFFEE_SCALE_LINK_DIAG_PEER_PARAMS_VALID = 1U << 1,
    COFFEE_SCALE_LINK_DIAG_SELF_PARAMS_VALID = 1U << 2,
    COFFEE_SCALE_LINK_DIAG_TERMINATION_MATCHED = 1U << 3,
};

enum {
    COFFEE_SCALE_LINK_DIAG_SECURITY_ENCRYPTED = 1U << 0,
    COFFEE_SCALE_LINK_DIAG_SECURITY_AUTHENTICATED = 1U << 1,
    COFFEE_SCALE_LINK_DIAG_SECURITY_BONDED = 1U << 2,
    COFFEE_SCALE_LINK_DIAG_SECURITY_AUTHORIZED = 1U << 3,
};

typedef struct {
    uint16_t interval;
    uint16_t latency;
    uint16_t supervision_timeout;
    uint8_t role;
    uint8_t security_flags;
    uint8_t security_key_size;
    uint8_t reserved;
} coffee_scale_link_diag_actual_t;

typedef struct {
    uint16_t interval_min;
    uint16_t interval_max;
    uint16_t latency;
    uint16_t supervision_timeout;
} coffee_scale_link_diag_params_t;

typedef struct {
    uint64_t time_us;
    uint32_t sequence;
    uint32_t generation;
    int32_t status;
    uint32_t cause_sequence;
    uint16_t connection_handle;
    uint8_t kind;
    uint8_t origin;
    uint8_t requested_reason;
    uint8_t correlated_origin;
    uint8_t correlated_reason;
    uint8_t flags;
    union {
        coffee_scale_link_diag_actual_t actual;
        struct {
            coffee_scale_link_diag_params_t peer;
            coffee_scale_link_diag_params_t self;
        } update_request;
        uint8_t raw[16];
    } data;
} coffee_scale_link_diag_event_t;

typedef struct {
    uint32_t overwritten;
    uint32_t next_sequence;
    uint32_t pending_sequence;
    uint32_t pending_generation;
    uint16_t pending_connection_handle;
    uint8_t count;
    uint8_t pending_origin;
    uint8_t pending_reason;
    bool pending_active;
} coffee_scale_link_diag_status_t;

typedef struct {
    coffee_scale_link_diag_event_t events[COFFEE_SCALE_LINK_DIAG_CAPACITY];
    coffee_scale_link_diag_status_t status;
} coffee_scale_link_diag_snapshot_t;

_Static_assert(sizeof(coffee_scale_link_diag_event_t) == 48U,
               "link diagnostic event must stay within 48 bytes");
_Static_assert(sizeof(coffee_scale_link_diag_status_t) == 24U &&
               sizeof(coffee_scale_link_diag_snapshot_t) == 792U &&
               sizeof(coffee_scale_link_diag_snapshot_t) <= COFFEE_SCALE_LINK_DIAG_BYTES_MAX,
               "link diagnostic snapshot ABI");

/* These helpers do not allocate or lock. The owner serializes state access
 * with owner_mux; snapshot sorting is performed after the detached copy. */
void coffee_scale_link_diag_init(void);
bool coffee_scale_link_diag_current_locked(uint16_t handle, uint32_t generation, bool pending);
void coffee_scale_link_diag_status(coffee_scale_link_diag_status_t *out);
uint32_t coffee_scale_link_diag_record(const coffee_scale_link_diag_event_t *event);
void coffee_scale_link_diag_record_termination(
    uint64_t time_us,
    uint16_t connection_handle, uint32_t generation, uint8_t origin,
    uint8_t requested_reason, int32_t result);
#ifndef __XTENSA__
void coffee_scale_link_diag_record_disconnect(
    uint64_t time_us,
    uint16_t connection_handle, uint32_t generation, int32_t reason);
void coffee_scale_link_diag_record_termination_failure(
    uint64_t time_us,
    uint16_t connection_handle, uint32_t generation, int32_t status);
#endif
void coffee_scale_link_diag_snapshot(
    coffee_scale_link_diag_snapshot_t *snapshot);
void coffee_scale_link_diag_sort_snapshot(
    coffee_scale_link_diag_snapshot_t *snapshot);
const char *coffee_scale_link_diag_kind_name(uint8_t kind);
const char *coffee_scale_link_diag_origin_name(uint8_t origin);

#endif
