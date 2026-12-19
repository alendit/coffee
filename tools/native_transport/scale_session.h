#pragma once
#include "bookoo_scale_lifecycle.h"
#include <assert.h>

// These single-threaded replays drive the same transitions as the manager.
// A harness cannot publish Ready by assigning to a detached status.
static inline coffee_scale_lifecycle_snapshot_t scale_view(void) {
    coffee_scale_lifecycle_snapshot_t view;
    coffee_scale_lifecycle_snapshot_locked(&view);
    return view;
}

static inline void scale_select(void) {
    if (coffee_scale_lifecycle_state_locked() == COFFEE_SCALE_DISABLED) {
        assert(coffee_scale_lifecycle_request_start_locked(1));
        assert(coffee_scale_lifecycle_begin_activation_locked(2));
        assert(coffee_scale_lifecycle_nimble_init_result_locked(0, 3));
        assert(coffee_scale_lifecycle_host_task_result_locked(0, 4));
    }
    if (coffee_scale_lifecycle_state_locked() == COFFEE_SCALE_HOST_SYNC)
        assert(coffee_scale_lifecycle_on_sync_locked(5));
    assert(coffee_scale_lifecycle_transition_locked(COFFEE_SCALE_CONNECTING,
        COFFEE_SCALE_STAGE_CONNECT, 6));
}

static inline void scale_complete(uint16_t handle, uint32_t generation) {
    assert(coffee_scale_finish_connection_locked(handle, generation, true));
    assert(coffee_scale_lifecycle_transition_locked(COFFEE_SCALE_DISCOVERING,
        COFFEE_SCALE_STAGE_MTU_EXCHANGE, 7));
    coffee_scale_lifecycle_discovery_locked(COFFEE_SCALE_STAGE_SERVICE_DISCOVERY, 8);
    assert(scale_view().stage_us == 8);
    assert(coffee_scale_lifecycle_transition_locked(COFFEE_SCALE_SUBSCRIBING,
        COFFEE_SCALE_STAGE_SUBSCRIBE, 9));
    assert(coffee_scale_lifecycle_transition_locked(COFFEE_SCALE_READY,
        COFFEE_SCALE_STAGE_NOTIFY, 10));
}

static inline void scale_connect_as(uint16_t handle, uint32_t generation) {
    scale_select();
    assert(coffee_scale_lifecycle_begin_attempt_locked(generation));
    scale_complete(handle, generation);
}

static inline void scale_connect(void) { scale_connect_as(7, 1); }
