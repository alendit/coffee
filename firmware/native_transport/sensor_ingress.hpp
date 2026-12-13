#pragma once

#include <stdint.h>

// Each sensor reserves its depth before the nonblocking send. A higher
// priority receiver can take the item before the sender resumes.
class SensorIngress {
    uint32_t depth_ = 0;
    uint32_t high_water_ = 0;
    uint32_t dropped_ = 0;
    uint32_t reported_ = 0;
    uint64_t first_us_ = 0;
    uint64_t last_us_ = 0;

public:
    void reserve(uint32_t capacity) {
        const uint32_t depth = __atomic_add_fetch(&depth_, 1, __ATOMIC_RELAXED);
        const uint32_t peak = depth > capacity ? capacity : depth;
        uint32_t prior = high_water();
        while (peak > prior && !__atomic_compare_exchange_n(
                &high_water_, &prior, peak, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {}
    }

    void release() { __atomic_sub_fetch(&depth_, 1, __ATOMIC_RELAXED); }
    uint32_t depth() const { return __atomic_load_n(&depth_, __ATOMIC_RELAXED); }
    uint32_t high_water() const { return __atomic_load_n(&high_water_, __ATOMIC_RELAXED); }

    // The total and unreported time range travel together under the data-plane lock.
    uint32_t dropped_locked() const { return dropped_; }

    void drop_locked(uint32_t count, uint64_t first, uint64_t last) {
        dropped_ += count > UINT32_MAX - dropped_ ? UINT32_MAX - dropped_ : count;
        if (!first_us_ || first < first_us_) first_us_ = first;
        if (last < first) last = first;
        if (last > last_us_) last_us_ = last;
    }

    template<class Event>
    bool take_loss_locked(Event &event) {
        if (reported_ == dropped_) return false;
        event.count = dropped_ - reported_;
        event.received_us = event.loss_first_us = first_us_;
        event.loss_last_us = last_us_;
        reported_ = dropped_;
        first_us_ = last_us_ = 0;
        return true;
    }
};
