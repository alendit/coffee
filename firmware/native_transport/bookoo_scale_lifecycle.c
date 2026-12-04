#include "bookoo_scale_lifecycle.h"

#include <string.h>

#define COFFEE_SCALE_RECONNECT_LIMIT 3U

void coffee_scale_lifecycle_init(coffee_scale_lifecycle_t *lifecycle) {
    if (lifecycle == NULL) return;
    memset(lifecycle, 0, sizeof(*lifecycle));
    lifecycle->state = COFFEE_SCALE_DISABLED;
}

bool coffee_scale_lifecycle_take_connection_attempt(
        uint32_t *pending_generation, uint32_t event_generation) {
    if (pending_generation == NULL || *pending_generation == 0 ||
        *pending_generation != event_generation) return false;
    *pending_generation = 0;
    return true;
}

bool coffee_scale_lifecycle_request_start(coffee_scale_lifecycle_t *lifecycle) {
    if (lifecycle == NULL || lifecycle->state != COFFEE_SCALE_DISABLED ||
        lifecycle->start_requested) return false;
    lifecycle->start_requested = true;
    lifecycle->state = COFFEE_SCALE_QUEUED;
    return true;
}

void coffee_scale_lifecycle_fail(coffee_scale_lifecycle_t *lifecycle,
                                 coffee_scale_owner_stage_t stage,
                                 int error_code) {
    if (lifecycle == NULL || lifecycle->state == COFFEE_SCALE_FAILED) return;
    lifecycle->state = COFFEE_SCALE_FAILED;
    lifecycle->stage = stage;
    lifecycle->error_code = error_code;
}

bool coffee_scale_lifecycle_begin_activation(
    coffee_scale_lifecycle_t *lifecycle) {
    if (lifecycle == NULL || !lifecycle->start_requested ||
        lifecycle->state != COFFEE_SCALE_QUEUED) return false;
    lifecycle->state = COFFEE_SCALE_STARTING;
    lifecycle->stage = COFFEE_SCALE_STAGE_NIMBLE_INIT;
    return true;
}

bool coffee_scale_lifecycle_nimble_init_result(
    coffee_scale_lifecycle_t *lifecycle, int result) {
    if (lifecycle == NULL || lifecycle->state != COFFEE_SCALE_STARTING ||
        lifecycle->stage != COFFEE_SCALE_STAGE_NIMBLE_INIT) return false;
    if (result != 0) {
        coffee_scale_lifecycle_fail(lifecycle, COFFEE_SCALE_STAGE_NIMBLE_INIT,
                                    result);
        return false;
    }
    lifecycle->stage = COFFEE_SCALE_STAGE_HOST_TASK;
    return true;
}

bool coffee_scale_lifecycle_host_task_result(
    coffee_scale_lifecycle_t *lifecycle, int result) {
    if (lifecycle == NULL || lifecycle->state != COFFEE_SCALE_STARTING ||
        lifecycle->stage != COFFEE_SCALE_STAGE_HOST_TASK) return false;
    if (result != 0) {
        /* nimble_port_init has already enabled global host/controller state.
         * This package intentionally has no uncertain teardown/retry path. */
        coffee_scale_lifecycle_fail(lifecycle, COFFEE_SCALE_STAGE_HOST_TASK,
                                    result);
        return false;
    }
    lifecycle->state = COFFEE_SCALE_HOST_SYNC;
    lifecycle->stage = COFFEE_SCALE_STAGE_HOST_SYNC;
    return true;
}

bool coffee_scale_lifecycle_activate(coffee_scale_lifecycle_t *lifecycle,
                                     const coffee_scale_start_ops_t *ops) {
    if (lifecycle == NULL || ops == NULL || ops->nimble_init == NULL ||
        ops->host_task_start == NULL ||
        !coffee_scale_lifecycle_begin_activation(lifecycle)) return false;
    int result = ops->nimble_init(ops->context);
    if (!coffee_scale_lifecycle_nimble_init_result(lifecycle, result)) {
        return false;
    }
    result = ops->host_task_start(ops->context);
    return coffee_scale_lifecycle_host_task_result(lifecycle, result);
}

bool coffee_scale_lifecycle_on_sync(coffee_scale_lifecycle_t *lifecycle) {
    if (lifecycle == NULL || lifecycle->state != COFFEE_SCALE_HOST_SYNC) {
        return false;
    }
    lifecycle->state = COFFEE_SCALE_SCANNING;
    lifecycle->stage = COFFEE_SCALE_STAGE_SCAN;
    return true;
}

bool coffee_scale_lifecycle_expire_startup(
    coffee_scale_lifecycle_t *lifecycle, int timeout_error) {
    if (lifecycle == NULL || (lifecycle->state != COFFEE_SCALE_QUEUED &&
        lifecycle->state != COFFEE_SCALE_STARTING &&
        lifecycle->state != COFFEE_SCALE_HOST_SYNC)) return false;
    coffee_scale_owner_stage_t stage = lifecycle->stage;
    if (stage == COFFEE_SCALE_STAGE_NONE) {
        stage = COFFEE_SCALE_STAGE_MANAGER_TASK;
    }
    coffee_scale_lifecycle_fail(lifecycle, stage, timeout_error);
    return lifecycle->state == COFFEE_SCALE_FAILED;
}

