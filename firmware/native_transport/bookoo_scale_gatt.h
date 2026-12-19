#ifndef COFFEE_BOOKOO_SCALE_GATT_H
#define COFFEE_BOOKOO_SCALE_GATT_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    void *context;
    int (*exchange_mtu)(void *context, uint16_t connection,
                        uint32_t connection_generation);
    int (*discover_service)(void *context, uint16_t connection,
                            uint32_t connection_generation);
    int (*discover_characteristics)(void *context, uint16_t connection,
                                    uint32_t connection_generation,
                                   uint16_t start, uint16_t end);
    int (*discover_descriptors)(void *context, uint16_t connection,
                                uint32_t connection_generation,
                                uint16_t start, uint16_t end,
                                uint32_t request_id);
    int (*write_cccd)(void *context, uint16_t connection,
                      uint32_t connection_generation, uint16_t descriptor,
                      uint32_t request_id);
    int32_t invalid_state;
#ifndef __XTENSA__
    // Standalone protocol replays have no live lifecycle.
    uint64_t (*clock_us)(void);
#endif
} coffee_scale_gatt_ops_t;

#ifndef ESP_PLATFORM
/* A GAP MTU event is positive evidence that NimBLE completed the ATT MTU
 * exchange. Keep its connection identity with the value so an early event
 * cannot authorize setup on a later connection that reuses the handle. */
typedef struct {
    bool valid;
    uint16_t connection;
    uint16_t cid;
    uint16_t mtu;
    uint32_t generation;
    uint64_t observed_us;
} coffee_scale_gatt_mtu_evidence_t;
#endif

typedef enum {
    COFFEE_SCALE_GATT_IDLE = 0,
    COFFEE_SCALE_GATT_SERVICE,
    COFFEE_SCALE_GATT_CHARACTERISTICS,
    COFFEE_SCALE_GATT_DESCRIPTORS,
    COFFEE_SCALE_GATT_SUBSCRIBING,
    COFFEE_SCALE_GATT_READY,
    COFFEE_SCALE_GATT_FAILED,
} coffee_scale_gatt_phase_t;

typedef enum {
    COFFEE_SCALE_GATT_SETUP_IDLE = 0,
    COFFEE_SCALE_GATT_SETUP_MTU_PENDING,
    COFFEE_SCALE_GATT_SETUP_MTU_PEER_PENDING,
    COFFEE_SCALE_GATT_SETUP_DISCOVERY_READY,
    COFFEE_SCALE_GATT_SETUP_DISCOVERY_STARTED,
    COFFEE_SCALE_GATT_SETUP_FAILED,
} coffee_scale_gatt_setup_phase_t;

typedef enum {
    COFFEE_SCALE_GATT_SETUP_RESULT_STALE = 0,
    COFFEE_SCALE_GATT_SETUP_RESULT_DISCOVERY_STARTED,
    COFFEE_SCALE_GATT_SETUP_RESULT_FAILED,
} coffee_scale_gatt_setup_result_t;

typedef enum {
    COFFEE_SCALE_DIAG_PROBE_NONE = 0,
    COFFEE_SCALE_DIAG_PROBE_MTU,
    COFFEE_SCALE_DIAG_PROBE_COMMAND_NOTIFICATIONS,
} coffee_scale_diag_probe_kind_t;

typedef enum {
    COFFEE_SCALE_DIAG_STATE_IDLE = 0,
    COFFEE_SCALE_DIAG_STATE_QUEUED,
    COFFEE_SCALE_DIAG_STATE_PENDING,
    COFFEE_SCALE_DIAG_STATE_COMPLETE,
    COFFEE_SCALE_DIAG_STATE_FAILED,
    COFFEE_SCALE_DIAG_STATE_UNKNOWN,
} coffee_scale_diag_probe_state_t;

/* One explicitly requested, single-attempt diagnostic operation. Unknown is
 * terminal until a caller explicitly admits a later request; it is never
 * retried or replayed by the GATT owner. */
typedef struct {
    coffee_scale_diag_probe_kind_t kind;
    coffee_scale_diag_probe_state_t state;
    uint32_t request_id;
    uint32_t generation;
    uint16_t connection;
    int32_t status;
    uint16_t value;
} coffee_scale_diag_probe_t;

