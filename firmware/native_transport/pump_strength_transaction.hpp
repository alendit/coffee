#ifndef COFFEE_PUMP_STRENGTH_TRANSACTION_HPP
#define COFFEE_PUMP_STRENGTH_TRANSACTION_HPP

#include <stdint.h>

#include "pump_strength_protocol.h"
#include "pump_strength_state.hpp"

typedef enum {
    COFFEE_PUMP_TRANSACTION_APPLIED = 0,
    COFFEE_PUMP_TRANSACTION_STALE,
    COFFEE_PUMP_TRANSACTION_SET_NO_ACK,
    COFFEE_PUMP_TRANSACTION_STARTUP_PREEMPTED,
    COFFEE_PUMP_TRANSACTION_STARTUP_FAILED,
    COFFEE_PUMP_TRANSACTION_STARTUP_TIMEOUT,
} coffee_pump_strength_transaction_result_t;

typedef struct {
    uint8_t consecutive_failures;
    uint64_t next_retry_at_us;
} coffee_pump_strength_retry_state_t;

static inline uint64_t coffee_pump_strength_retry_delay_us(
    uint8_t consecutive_failures) {
    const uint8_t doublings = consecutive_failures > 0U ?
        consecutive_failures - 1U : 0U;
    if (doublings >= 64U || 10000ULL > (UINT64_MAX >> doublings))
        return UINT64_MAX;
    return 10000ULL << doublings;
}

static inline void coffee_pump_strength_retry_failed(
    coffee_pump_strength_retry_state_t *state, uint64_t now_us) {
    if (state == nullptr) return;
    if (state->consecutive_failures < UINT8_MAX) ++state->consecutive_failures;
    const uint64_t delay_us =
        coffee_pump_strength_retry_delay_us(state->consecutive_failures);
    state->next_retry_at_us = delay_us > UINT64_MAX - now_us ?
        UINT64_MAX : now_us + delay_us;
}

static inline void coffee_pump_strength_retry_succeeded(
    coffee_pump_strength_retry_state_t *state) {
    if (state == nullptr) return;
    state->consecutive_failures = 0;
    state->next_retry_at_us = 0;
}

static inline uint64_t coffee_pump_strength_retry_wait_remaining_us(
    const coffee_pump_strength_retry_state_t *state, uint64_t now_us) {
    if (state == nullptr || state->next_retry_at_us <= now_us) return 0;
    return state->next_retry_at_us - now_us;
}

template <typename Transport>
coffee_pump_strength_transaction_result_t
coffee_pump_strength_apply_target(Transport &transport) {
    // Wait first, then snapshot the single latest target. A percentage change
    // while waiting replaces the pending value instead of cancelling the send.
    if (!transport.wait_command_gap())
        return COFFEE_PUMP_TRANSACTION_STALE;
    uint8_t target_percent = 0;
    if (!transport.latest_target(&target_percent) || target_percent > 100U)
        return COFFEE_PUMP_TRANSACTION_STALE;

    // Once SET is sent, always consume its ACK even if a newer target arrives.
    if (!transport.set_level(target_percent))
        return COFFEE_PUMP_TRANSACTION_SET_NO_ACK;
    transport.record_set_ack(target_percent);
    return COFFEE_PUMP_TRANSACTION_APPLIED;
}

/* One bounded, read-only calibration attempt while the native owner holds
 * pump AC on. The adapter owns the selected transport; this sequence never
 * changes desired recipe or shot generations. */