static bool allowed(coffee_scale_owner_state_t current,
                    coffee_scale_owner_state_t next) {
    switch (current) {
        case COFFEE_SCALE_SCANNING:
            return next == COFFEE_SCALE_SELECTABLE ||
                next == COFFEE_SCALE_CONNECTING ||
                next == COFFEE_SCALE_RECONNECTING ||
                next == COFFEE_SCALE_FAILED;
        case COFFEE_SCALE_SELECTABLE:
            return next == COFFEE_SCALE_SCANNING ||
                next == COFFEE_SCALE_CONNECTING || next == COFFEE_SCALE_FAILED;
        case COFFEE_SCALE_CONNECTING:
            return next == COFFEE_SCALE_DISCOVERING ||
                next == COFFEE_SCALE_RECONNECTING || next == COFFEE_SCALE_FAILED;
        case COFFEE_SCALE_DISCOVERING:
            return next == COFFEE_SCALE_SUBSCRIBING ||
                next == COFFEE_SCALE_RECONNECTING || next == COFFEE_SCALE_FAILED;
        case COFFEE_SCALE_SUBSCRIBING:
            return next == COFFEE_SCALE_READY ||
                next == COFFEE_SCALE_RECONNECTING || next == COFFEE_SCALE_FAILED;
        case COFFEE_SCALE_READY:
            return next == COFFEE_SCALE_CONNECTING ||
                next == COFFEE_SCALE_RECONNECTING;
        case COFFEE_SCALE_RECONNECTING:
            return next == COFFEE_SCALE_SCANNING ||
                next == COFFEE_SCALE_CONNECTING ||
                next == COFFEE_SCALE_SELECTABLE || next == COFFEE_SCALE_FAILED;
        default:
            return false;
    }
}

bool coffee_scale_lifecycle_transition(coffee_scale_lifecycle_t *lifecycle,
                                       coffee_scale_owner_state_t next,
                                       coffee_scale_owner_stage_t stage) {
    if (lifecycle == NULL || lifecycle->state == COFFEE_SCALE_FAILED) return false;
    if (!allowed(lifecycle->state, next)) {
        coffee_scale_lifecycle_fail(lifecycle, stage, -1);
        return false;
    }
    coffee_scale_owner_state_t previous = lifecycle->state;
    lifecycle->state = next;
    lifecycle->stage = stage;
    if ((next == COFFEE_SCALE_RECONNECTING &&
         previous == COFFEE_SCALE_READY) ||
        (next == COFFEE_SCALE_CONNECTING &&
         previous == COFFEE_SCALE_SELECTABLE) ||
        next == COFFEE_SCALE_READY) {
        lifecycle->reconnect_attempts = 0;
    }
    return true;
}

bool coffee_scale_lifecycle_reconnect_failed(
    coffee_scale_lifecycle_t *lifecycle) {
    if (lifecycle == NULL || lifecycle->state != COFFEE_SCALE_RECONNECTING) {
        return false;
    }
    if (lifecycle->reconnect_attempts < COFFEE_SCALE_RECONNECT_LIMIT) {
        lifecycle->reconnect_attempts++;
    }
    return true;
}

uint32_t coffee_scale_lifecycle_reconnect_delay_ms(
    const coffee_scale_lifecycle_t *lifecycle) {
    if (lifecycle == NULL || lifecycle->reconnect_attempts <= 1) {
        return COFFEE_SCALE_RECONNECT_BACKOFF_FIRST_MS;
    }
    if (lifecycle->reconnect_attempts == 2) {
        return COFFEE_SCALE_RECONNECT_BACKOFF_SECOND_MS;
    }
    return COFFEE_SCALE_RECONNECT_BACKOFF_MAX_MS;
}

uint64_t coffee_scale_lifecycle_schedule_reconnect_retry_us(
    coffee_scale_lifecycle_t *lifecycle, uint64_t now_us) {
    if (lifecycle == NULL || lifecycle->state != COFFEE_SCALE_RECONNECTING) {
        return 0;
    }
    (void)coffee_scale_lifecycle_reconnect_failed(lifecycle);
    return now_us + (uint64_t)coffee_scale_lifecycle_reconnect_delay_ms(lifecycle) *
        1000ULL;
}

bool coffee_scale_tare_request_allowed(coffee_scale_tare_state_t state,
                                       uint32_t request_id,
                                       uint32_t acknowledge_id) {
    if (state == COFFEE_SCALE_TARE_NONE) {
        return request_id == 0 && acknowledge_id == 0;
    }
    if (state == COFFEE_SCALE_TARE_QUEUED ||
        state == COFFEE_SCALE_TARE_SUBMITTED ||
        state == COFFEE_SCALE_TARE_TRANSPORT_COMPLETE) {
        return false;
    }
    if (state == COFFEE_SCALE_TARE_VERIFIED ||
        state == COFFEE_SCALE_TARE_UNKNOWN) {
        return request_id != 0 && acknowledge_id == request_id;
    }
    return false;
}

bool coffee_scale_tare_verify_candidate(
    coffee_scale_tare_state_t state, uint32_t sample_generation,
    uint32_t sample_sequence, uint64_t sample_received_us,
    int32_t sample_weight_cg, uint32_t tare_generation,
    uint32_t tare_sequence_at_transport, uint64_t tare_transport_us) {
    return state == COFFEE_SCALE_TARE_TRANSPORT_COMPLETE &&
        sample_generation == tare_generation &&
        sample_sequence > tare_sequence_at_transport &&
        sample_received_us > tare_transport_us && sample_weight_cg == 0;
}

bool coffee_scale_tare_disposition_unknown_on_disconnect(
    coffee_scale_tare_state_t state) {
    return state == COFFEE_SCALE_TARE_QUEUED ||
        state == COFFEE_SCALE_TARE_SUBMITTED ||
        state == COFFEE_SCALE_TARE_TRANSPORT_COMPLETE;
}