typedef enum {
    COFFEE_SCALE_GATT_COMMAND_PROBE_IDLE = 0,
    COFFEE_SCALE_GATT_COMMAND_PROBE_DISCOVERING,
    COFFEE_SCALE_GATT_COMMAND_PROBE_SUBSCRIBING,
    COFFEE_SCALE_GATT_COMMAND_PROBE_COMPLETE,
    COFFEE_SCALE_GATT_COMMAND_PROBE_FAILED,
} coffee_scale_gatt_command_probe_phase_t;

typedef enum {
    COFFEE_SCALE_GATT_NOTIFY_ACCEPTED = 0,
    COFFEE_SCALE_GATT_NOTIFY_NOT_READY,
    COFFEE_SCALE_GATT_NOTIFY_WRONG_CONNECTION,
    COFFEE_SCALE_GATT_NOTIFY_WRONG_ATTRIBUTE,
    COFFEE_SCALE_GATT_NOTIFY_NO_MBUF,
} coffee_scale_gatt_notify_route_t;

#ifndef ESP_PLATFORM
coffee_scale_gatt_notify_route_t coffee_scale_notification_route(
    bool ready, uint16_t connection, uint16_t notify, uint16_t incoming,
    uint16_t attribute, bool has_mbuf);

/* Host ABI for independent tests of the discovery transitions. */
typedef struct {
    coffee_scale_gatt_phase_t phase;
    coffee_scale_gatt_setup_phase_t setup_phase;
    uint16_t connection;
    uint32_t connection_generation;
    uint64_t setup_deadline_us;
    uint16_t negotiated_mtu;
    int32_t setup_error;
    uint16_t service_start;
    uint16_t service_end;
    uint16_t notify_definition;
    uint16_t notify_value;
    uint16_t notify_end;
    uint16_t command_definition;
    uint16_t command_value;
    uint16_t command_end;
    uint16_t command_cccd;
    bool command_notify_supported;
    coffee_scale_gatt_command_probe_phase_t command_probe_phase;
    uint32_t command_probe_request_id;
    uint16_t cccd;
    uint16_t service_uuid;
    uint16_t notify_uuid;
    uint16_t command_uuid;
    uint16_t cccd_uuid;
} coffee_scale_gatt_t;

void coffee_scale_gatt_init(coffee_scale_gatt_t *gatt,
                            uint16_t service_uuid, uint16_t notify_uuid,
                            uint16_t command_uuid, uint16_t cccd_uuid);
void coffee_scale_gatt_mtu_evidence_reset(
    coffee_scale_gatt_mtu_evidence_t *evidence);
bool coffee_scale_gatt_mtu_evidence_record(
    coffee_scale_gatt_mtu_evidence_t *evidence, uint16_t connection,
    uint32_t generation, uint32_t current_generation, uint16_t cid,
    uint16_t att_cid, int status, uint16_t mtu, uint16_t minimum_mtu,
    uint64_t observed_us);
bool coffee_scale_gatt_mtu_evidence_matches(
    const coffee_scale_gatt_mtu_evidence_t *evidence, uint16_t connection,
    uint32_t generation, uint16_t att_cid, uint16_t minimum_mtu);
int coffee_scale_gatt_setup_begin(coffee_scale_gatt_t *gatt,
                                  uint16_t connection,
                                  uint32_t connection_generation,
                                  uint64_t now_us, uint64_t timeout_us,
                                  const coffee_scale_gatt_ops_t *ops);
int coffee_scale_gatt_setup_begin_wait_peer_mtu(
    coffee_scale_gatt_t *gatt, uint16_t connection,
    uint32_t connection_generation, uint64_t now_us, uint64_t timeout_us,
    int already_error, const coffee_scale_gatt_ops_t *ops);
int coffee_scale_gatt_setup_begin_peer_mtu(
    coffee_scale_gatt_t *gatt, uint16_t connection,
    uint32_t connection_generation, uint64_t now_us, uint64_t timeout_us,
    const coffee_scale_gatt_mtu_evidence_t *evidence, uint16_t att_cid,
    uint16_t minimum_mtu, int invalid_mtu_error, int timeout_error,
    const coffee_scale_gatt_ops_t *ops);
coffee_scale_gatt_setup_result_t coffee_scale_gatt_setup_peer_mtu_result(
    coffee_scale_gatt_t *gatt, uint16_t connection,
    uint32_t connection_generation, const coffee_scale_gatt_mtu_evidence_t *evidence,
    uint16_t att_cid, uint16_t minimum_mtu, int invalid_mtu_error,
    int timeout_error, const coffee_scale_gatt_ops_t *ops);
