#ifndef COFFEE_BREW_COMMAND_SLOT_H
#define COFFEE_BREW_COMMAND_SLOT_H

#include <stdbool.h>
#include <stdint.h>

/* Single-producer management slot. A timed-out producer leaves READY/RUNNING
 * ownership with the task; only a completed slot may be reused. */
static inline bool coffee_brew_command_slot_begin(volatile uint32_t *state) {
    uint32_t observed = __atomic_load_n(state, __ATOMIC_ACQUIRE);
    while (observed == 0U || observed == 4U) {
        if (__atomic_compare_exchange_n(state, &observed, 1U, false,
                __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return true;
    }
    return false;
}

static inline void coffee_brew_command_slot_publish(volatile uint32_t *state) {
    __atomic_store_n(state, 2U, __ATOMIC_RELEASE);
}

static inline bool coffee_brew_command_slot_ready(
    const volatile uint32_t *state) {
    return __atomic_load_n(state, __ATOMIC_ACQUIRE) == 2U;
}

static inline bool coffee_brew_command_slot_take(volatile uint32_t *state) {
    uint32_t expected = 2U;
    return __atomic_compare_exchange_n(state, &expected, 3U, false,
        __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
}

static inline void coffee_brew_command_slot_complete(
    volatile uint32_t *state) {
    __atomic_store_n(state, 4U, __ATOMIC_RELEASE);
}

static inline uint32_t coffee_brew_command_slot_state(
    const volatile uint32_t *state) {
    return __atomic_load_n(state, __ATOMIC_ACQUIRE);
}

static inline bool coffee_brew_update_command_allowed(bool reserved,
        uint8_t command_kind, uint8_t update_end_kind) {
    return !reserved || command_kind == update_end_kind;
}

#endif
