#ifndef COFFEE_BREW_OBSERVATIONS_HPP
#define COFFEE_BREW_OBSERVATIONS_HPP

#include "bookoo_scale.h"
#include "data_plane.h"
#include "pump_flow_controller.hpp"

#include <string.h>

struct PumpAutoStopHandoff {
    uint8_t pending = 0U;
    uint32_t owner_id = 0U;
    uint32_t run_generation = 0U;
    uint32_t lifecycle_epoch = 0U;
    uint64_t admitted_us = 0U;
};

struct BrewObservationPublicationChanges {
    bool observation_changed = false;
    bool scale_changed = false;
};

struct BrewObservationPumpGate {
    coffee_brew_input_t input = {};
    bool shot_active = false;
};

struct BrewObservationSound {
    bool known = false;
    uint32_t lifecycle_epoch = 0U;
    uint64_t normal_brew_start_us = 0U;
};

struct BrewObservationStopRun {
    uint32_t run_generation = 0U;
    uint32_t lifecycle_epoch = 0U;
    uint32_t capture_sequence_cutoff = 0U;
    uint64_t admission_us = 0U;
    bool run_active = false;
};

struct BrewObservationOwner {
    /* The status ABI remains the sole storage for shot_live. These fields own
     * the other native brew/stop projections formerly spread across globals. */
private:
    coffee_brew_input_t brew_input = {};
    coffee_brew_pump_measurements_t pump_measurements = {};
    coffee_stop_input_cache_t stop_input_cache = {};
    uint32_t stop_input_epoch_hint = 0U;

public:
    void reset_brew_input_locked() {
        memset(&brew_input, 0, sizeof(brew_input));
    }

    void publish_telemetry_input_locked(const coffee_brew_input_t &input) {
        brew_input = input;
    }

    void copy_brew_input_locked(coffee_brew_input_t *input) const {
        *input = brew_input;
    }

    BrewObservationPumpGate pump_gate_locked(
            const coffee_data_plane_status_t &status) const {
        BrewObservationPumpGate projection = {};
        projection.input = brew_input;
        projection.shot_active =
            status.shot_live.phase != COFFEE_SHOT_LIVE_IDLE;
        return projection;
    }

    BrewObservationSound sound_locked(
            const coffee_data_plane_status_t &status) const {
        BrewObservationSound projection = {};
        projection.known = brew_input.timer_known && stop_input_cache.run_active;
        projection.lifecycle_epoch = stop_input_cache.lifecycle_epoch;
        const coffee_shot_live_summary_t &shot = status.shot_live;
        if (shot.phase == COFFEE_SHOT_LIVE_MACHINE &&
            shot.preinfusion.failure_reason == 0U &&
            shot.preinfusion.has_normal_brew_start_us &&
            shot.preinfusion.normal_brew_start_us >= brew_input.brew_rise_rx_us)
            projection.normal_brew_start_us =
                shot.preinfusion.normal_brew_start_us;
        return projection;
    }

    bool shot_idle_locked(const coffee_data_plane_status_t &status) const {
        return status.shot_live.phase == COFFEE_SHOT_LIVE_IDLE;
    }

    bool shot_active_for_scale_locked(
            const coffee_data_plane_status_t &status) const {
        return status.shot_live.phase == COFFEE_SHOT_LIVE_MACHINE ||
            status.shot_live.phase == COFFEE_SHOT_LIVE_TAIL;
    }

    bool shot_admission_current_locked(
            const coffee_data_plane_status_t &status, const char *shot_id,
            uint64_t admitted_us) const {
        return shot_id != nullptr &&
            brew_input.timer_state != COFFEE_MACHINE_TIMER_CLEANING &&
            status.shot_live.phase == COFFEE_SHOT_LIVE_MACHINE &&
            strcmp(status.shot_live.shot_id, shot_id) == 0 &&
            status.shot_live.start_monotonic_us <= admitted_us;
    }

    bool stop_input_run_matches_locked(uint32_t run_generation,
                                       uint32_t lifecycle_epoch) const {
        return stop_input_cache.run_active &&
            stop_input_cache.run_generation == run_generation &&
            stop_input_cache.lifecycle_epoch == lifecycle_epoch;
    }

    bool auto_stop_observation_current_locked(
            const coffee_data_plane_status_t &status, const char *shot_id,
            uint32_t run_generation, uint32_t lifecycle_epoch,
            uint64_t admitted_us) const {
        return shot_admission_current_locked(status, shot_id, admitted_us) &&
            stop_input_run_matches_locked(run_generation, lifecycle_epoch);
    }