coffee_scale_gatt_setup_result_t coffee_scale_gatt_setup_mtu_result(
    coffee_scale_gatt_t *gatt, uint16_t connection,
    uint32_t connection_generation, uint64_t completed_us, int status,
    uint16_t mtu, uint16_t minimum_mtu, int invalid_mtu_error,
    int timeout_error,
    const coffee_scale_gatt_ops_t *ops);
bool coffee_scale_gatt_setup_expire(coffee_scale_gatt_t *gatt,
                                    uint64_t now_us, int timeout_error);
int coffee_scale_gatt_service_event(coffee_scale_gatt_t *gatt, int status,
                                    int done_status, uint16_t uuid,
                                    uint16_t start, uint16_t end,
                                    const coffee_scale_gatt_ops_t *ops);
int coffee_scale_gatt_characteristic_event(
    coffee_scale_gatt_t *gatt, int status, int done_status, uint16_t uuid,
    uint16_t definition, uint16_t value, uint16_t properties,
    uint16_t notify_property, uint16_t write_property,
    const coffee_scale_gatt_ops_t *ops);
int coffee_scale_gatt_descriptor_event(coffee_scale_gatt_t *gatt, int status,
                                       int done_status, uint16_t source_value,
                                       uint16_t uuid, uint16_t handle,
                                       const coffee_scale_gatt_ops_t *ops);
int coffee_scale_gatt_command_probe_begin(coffee_scale_gatt_t *gatt,
                                          uint32_t request_id,
                                          const coffee_scale_gatt_ops_t *ops);
int coffee_scale_gatt_command_probe_descriptor_event(
    coffee_scale_gatt_t *gatt, int status, int done_status,
    uint16_t source_value, uint16_t uuid, uint16_t handle,
    uint32_t request_id, const coffee_scale_gatt_ops_t *ops);
bool coffee_scale_gatt_command_probe_subscription_result(
    coffee_scale_gatt_t *gatt, uint32_t request_id, int status);
bool coffee_scale_gatt_subscription_result(coffee_scale_gatt_t *gatt,
                                           int status);
coffee_scale_gatt_notify_route_t coffee_scale_gatt_notification_route(
    const coffee_scale_gatt_t *gatt, uint16_t connection,
    uint16_t attribute, bool has_mbuf);
bool coffee_scale_gatt_notification_matches(const coffee_scale_gatt_t *gatt,
                                            uint16_t connection,
                                            uint16_t attribute);
#endif

typedef struct {
    int32_t status, copy_status;
    uint16_t length, connection, attribute;
    uint8_t value[2];
    bool started, seen;
} coffee_scale_readback_t;
uint32_t coffee_scale_readback_begin_locked(uint16_t connection, uint16_t descriptor);
void coffee_scale_readback_result_locked(uint32_t generation,
    const coffee_scale_readback_t *result, bool has_attribute, bool submission);
void coffee_scale_readback_snapshot_locked(coffee_scale_readback_t *out);

/* Hold owner_mux through request, nonblocking send and commit. */
#ifndef __XTENSA__
bool coffee_scale_probe_busy_locked(void);
#endif
bool coffee_scale_probe_request_locked(uint32_t kind, bool available, uint32_t *id);
void coffee_scale_probe_commit_locked(uint32_t kind, uint32_t id);
#ifndef __XTENSA__
bool coffee_scale_probe_start_locked(uint32_t kind, uint32_t id, bool available, int32_t error,
    uint16_t *connection, uint32_t *generation);
void coffee_scale_probe_reject_locked(uint32_t id, int32_t error);
#endif
void coffee_scale_probe_snapshot_locked(coffee_scale_diag_probe_t *out, uint16_t *mtu, uint16_t *cccd);
uint32_t coffee_scale_probe_generation_locked(uint32_t id, uint16_t connection);
#ifndef __XTENSA__
bool coffee_scale_probe_matches_locked(uint32_t kind, uint32_t id, uint16_t connection,
    uint32_t generation);
bool coffee_scale_probe_finish_locked(uint32_t id, uint16_t connection,
    uint32_t generation, int32_t status, uint16_t value);
void coffee_scale_probe_descriptor_locked(uint32_t id, uint16_t connection,
    uint32_t generation, uint16_t handle);
#endif

#endif
