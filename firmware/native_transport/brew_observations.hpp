#ifndef COFFEE_BREW_OBSERVATIONS_HPP
#define COFFEE_BREW_OBSERVATIONS_HPP

#include "bookoo_scale.h"
#include "data_plane.h"
#include "pump_flow_controller.hpp"

#include <string.h>

#include "pump_commands.h"

struct PumpOwner;
class ShotRecipes;
extern "C" bool coffee_drive_admit(PumpOwner *, const char *, const coffee_drive_stop_t *,
    const coffee_shot_live_summary_t *, const coffee_drive_run_t *, uint64_t);
extern "C" bool coffee_drive_cancel(PumpOwner *, const char *, uint32_t, uint32_t, uint32_t);
extern "C" void coffee_drive_telemetry(const PumpOwner *, const ShotRecipes *,
    const coffee_shot_live_summary_t *, const coffee_brew_input_t *,
    const coffee_drive_run_t *, coffee_drive_telemetry_t *);

using BrewObservationPublicationChanges = coffee_observation_changes_t;
using BrewObservationStopRun = coffee_observation_run_t;
using BrewObservationSound = coffee_observation_sound_t;

struct BrewObservationPumpGate {
    coffee_brew_input_t input = {};
    bool shot_active = false;
};

struct BrewObservationOwner;
extern "C" {
bool coffee_drive_observe_idle(PumpOwner *, const coffee_brew_input_t *, uint8_t, uint64_t);
void coffee_boot_bind_locked(coffee_machine_snapshot_t *, coffee_data_plane_status_t *,
    BrewObservationOwner *, PumpOwner *, ShotRecipes *, uint32_t capacity, uint64_t now);
void coffee_observe_input(BrewObservationOwner *, const coffee_brew_input_t *);
void coffee_observe_signals(const BrewObservationOwner *, coffee_brew_input_t *);
void coffee_observe_sound(const BrewObservationOwner *, const coffee_shot_live_summary_t *,
    BrewObservationSound *);
void coffee_observe_projection(const BrewObservationOwner *, const coffee_shot_live_summary_t *,
    coffee_brew_runtime_snapshot_t *);
void coffee_observe_drive(const BrewObservationOwner *, coffee_drive_run_t *);
void coffee_observe_live(BrewObservationOwner *, coffee_shot_live_summary_t *,
    const coffee_brew_input_t *, const coffee_shot_live_summary_t *, uint64_t,
    const coffee_pressure_status_t *, const coffee_shot_stop_scale_sample_t *,
    bool, const coffee_drive_stop_t *, bool, BrewObservationPublicationChanges *);
uint32_t coffee_observe_begin(BrewObservationOwner *, uint32_t, uint64_t, uint32_t);
uint32_t coffee_observe_invalidate(BrewObservationOwner *, uint32_t);
void coffee_observe_run(const BrewObservationOwner *, BrewObservationStopRun *);
bool coffee_observe_prepare(coffee_stop_input_snapshot_t *, const BrewObservationStopRun *,
    const coffee_brew_input_t *, const coffee_shot_live_summary_t *,
    const coffee_drive_telemetry_t *, const coffee_shot_stop_scale_sample_t *);
void coffee_observe_publish(BrewObservationOwner *, coffee_stop_input_snapshot_t *,
    uint32_t, uint32_t, uint64_t, BrewObservationPublicationChanges *);
bool coffee_observe_stop(const BrewObservationOwner *, uint32_t, coffee_stop_input_snapshot_t *);
bool coffee_observe_flow(const BrewObservationOwner *, uint64_t, int32_t *, uint64_t *);
}

// All access to the Rust publication requires s_lock. Its backing ends
// before the atomic epoch hint read by telemetry outside the lock.
struct BrewObservationOwner {
private:
    [[maybe_unused]] alignas(8) uint8_t bytes[sizeof(coffee_brew_input_t) +
        sizeof(coffee_brew_pump_measurements_t) + sizeof(coffee_stop_input_cache_t)] = {};
    uint32_t stop_input_epoch_hint = 0U;

public:
#ifdef ESP_PLATFORM
    BrewObservationOwner() = default;
    BrewObservationOwner(const BrewObservationOwner &) = delete;
    BrewObservationOwner &operator=(const BrewObservationOwner &) = delete;
#endif
    void reset_brew_input_locked() { coffee_observe_input(this, nullptr); }