    void copy_completed_summary_locked(
            const coffee_data_plane_status_t &status,
            coffee_shot_completed_summary_t *summary) const {
        *summary = status.shot_live.completed;
    }

    void copy_runtime_projection_locked(
            const coffee_data_plane_status_t &status,
            coffee_brew_runtime_snapshot_t *snapshot) const {
        snapshot->input = brew_input;
        snapshot->shot_live = status.shot_live;
        snapshot->pump_measurements = pump_measurements;
        snapshot->stop_input_run_generation = stop_input_cache.run_generation;
        snapshot->stop_input_lifecycle_epoch = stop_input_cache.lifecycle_epoch;
    }

    bool matches_current_locked(const coffee_data_plane_status_t &status,
            const coffee_brew_runtime_snapshot_t *snapshot) const {
        if (snapshot == nullptr) return false;
        return same_pump_measurements(pump_measurements,
                                     snapshot->pump_measurements) &&
            same_shot_observation(status.shot_live, snapshot->shot_live) &&
            brew_input.brew_button == snapshot->input.brew_button &&
            brew_input.brew_rise_rx_us == snapshot->input.brew_rise_rx_us &&
            brew_input.timer_known == snapshot->input.timer_known &&
            brew_input.timer_state == snapshot->input.timer_state &&
            brew_input.steam_mode_known == snapshot->input.steam_mode_known &&
            brew_input.steam_mode == snapshot->input.steam_mode &&
            stop_input_cache.run_generation ==
                snapshot->stop_input_run_generation &&
            stop_input_cache.lifecycle_epoch ==
                snapshot->stop_input_lifecycle_epoch;
    }

    bool matches_current_shot_close_locked(
            const coffee_data_plane_status_t &status,
            const coffee_brew_runtime_snapshot_t *snapshot) const {
        if (snapshot == nullptr) return false;
        const auto &current_measurements = pump_measurements;
        const auto &snapshot_measurements = snapshot->pump_measurements;
        /* Closing a shot consumes its identity and stop handoff, not a fresh
         * pressure or scale sequence that arrived while the decision ran. */
        return same_shot_identity(status.shot_live, snapshot->shot_live) &&
            brew_input.brew_button == snapshot->input.brew_button &&
            brew_input.brew_rise_rx_us == snapshot->input.brew_rise_rx_us &&
            brew_input.timer_known == snapshot->input.timer_known &&
            brew_input.timer_state == snapshot->input.timer_state &&
            brew_input.steam_mode_known == snapshot->input.steam_mode_known &&
            brew_input.steam_mode == snapshot->input.steam_mode &&
            stop_input_cache.run_generation ==
                snapshot->stop_input_run_generation &&
            stop_input_cache.lifecycle_epoch ==
                snapshot->stop_input_lifecycle_epoch &&
            current_measurements.machine_stop_observed ==
                snapshot_measurements.machine_stop_observed &&
            same_auto_stop_handoff(current_measurements,
                                   snapshot_measurements);
    }

