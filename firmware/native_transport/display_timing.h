#ifndef COFFEE_DISPLAY_TIMING_H
#define COFFEE_DISPLAY_TIMING_H

#include <stddef.h>
#include <stdint.h>
#include <time.h>

namespace coffee_display_timing {

// The owner copies all inputs and samples the monotonic clock under the same
// critical section. A frame's publication time travels with its generation.
struct Snapshot {
    uint64_t now_us;
    uint64_t uart_activity_us;
    uint64_t ui_publish_us;
    uint32_t ui_generation;
    bool ui_available;
};

extern "C" void coffee_display_utc(int64_t seconds, char *text);
#ifndef ESP_PLATFORM
struct ScheduleClock;
extern "C" bool coffee_test_allows_sleep(ScheduleClock *, int64_t);
extern "C" int coffee_berlin_minute(int64_t now);
inline int berlin_minute(time_t now) { return coffee_berlin_minute(now); }
struct ScheduleClock {
    int64_t minute = -1;
    int32_t local = -1;
    bool allows_sleep(time_t now) {
        return coffee_test_allows_sleep(this, now);
    }
};
#endif

inline uint64_t age_us(uint64_t timestamp, uint64_t now) {
    return now >= timestamp ? now - timestamp : 0;
}

extern "C" bool coffee_display_ui_stale(bool available);

enum class PowerReason : uint8_t { Idle, Uart, Manual, Ota, Restoring, KeptAwake };

struct Input {
    uint64_t now, uart, requested_until;
    uint32_t generation, idle_ms;
    bool button, overlay, awake, stale;
};
enum class Operation : uint8_t {
    Open, Refresh, Speaker, Inspect, LockUi, Begin, Configure, Allocate,
    Restore, Reject, Clear, Commit, UnlockUi, Invalidate, PushBlank, Inputs,
    Clock, Power, Compare, Acquire, Remember, Skip,
    Layout, Present, Installed, Record, Capture
};
struct Audio {
    uint64_t now, received, admission, extraction;
    uint32_t epoch;
    uint8_t timer, source, volume;
    bool known, steam_known, steam, ready, active, playing;
    bool adjust, start, stop;
    uint8_t cue;
};
static_assert(sizeof(Audio) == 56 && offsetof(Audio, cue) == 48, "speaker exchange");
struct Exchange {
    Input input;
    uint64_t signature;
    int64_t utc;
    uint32_t generation;
    Operation operation;
    PowerReason reason;
    bool manual, result, unchanged, acquired;
    Audio audio;
    struct {
        uint32_t generation;
        uint8_t requested, previous;
        bool touch, paused;
        int32_t width, height;
    } orientation;
    void *update;
};
static_assert(sizeof(Exchange) == 152 && offsetof(Exchange, orientation) == 128 &&
    offsetof(Exchange, operation) == 60, "panel exchange");
struct Driver {
    void *(*service)(void *, Exchange *);
};
extern "C" void coffee_display_task(void *);
#ifndef ESP_PLATFORM
extern "C" bool coffee_test_rotation(void *, const Driver *);
class DisplayOwner {
    [[maybe_unused]] alignas(8) uint64_t storage[2] = {};
public:
    DisplayOwner() = default;
    DisplayOwner(const DisplayOwner &) = delete;
    DisplayOwner &operator=(const DisplayOwner &) = delete;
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

#endif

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
