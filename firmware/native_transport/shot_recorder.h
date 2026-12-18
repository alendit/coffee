#ifndef COFFEE_SHOT_RECORDER_H
#define COFFEE_SHOT_RECORDER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "builtin_protocol.h"
#include "data_plane.h"
#include "coffee_ble.h"
#include "pump_commands.h"
#include "shot_store.h"
#include "recorder_commands.h"
#include "transport_core.h"

#define COFFEE_SHOT_PENDING_OBSERVATIONS 32
// Keep late FIFO observations attributable across a bounded telemetry backlog.
#define COFFEE_SHOT_RECENT_SPANS 16
#define COFFEE_SHOT_PENDING_SCALE_EVENTS 64
#define COFFEE_SHOT_THERMAL_PRE_CONTEXT_CAPACITY 32
#define COFFEE_SHOT_THERMAL_RECOVERY_US 90000000ULL

typedef bool (*coffee_shot_emit_fn)(void *context,
                                    coffee_shot_event_t *event,
                                    uint32_t *loss_generation);
typedef bool (*coffee_shot_start_fn)(void *context, uint64_t at_us,
                                     coffee_shot_start_t *start);

#define COFFEE_SHOT_PENDING_PRESSURE_EVENTS 32U

#ifndef ESP_PLATFORM
extern "C" bool coffee_record_start(uint64_t at, coffee_shot_start_t *start);
extern "C" int64_t coffee_shot_start_utc_for_capture(int64_t wall_utc_us,
                                          uint64_t monotonic_at_wall_us,
                                          uint64_t event_at_us);
#endif

// Noncopyable storage embedded in the task's PSRAM workspace. No recorder
// internals or long-lived references cross this adapter.
class CoffeeShotRecorder final {
    alignas(8) mutable uint8_t owner_[COFFEE_RECORD_STORAGE_BYTES] = {};
public:
    CoffeeShotRecorder() = default;
    CoffeeShotRecorder(const CoffeeShotRecorder &) = delete;
    CoffeeShotRecorder &operator=(const CoffeeShotRecorder &) = delete;
#ifndef ESP_PLATFORM
    void configure(coffee_shot_emit_fn, void *, coffee_shot_start_fn, void *);
    void native_request(uint64_t at, const char *id = nullptr,
                    const coffee_shot_start_t *start = nullptr);
    void native_admission(uint64_t at);
    void native_start(uint64_t at);
    void native_normal_brew_start(uint64_t at);
    void native_cancel(uint64_t at);
    void stale_machine(uint64_t at);
    void uart_run_boundary(uint64_t at);
    void advance_pressure_watermark(uint64_t at);
    void advance_scale_watermark(uint64_t at);
    void native_stop(uint64_t at, uint8_t status,
                 uint8_t reason = COFFEE_SHOT_THERMAL_CLOSE_NONE, const char *text = nullptr);
    void native_close_thermal_recovery(uint64_t at, uint8_t reason);
    void profile_transition(const char *id, uint64_t at,
                        const coffee_profile_trace_entry_t &entry);
    void qualified_cycle(uint64_t at, float temperature, float offset, bool running);
    void transport_gap(uint64_t at, uint32_t flags);
    void thermal_observation(const coffee_shot_thermal_observation_t &value);
    void scale_event(const coffee_shot_scale_event_t &value);
    void pressure_event(const coffee_pressure_event_t &value);
    void preinfusion_update(const coffee_shot_preinfusion_t &value);
    void capture_output(const coffee_capture_record_t &value);
    bool discard_current(uint64_t at, uint64_t expected, char *dest, size_t capacity);
    void live_summary(coffee_shot_live_summary_t *live,
                      coffee_shot_stop_scale_sample_t *sample = nullptr,
                      coffee_shot_backlog_t *backlog = nullptr) const;
    void stop_input_scale_sample(coffee_shot_stop_scale_sample_t *stop) const;
    bool thermal_cup_onset(uint64_t *at) const;
    bool owns_native_lifecycle(const char *id) const;
    bool active() const;
    bool tail_active() const;
    bool thermal_recording_active() const;
    bool thermal_recovery_active() const;
    uint8_t partial_cycles() const;
    uint64_t last_closed_interval_us() const;
    coffee_shot_backlog_t backlog() const {
        coffee_shot_backlog_t result = {};
        live_summary(nullptr, nullptr, &result);
        return result;
    }
#endif
};

extern "C" {
void coffee_cycle_scale(const CoffeeCycle *, CoffeeShotRecorder *, const coffee_shot_scale_event_t *, bool loss);
void coffee_cycle_pressure(const CoffeeCycle *, CoffeeShotRecorder *, const coffee_pressure_event_t *, bool loss);
void coffee_cycle_readiness(CoffeeShotRecorder *, const coffee_ble_output_stop_snapshot_t *, uint64_t);
void coffee_cycle_profile(CoffeeShotRecorder *, const char *, uint64_t, const coffee_profile_trace_entry_t *);
void coffee_cycle_live(CoffeeCycle *, const CoffeeShotRecorder *, coffee_shot_live_summary_t *,
                       coffee_shot_stop_scale_sample_t *, coffee_shot_backlog_t *);
void coffee_cycle_progress(CoffeeShotRecorder *, const coffee_drive_telemetry_t *, coffee_shot_live_summary_t *);
void coffee_cycle_steam(CoffeeShotRecorder *, uint64_t);
void coffee_cycle_scale_drained(CoffeeShotRecorder *, uint64_t);
void coffee_cycle_pressure_drained(CoffeeShotRecorder *, uint64_t);
}
#endif