    void publish_telemetry_input_locked(const coffee_brew_input_t &input) {
        coffee_observe_input(this, &input);
    }

    void copy_brew_input_locked(coffee_brew_input_t *input) const {
        coffee_observe_signals(this, input);
    }

    BrewObservationPumpGate pump_gate_locked(const coffee_data_plane_status_t &status) const {
        BrewObservationPumpGate view = {};
        coffee_observe_signals(this, &view.input);
        view.shot_active = !shot_idle_locked(status);
        return view;
    }

    BrewObservationSound sound_locked(const coffee_data_plane_status_t &status) const {
        BrewObservationSound view = {};
        coffee_observe_sound(this, &status.shot_live, &view);
        return view;
    }

    bool shot_idle_locked(const coffee_data_plane_status_t &status) const {
        return status.shot_live.phase == COFFEE_SHOT_LIVE_IDLE;
    }

    coffee_drive_run_t drive_run_locked() const {
        coffee_drive_run_t run = {};
        coffee_observe_drive(this, &run);
        return run;
    }

    void copy_completed_summary_locked(const coffee_data_plane_status_t &status,
            coffee_shot_completed_summary_t *summary) const {
        *summary = status.shot_live.completed;
    }

    void copy_runtime_projection_locked(const coffee_data_plane_status_t &status,
            coffee_brew_runtime_snapshot_t *snapshot) const {
        coffee_observe_projection(this, &status.shot_live, snapshot);
    }

    BrewObservationPublicationChanges publish_live_state_locked(
            coffee_data_plane_status_t &status, const coffee_brew_input_t &input,
            const coffee_shot_live_summary_t &live, uint64_t at,
            const coffee_pressure_status_t &pressure, const coffee_shot_stop_scale_sample_t &scale,
            bool stopped, const coffee_drive_stop_t &stop, bool complete) {
        BrewObservationPublicationChanges changes = {};
        coffee_observe_live(this, &status.shot_live, &input, &live, at, &pressure, &scale,
            stopped, &stop, complete, &changes);
        return changes;
    }

    void publish_stop_input_locked(coffee_stop_input_snapshot_t *prepared,
            uint32_t generation, uint32_t epoch, uint64_t at,
            BrewObservationPublicationChanges *changes) {
        coffee_observe_publish(this, prepared, generation, epoch, at, changes);
    }

    void begin_stop_input_run_locked(uint32_t generation, uint64_t at, uint32_t cutoff) {
        const auto epoch = coffee_observe_begin(this, generation, at, cutoff);
        __atomic_store_n(&stop_input_epoch_hint, epoch, __ATOMIC_RELEASE);
    }

    bool invalidate_stop_input_run_locked(uint32_t generation) {
        const auto epoch = coffee_observe_invalidate(this, generation);
        if (epoch) __atomic_store_n(&stop_input_epoch_hint, epoch, __ATOMIC_RELEASE);
        return epoch != 0;
    }

    bool copy_stop_input_locked(uint32_t generation, coffee_stop_input_snapshot_t *snapshot) const {
        return coffee_observe_stop(this, generation, snapshot);
    }

    bool stop_input_epoch_changed(uint32_t epoch) const {
        return __atomic_load_n(&stop_input_epoch_hint, __ATOMIC_ACQUIRE) != epoch;
    }

    BrewObservationStopRun stop_input_run_locked() const {
        BrewObservationStopRun run = {};
        coffee_observe_run(this, &run);
        return run;
    }

    bool recent_output_flow_locked(uint64_t now, int32_t *flow, uint64_t *at) const {
        return coffee_observe_flow(this, now, flow, at);
    }
};
#endif