    BrewObservationPublicationChanges publish_live_state_locked(
            coffee_data_plane_status_t &status,
            const coffee_brew_input_t &input,
            const coffee_shot_live_summary_t &shot_live,
            uint64_t captured_us, const coffee_pressure_status_t &pressure,
            const coffee_shot_stop_scale_sample_t &scale_sample,
            bool machine_stop_observed,
            const PumpAutoStopHandoff &auto_stop,
            bool auto_stop_complete) {
        BrewObservationPublicationChanges changes = {};
        const coffee_shot_live_summary_t &previous_shot = status.shot_live;
        changes.observation_changed =
            previous_shot.phase != shot_live.phase ||
            strcmp(previous_shot.shot_id, shot_live.shot_id) != 0 ||
            previous_shot.completed.available != shot_live.completed.available ||
            previous_shot.completed.sequence != shot_live.completed.sequence ||
            previous_shot.has_last_weight_delta !=
                shot_live.has_last_weight_delta ||
            (shot_live.has_last_weight_delta &&
             previous_shot.last_weight_delta_cg !=
                shot_live.last_weight_delta_cg) ||
            previous_shot.scale_quality_flags != shot_live.scale_quality_flags ||
            brew_input.last_gicar_rx_us != input.last_gicar_rx_us ||
            brew_input.last_lcc_rx_us != input.last_lcc_rx_us ||
            brew_input.brew_button_rx_us != input.brew_button_rx_us ||
            brew_input.brew_button != input.brew_button ||
            brew_input.timer_state != input.timer_state ||
            brew_input.telemetry_gap_generation !=
                input.telemetry_gap_generation;

        brew_input = input;
        status.shot_live = shot_live;
        pump_measurements.captured_us = captured_us;
        pump_measurements.pressure_received_us = pressure.received_us;
        pump_measurements.scale_received_us = scale_sample.received_us;
        pump_measurements.pressure_sequence = pressure.sample_sequence;
        pump_measurements.scale_generation = scale_sample.generation;
        pump_measurements.scale_sequence = scale_sample.sequence;
        pump_measurements.scale_flow_epoch = scale_sample.flow_epoch;
        pump_measurements.filtered_pressure_mbar =
            pressure.filtered_pressure_millibar;
        pump_measurements.reported_flow_cg_s = scale_sample.reported_flow_cg_s;
        pump_measurements.pressure_valid = pressure.sample_valid;
        pump_measurements.pressure_fresh = pressure.sample_fresh;
        pump_measurements.scale_valid = scale_sample.valid;
        pump_measurements.scale_flow_valid = scale_sample.flow_valid;
        pump_measurements.machine_stop_observed =
            machine_stop_observed ? 1U : 0U;
        pump_measurements.auto_stop_pending = auto_stop.pending;
        pump_measurements.auto_stop_complete = auto_stop_complete ? 1U : 0U;
        pump_measurements.auto_stop_owner_id = auto_stop.owner_id;
        pump_measurements.auto_stop_run_generation = auto_stop.run_generation;
        pump_measurements.auto_stop_lifecycle_epoch =
            auto_stop.lifecycle_epoch;
        pump_measurements.auto_stop_admitted_us = auto_stop.admitted_us;
        return changes;
    }

    void publish_stop_input_locked(coffee_stop_input_snapshot_t *prepared,
            uint32_t run_generation, uint32_t lifecycle_epoch,
            uint64_t scale_publication_us,
            BrewObservationPublicationChanges *changes) {
        if (prepared == nullptr) return;
        if (prepared->scale_sample_valid) {
            const coffee_stop_input_snapshot_t &previous =
                stop_input_cache.snapshot;
            changes->observation_changed = changes->observation_changed ||
                !stop_input_cache.snapshot_published ||
                previous.run_generation != prepared->run_generation ||
                previous.lifecycle_epoch != prepared->lifecycle_epoch ||
                previous.ready != prepared->ready ||
                previous.telemetry_gap_generation !=
                    prepared->telemetry_gap_generation;
            changes->scale_changed =
                previous.scale_sample_valid != prepared->scale_sample_valid ||
                previous.scale_generation != prepared->scale_generation ||
                previous.scale_sequence != prepared->scale_sequence ||
                previous.scale_received_us != prepared->scale_received_us;
            const bool same_scale_sample = previous.scale_sample_valid &&
                previous.scale_generation == prepared->scale_generation &&
                previous.scale_sequence == prepared->scale_sequence &&
                previous.scale_received_us == prepared->scale_received_us;
            prepared->scale_published_us = same_scale_sample ?
                previous.scale_published_us : scale_publication_us;
        } else {
            prepared->scale_published_us = 0U;
        }
        if (!prepared->scale_sample_valid &&
            (!stop_input_cache.snapshot_published ||
             stop_input_cache.snapshot.scale_sample_valid))
            changes->scale_changed = true;
        (void)coffee_stop_input_cache_commit(&stop_input_cache,
            run_generation, lifecycle_epoch, prepared);
    }

    void begin_stop_input_run_locked(uint32_t run_generation,
            uint64_t admission_us, uint32_t capture_sequence_cutoff) {
        coffee_stop_input_cache_begin(&stop_input_cache, run_generation,
                                      admission_us, capture_sequence_cutoff);
        __atomic_store_n(&stop_input_epoch_hint, stop_input_cache.lifecycle_epoch,
                         __ATOMIC_RELEASE);
    }

    bool invalidate_stop_input_run_locked(uint32_t run_generation) {
        const bool changed = coffee_stop_input_cache_invalidate(
            &stop_input_cache, run_generation);
        if (changed)
            __atomic_store_n(&stop_input_epoch_hint,
                stop_input_cache.lifecycle_epoch, __ATOMIC_RELEASE);
        return changed;
    }

    bool copy_stop_input_locked(uint32_t run_generation,
            coffee_stop_input_snapshot_t *snapshot) const {
        return coffee_stop_input_cache_copy(
            &stop_input_cache, run_generation, snapshot);
    }

