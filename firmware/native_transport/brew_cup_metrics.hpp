#pragma once

#include "shot_store.h"

#define COFFEE_SHOT_SCALE_PREBREW_CAPACITY 10
#define COFFEE_SHOT_SCALE_TAIL_WINDOW_CAPACITY 32

// Read-only view for telemetry and the bounded history of late samples.
struct BrewCupState {
    struct ScalePoint {
        uint64_t received_us;
        int32_t filtered_weight_cg;
        uint32_t generation;
    };
    uint8_t selected_scale_address_type_;
    uint8_t selected_scale_address_[6];
    uint8_t selected_scale_device_known_;
    uint8_t scale_stream_ready_;
    uint8_t scale_address_type_;
    uint8_t scale_address_[6];
    uint8_t scale_device_known_;
    uint8_t current_scale_eligible_;
    uint8_t scale_device_changed_;
    uint8_t scale_sample_seen_;
    uint64_t scale_device_change_us_;
    uint32_t scale_generation_;
    uint32_t previous_scale_generation_;
    uint8_t scale_generation_known_;
    uint64_t scale_generation_change_us_;
    ScalePoint prebrew_[COFFEE_SHOT_SCALE_PREBREW_CAPACITY];
    uint8_t prebrew_count_;
    uint8_t prebrew_invalidated_;
    ScalePoint tail_window_[COFFEE_SHOT_SCALE_TAIL_WINDOW_CAPACITY];
    uint8_t tail_window_count_;
    uint8_t tail_window_next_;
    uint8_t scale_baseline_valid_;
    uint8_t scale_onset_prefix_valid_;
    uint8_t scale_onset_confirmed_;
    uint8_t scale_complete_;
    uint8_t scale_seen_without_baseline_;
    uint8_t tail_active_;
    uint8_t tail_reason_;
    uint8_t onset_candidate_count_;
    uint8_t scale_last_generation_known_;
    uint32_t scale_quality_flags_;
    uint32_t shot_start_tare_id_ = 0;
    uint32_t scale_last_generation_;
    uint32_t scale_last_sequence_;
    uint64_t onset_candidate_start_us_;
    uint64_t onset_candidate_last_us_;
    uint64_t scale_last_sample_us_;
    int32_t scale_last_filtered_weight_cg_;
    int32_t scale_last_reported_flow_cg_s_;
    uint32_t scale_flow_epoch_;
    uint32_t scale_last_flow_epoch_;
    uint32_t scale_shot_epoch_;
    uint32_t scale_cup_onset_epoch_;
    uint8_t scale_last_reported_flow_valid_;
    uint64_t last_selected_scale_us_;
    uint8_t last_selected_scale_address_type_;
    uint8_t last_selected_scale_address_[6];
    uint64_t machine_end_us_;
    uint64_t tail_deadline_us_;
    coffee_shot_scale_metrics_t scale_metrics_;
    coffee_shot_start_t current_start_;
    coffee_shot_preinfusion_t current_preinfusion_;
    uint64_t current_recipe_identity_hash_;
    uint8_t active_;
};

// Single telemetry-task owner. An ordered input produces a bounded description
// of history events. Measurement never calls a queue or storage callback.
struct BrewCupMetrics : private BrewCupState {
    BrewCupMetrics() : BrewCupState{} {}
    struct Update {
        uint64_t metrics_us;
        uint8_t sample_quality;
        uint8_t tail_reason;
        bool record;
        bool generation_changed;
        bool device_changed;
    };

    void begin(const coffee_shot_start_t &start);
    void observe(const coffee_shot_scale_event_t &event, Update &update);
    void end(uint64_t at_us, uint8_t status);
    void close_tail(uint64_t at_us, uint8_t reason, bool stable);
    void invalidate_scale_derivation(const coffee_shot_scale_event_t &event);
    void reset();
    bool tail_active() const { return tail_active_; }
    void normal_start(uint64_t at_us);
    void preinfusion_update(const coffee_shot_preinfusion_t &preinfusion);
    void live_summary(coffee_shot_live_summary_t *summary) const;
    void stop_input_scale_sample(coffee_shot_stop_scale_sample_t *sample) const;
    coffee_shot_scale_metrics_t scale_metrics_snapshot(
        uint8_t tail_reason, bool has_tail_reason) const;
    const BrewCupState &state() const { return *this; }

private:
    void reset_scale_policy();
    void advance_scale_flow_epoch();
    void observe_prebrew_scale(const coffee_shot_scale_event_t &event);
    bool compute_scale_baseline(uint64_t at_us);
    void process_scale_sample(const coffee_shot_scale_event_t &event,
                              bool tail_sample, Update &update);
};