template <typename Transport>
coffee_pump_strength_transaction_result_t
coffee_pump_strength_startup_calibration_attempt(
    Transport &transport, uint8_t *frequency_hz, uint8_t *level_percent,
    bool *frequency_valid_out, bool *level_valid_out,
    const char **error_out) {
    if (frequency_hz == nullptr || level_percent == nullptr ||
        frequency_valid_out == nullptr || level_valid_out == nullptr ||
        error_out == nullptr) return COFFEE_PUMP_TRANSACTION_STARTUP_FAILED;
    *frequency_hz = 0;
    *level_percent = 0;
    *frequency_valid_out = false;
    *level_valid_out = false;
    *error_out = nullptr;
    if (!transport.startup_current())
        return COFFEE_PUMP_TRANSACTION_STARTUP_PREEMPTED;

    // SET 0 is best-effort before AC arrives; RESET and the later GET prove
    // readiness. Missing ACKs here must not prevent the module from waking.
    if (!transport.wait_command_gap() || !transport.startup_current())
        return COFFEE_PUMP_TRANSACTION_STARTUP_PREEMPTED;
    const bool zero_set_succeeded = transport.set_level(0);
    if (!transport.startup_current()) {
        if (!zero_set_succeeded) {
            const char *last_error = transport.last_error();
            *error_out = last_error == nullptr || last_error[0] == '\0' ?
                "set_zero_failed" : last_error;
        }
        return COFFEE_PUMP_TRANSACTION_STARTUP_PREEMPTED;
    }
    if (!transport.start_pump()) {
        const char *last_error = transport.last_error();
        *error_out = last_error == nullptr || last_error[0] == '\0' ?
            "owner_preempted" : last_error;
        return COFFEE_PUMP_TRANSACTION_STARTUP_PREEMPTED;
    }

    const uint64_t attempt_deadline_us = transport.now_us() + 3000000ULL;
    transport.wait_us(200000U);
    if (!transport.startup_current()) {
        if (transport.now_us() >= attempt_deadline_us) {
            *error_out = "calibration_timeout";
            return COFFEE_PUMP_TRANSACTION_STARTUP_TIMEOUT;
        }
        return COFFEE_PUMP_TRANSACTION_STARTUP_PREEMPTED;
    }
    if (!transport.wait_command_gap() || !transport.startup_current()) {
        if (transport.now_us() >= attempt_deadline_us) {
            *error_out = "calibration_timeout";
            return COFFEE_PUMP_TRANSACTION_STARTUP_TIMEOUT;
        }
        return COFFEE_PUMP_TRANSACTION_STARTUP_PREEMPTED;
    }
    if (!transport.reset()) {
        *error_out = "reset_write_failed";
        return COFFEE_PUMP_TRANSACTION_STARTUP_FAILED;
    }

    bool frequency_seen = false;
    bool plausible_frequency_seen = false;
    bool level_seen = false;
    bool failure_seen = false;
    const bool post_calibration_zero_set_required =
        transport.post_calibration_zero_set_required();
    bool post_calibration_zero_set_confirmed = false;
    const char *last_error = "frequency_no_ack";
    while (transport.now_us() < attempt_deadline_us) {
        if (!transport.startup_current()) {
            if (transport.now_us() >= attempt_deadline_us) {
                *error_out = last_error;
                return COFFEE_PUMP_TRANSACTION_STARTUP_TIMEOUT;
            }
            if (failure_seen) *error_out = last_error;
            return COFFEE_PUMP_TRANSACTION_STARTUP_PREEMPTED;
        }
        if (!transport.wait_command_gap() || !transport.startup_current()) {
            if (transport.now_us() >= attempt_deadline_us) {
                *error_out = last_error;
                return COFFEE_PUMP_TRANSACTION_STARTUP_TIMEOUT;
            }
            if (failure_seen) *error_out = last_error;
            return COFFEE_PUMP_TRANSACTION_STARTUP_PREEMPTED;
        }
        uint8_t frequency = 0;
        if (!transport.read_frequency(&frequency)) {
            last_error = transport.last_error();
            failure_seen = true;
            if (!transport.startup_current()) {
                if (transport.now_us() >= attempt_deadline_us) {
                    *error_out = last_error;
                    return COFFEE_PUMP_TRANSACTION_STARTUP_TIMEOUT;
                }
                *error_out = last_error;
                return COFFEE_PUMP_TRANSACTION_STARTUP_PREEMPTED;
            }
            continue;
        }
        if (!transport.startup_current())
            return COFFEE_PUMP_TRANSACTION_STARTUP_PREEMPTED;
        frequency_seen = true;
        failure_seen = false;
        *frequency_valid_out = true;
        *frequency_hz = frequency;
        if (!coffee_pump_strength_frequency_plausible(frequency)) {
            transport.invalid_frequency(frequency);
            last_error = "implausible_frequency";
            continue;
        }
        plausible_frequency_seen = true;
        if (!transport.wait_command_gap() || !transport.startup_current()) {
            if (transport.now_us() >= attempt_deadline_us) {
                *error_out = last_error;
                return COFFEE_PUMP_TRANSACTION_STARTUP_TIMEOUT;
            }
            return COFFEE_PUMP_TRANSACTION_STARTUP_PREEMPTED;
        }
        uint8_t level = 0;
        if (!transport.read_level(&level)) {
            last_error = transport.last_error();
            failure_seen = true;
            if (!transport.startup_current()) {
                if (transport.now_us() >= attempt_deadline_us) {
                    *error_out = last_error;
                    return COFFEE_PUMP_TRANSACTION_STARTUP_TIMEOUT;
                }
                *error_out = last_error;
                return COFFEE_PUMP_TRANSACTION_STARTUP_PREEMPTED;
            }
            continue;
        }
        if (!transport.startup_current())
            return COFFEE_PUMP_TRANSACTION_STARTUP_PREEMPTED;
        level_seen = true;
        failure_seen = false;
        *level_valid_out = true;
        *level_percent = level;
        if (level == 0U &&
            (!post_calibration_zero_set_required ||
             post_calibration_zero_set_confirmed))
            return COFFEE_PUMP_TRANSACTION_APPLIED;

        last_error = level == 0U ? "zero_set_unconfirmed" :
                                   "dimmer_not_zero";
        failure_seen = true;
        if (!transport.wait_command_gap() || !transport.startup_current()) {
            if (transport.now_us() >= attempt_deadline_us) {
                *error_out = last_error;
                return COFFEE_PUMP_TRANSACTION_STARTUP_TIMEOUT;
            }
            return COFFEE_PUMP_TRANSACTION_STARTUP_PREEMPTED;
        }
        if (!transport.set_level(0)) {
            if (post_calibration_zero_set_required) {
                const char *set_error = transport.last_error();
                last_error = set_error == nullptr || set_error[0] == '\0' ?
                    "set_zero_no_ack" : set_error;
                failure_seen = true;
            }
        } else {
            post_calibration_zero_set_confirmed = true;
            failure_seen = false;
        }
        if (!transport.startup_current()) {
            if (transport.now_us() >= attempt_deadline_us) {
                *error_out = last_error;
                return COFFEE_PUMP_TRANSACTION_STARTUP_TIMEOUT;
            }
            return COFFEE_PUMP_TRANSACTION_STARTUP_PREEMPTED;
        }
    }
    *error_out = frequency_seen ?
        plausible_frequency_seen ?
            level_seen ? last_error : "get_no_ack" : "implausible_frequency" :
        last_error;
    return COFFEE_PUMP_TRANSACTION_STARTUP_TIMEOUT;
}

#endif