    bool stop_input_epoch_changed(uint32_t observed_epoch) const {
        return __atomic_load_n(&stop_input_epoch_hint, __ATOMIC_ACQUIRE) !=
            observed_epoch;
    }

    BrewObservationStopRun stop_input_run_locked() const {
        BrewObservationStopRun run = {};
        run.run_generation = stop_input_cache.run_generation;
        run.lifecycle_epoch = stop_input_cache.lifecycle_epoch;
        run.capture_sequence_cutoff = stop_input_cache.capture_sequence_cutoff;
        run.admission_us = stop_input_cache.admission_us;
        run.run_active = stop_input_cache.run_active != 0U;
        return run;
    }

    bool recent_output_flow_locked(uint64_t now_us,
            int32_t *reported_flow_cg_s, uint64_t *received_us) const {
        const coffee_stop_input_snapshot_t &snapshot = stop_input_cache.snapshot;
        if (!snapshot.scale_sample_valid || snapshot.scale_received_us == 0U ||
            snapshot.scale_received_us > now_us ||
            now_us - snapshot.scale_received_us >
                COFFEE_PUMP_FLOW_MAX_SAMPLE_AGE_US) return false;
        *reported_flow_cg_s = snapshot.shot_reported_flow_cg_s;
        *received_us = snapshot.scale_received_us;
        return true;
    }

private:
    static bool same_pump_measurements(
            const coffee_brew_pump_measurements_t &left,
            const coffee_brew_pump_measurements_t &right) {
        return left.pressure_received_us == right.pressure_received_us &&
            left.scale_received_us == right.scale_received_us &&
            left.pressure_sequence == right.pressure_sequence &&
            left.scale_generation == right.scale_generation &&
            left.scale_sequence == right.scale_sequence &&
            left.scale_flow_epoch == right.scale_flow_epoch &&
            same_auto_stop_handoff(left, right) &&
            left.filtered_pressure_mbar == right.filtered_pressure_mbar &&
            left.reported_flow_cg_s == right.reported_flow_cg_s &&
            left.pressure_valid == right.pressure_valid &&
            left.pressure_fresh == right.pressure_fresh &&
            left.scale_valid == right.scale_valid &&
            left.scale_flow_valid == right.scale_flow_valid &&
            left.machine_stop_observed == right.machine_stop_observed;
    }

    static bool same_auto_stop_handoff(
            const coffee_brew_pump_measurements_t &left,
            const coffee_brew_pump_measurements_t &right) {
        return left.auto_stop_owner_id == right.auto_stop_owner_id &&
            left.auto_stop_run_generation == right.auto_stop_run_generation &&
            left.auto_stop_lifecycle_epoch ==
                right.auto_stop_lifecycle_epoch &&
            left.auto_stop_admitted_us == right.auto_stop_admitted_us &&
            left.auto_stop_pending == right.auto_stop_pending &&
            left.auto_stop_complete == right.auto_stop_complete;
    }

    static bool same_shot_observation(
            const coffee_shot_live_summary_t &left,
            const coffee_shot_live_summary_t &right) {
        return same_shot_identity(left, right) &&
            left.scale_eligible == right.scale_eligible &&
            left.has_last_weight_delta == right.has_last_weight_delta &&
            (!left.has_last_weight_delta ||
             left.last_weight_delta_cg == right.last_weight_delta_cg);
    }

    static bool same_shot_identity(
            const coffee_shot_live_summary_t &left,
            const coffee_shot_live_summary_t &right) {
        return left.phase == right.phase &&
            left.has_machine_end == right.has_machine_end &&
            left.has_cup_onset == right.has_cup_onset &&
            left.scale_flow_epoch == right.scale_flow_epoch &&
            left.shot_scale_epoch == right.shot_scale_epoch &&
            left.cup_onset_epoch == right.cup_onset_epoch &&
            left.start_monotonic_us == right.start_monotonic_us &&
            left.machine_end_us == right.machine_end_us &&
            left.cup_onset_us == right.cup_onset_us &&
            strcmp(left.shot_id, right.shot_id) == 0 &&
            left.preinfusion.bloom_start_us ==
                right.preinfusion.bloom_start_us &&
            left.preinfusion.bloom_end_us ==
                right.preinfusion.bloom_end_us &&
            left.preinfusion.normal_brew_start_us ==
                right.preinfusion.normal_brew_start_us &&
            left.preinfusion.failure_reason ==
                right.preinfusion.failure_reason &&
            left.preinfusion.stop_request_failed ==
                right.preinfusion.stop_request_failed;
    }
};

#endif
