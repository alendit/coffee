#ifndef COFFEE_DISPLAY_TIMING_H
#define COFFEE_DISPLAY_TIMING_H

#include <stdint.h>
#include <time.h>

namespace coffee_display_timing {

struct SleepSettings {
    bool enabled;
    bool scheduled;
    uint16_t start_minute;
    uint16_t end_minute;
};
constexpr SleepSettings kDefaultSleepSettings = {true, true, 22 * 60, 7 * 60};

// The owner copies all inputs and samples the monotonic clock under the same
// critical section. A frame's publication time travels with its generation.
struct Snapshot {
    uint64_t now_us;
    uint64_t uart_activity_us;
    uint64_t ui_publish_us;
    uint32_t ui_generation;
    bool ui_available;
    SleepSettings sleep_settings;
};

inline int berlin_minute(time_t now) {
    // The UTC clock starts at the Unix epoch until SNTP initializes it.
    if (now < 1577836800) return -1;
    struct tm utc = {};
    if (!gmtime_r(&now, &utc)) return -1;
    // Berlin changes offset at 01:00 UTC on the last Sunday of March and October.
    const bool after_change = utc.tm_mday - utc.tm_wday >= 25 &&
        (utc.tm_wday != 0 || utc.tm_hour >= 1);
    const bool summer = (utc.tm_mon > 2 && utc.tm_mon < 9) ||
        (utc.tm_mon == 2 && after_change) ||
        (utc.tm_mon == 9 && !after_change);
    return ((utc.tm_hour + (summer ? 2 : 1)) * 60 + utc.tm_min) % 1440;
}

struct ScheduleClock {
    time_t utc_minute = -1;
    int local_minute = -1;

    bool allows_sleep(const SleepSettings &settings, time_t now) {
        if (!settings.enabled) return false;
        if (!settings.scheduled) return true;
        if (now / 60 != utc_minute) {
            utc_minute = now / 60;
            local_minute = berlin_minute(now);
        }
        if (local_minute < 0) return false;
        const bool after_start = local_minute >= settings.start_minute;
        const bool before_end = local_minute < settings.end_minute;
        return settings.start_minute > settings.end_minute ?
            after_start || before_end : after_start && before_end;
    }
};

inline uint64_t age_us(uint64_t timestamp, uint64_t now) {
    return now >= timestamp ? now - timestamp : 0;
}

inline bool ui_stale(bool available, uint64_t, uint64_t) {
    // A retained layout stays installed until replacement or geometry reset.
    return !available;
}

enum class PowerReason : uint8_t { Idle, Uart, Manual, Ota, Restoring, KeptAwake };

class DisplayOwner {
    [[maybe_unused]] alignas(8) uint64_t storage[2] = {};
public:
    DisplayOwner() = default;
    DisplayOwner(const DisplayOwner &) = delete;
    DisplayOwner &operator=(const DisplayOwner &) = delete;
};

struct Input {
    uint64_t now, uart, requested_until;
    uint32_t generation, idle_ms;
    bool button, overlay, awake, stale;
};
enum class Draw : uint8_t { IfChanged, CompareSignature, Redraw, Overlay };
struct Plan {
    PowerReason reason;
    Draw draw;
    bool manual;
};
enum class Event : uint8_t { Layout, Overlay, Rotated };
extern "C" Plan coffee_display_plan(DisplayOwner *, const Input *);
extern "C" void coffee_display_applied(DisplayOwner *, Event, uint32_t generation, bool stale);

inline const char *reason_name(PowerReason reason) {
    switch (reason) {
        case PowerReason::Uart: return "uart";
        case PowerReason::Manual: return "manual";
        case PowerReason::Ota: return "ota";
        case PowerReason::Restoring: return "restoring_ui";
        case PowerReason::KeptAwake: return "sleep_disabled";
        default: return "uart_idle";
    }
}

}  // namespace coffee_display_timing
#endif
