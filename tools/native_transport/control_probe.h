// Host-only semantic view shared by the upstream witness and the Rust owner.
// No private references, frame buffers or pointers to live state.
#pragma once
#include "control_core.h"

typedef struct {
    uint64_t lease_expires_us, owner_expiry[8], window_origin;
    uint32_t session_active;
    uint32_t expired;
    uint32_t service_session;
    uint32_t service_mode;
    uint32_t service_generation;
    uint32_t malformed;
    uint32_t hold_expired;
    uint32_t buffered;
    uint32_t validated;
    uint32_t pending_count;
    uint32_t pending_valid;
    uint32_t injection_pending;
    uint32_t injection_state;
    uint32_t enqueued;
    uint32_t injection_error;
    uint32_t observation_lost;
    uint32_t observation_count;
    uint32_t frame_sequence;
    uint32_t consumed_id_count;
    uint32_t last_rule;
    uint32_t rule_id;
    uint32_t applied_count;
    uint32_t prime_active;
    uint32_t prime_programmed;
    uint32_t off_pending;
    uint32_t forwarded;
    uint32_t last_path;
    uint32_t water_active;
    uint32_t preinfusion_active;
    uint32_t pump_enabled;
    uint32_t stop_pending;
    uint32_t path_seen;
    uint32_t preinfusion_generation;
    uint32_t incoming_buffered;
    uint32_t incoming_malformed;
    uint32_t incoming_validated;
    uint32_t faults;
    uint32_t incoming_expired;
} control_probe_t;

#ifdef __cplusplus
extern "C" {
#endif
control_probe_t coffee_control_inspect(const coffee_control_core_t *);
control_probe_t upstream_control_inspect(const coffee_control_core_t *);
#ifdef __cplusplus
}
#endif
