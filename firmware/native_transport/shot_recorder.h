#ifndef COFFEE_SHOT_RECORDER_H
#define COFFEE_SHOT_RECORDER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "builtin_protocol.h"
#include "shot_store.h"
#include "transport_core.h"

#define COFFEE_SHOT_PENDING_OBSERVATIONS 32
// Keep late FIFO observations attributable across a bounded telemetry backlog.
#define COFFEE_SHOT_RECENT_SPANS 16
#define COFFEE_SHOT_PENDING_SCALE_EVENTS 64
#define COFFEE_SHOT_SCALE_PREBREW_CAPACITY 10
#define COFFEE_SHOT_SCALE_TAIL_WINDOW_CAPACITY 32
#define COFFEE_SHOT_THERMAL_PRE_CONTEXT_CAPACITY 32
#define COFFEE_SHOT_THERMAL_RECOVERY_US 90000000ULL

typedef bool (*coffee_shot_emit_fn)(void *context,
                                    coffee_shot_event_t *event,
                                    uint32_t *loss_generation);
typedef bool (*coffee_shot_start_fn)(void *context, uint64_t at_us,
                                     coffee_shot_start_t *start);

#define COFFEE_SHOT_PENDING_PRESSURE_EVENTS 32U

int64_t coffee_shot_start_utc_for_capture(int64_t wall_utc_us,
                                          uint64_t monotonic_at_wall_us,
                                          uint64_t event_at_us);

class CoffeeShotRecorder {
public:
    CoffeeShotRecorder();

    void configure(coffee_shot_emit_fn emit, void *emit_context,
                   coffee_shot_start_fn make_start, void *start_context);
    void native_request(uint64_t at_us, const char *provisional_shot_id = nullptr,
                        const coffee_shot_start_t *provisional_start = nullptr);
    void native_admission(uint64_t at_us);
    void native_start(uint64_t at_us);
    void native_normal_brew_start(uint64_t at_us);
    void profile_transition(const char *shot_id, uint64_t at_us,
                            const coffee_profile_trace_entry_t &entry);
    void native_stop(uint64_t at_us, uint8_t status,
                     uint8_t thermal_close_reason =
                         COFFEE_SHOT_THERMAL_CLOSE_NONE);
    void native_cancel(uint64_t at_us);
    // Close only the optional recovery segment; never changes main-shot state.
    void native_close_thermal_recovery(uint64_t at_us, uint8_t reason);
    // One-second aggregate supplied by the telemetry owner. The recorder
    // retains ready context and emits optional records through its existing
    // event handoff only for admitted native shots.
    void thermal_observation(
        const coffee_shot_thermal_observation_t &observation);
    // Receives the native parser's logical brew-running state, not a button level.
    void qualified_cycle(uint64_t at_us, float display_temperature_c,
                         float display_offset_c, bool machine_brew_running);
    void scale_event(const coffee_shot_scale_event_t &event);
    void pressure_event(const coffee_pressure_event_t &event);
    void preinfusion_update(const coffee_shot_preinfusion_t &preinfusion);
    void capture_output(const coffee_capture_record_t &record);
    void transport_gap(uint64_t at_us, uint32_t quality_flags);
    void stale_machine(uint64_t at_us);
    // Forget a provisional cleaning-trigger shot without a terminal event.
    bool discard_current(uint64_t at_us, uint64_t expected_start_us,
                         char *discarded_shot_id,
                         size_t discarded_shot_id_capacity);
    void acknowledge_loss(uint32_t generation);

    bool active() const { return active_; }
    bool owns_native_lifecycle(const char *id) const {
        return id != nullptr && *id != '\0' && (active_ ?
            strcmp(current_start_.id, id) == 0 :
            native_request_pending_ && strcmp(thermal_start_.id, id) == 0);
    }
    bool thermal_recording_active() const { return thermal_trace_active_ != 0; }
    bool thermal_recovery_active() const { return thermal_recovery_active_ != 0; }
    bool thermal_cup_onset(uint64_t *at_us) const;
    bool blocked() const { return blocked_; }
    uint8_t partial_cycles() const { return cycle_count_; }
    uint64_t last_closed_interval_us() const { return last_closed_end_us_; }
    uint32_t pending_scale_dropped() const { return pending_scale_dropped_; }
    uint32_t pending_scale_high_water() const { return pending_scale_high_water_; }
    uint32_t pending_scale_depth() const { return pending_scale_count_; }
    void advance_scale_watermark(uint64_t watermark_us);
    uint32_t pending_pressure_dropped() const {
        return pending_pressure_dropped_;
    }
    uint32_t pending_pressure_high_water() const {
        return pending_pressure_high_water_;
    }
    uint32_t pending_pressure_depth() const {
        return pending_pressure_count_;
    }
    void advance_pressure_watermark(uint64_t watermark_us);
    void live_summary(coffee_shot_live_summary_t *summary) const;
    void stop_input_scale_sample(
        coffee_shot_stop_scale_sample_t *sample) const;
    void uart_run_boundary(uint64_t at_us);

private:
    struct PendingObservation {
        uint64_t at_us;
        uint32_t quality_flags;
        uint8_t heater_on;
        uint8_t invalid;
    };
    struct RecentSpan {
        coffee_shot_start_t start;
        uint64_t end_us;
        uint64_t last_sequence;
        uint8_t status;
        uint8_t valid;
        uint8_t persistence_frozen;
        uint8_t scale_device_known;
        uint8_t scale_address_type;
        uint8_t scale_address[6];
        uint8_t scale_eligible;
        uint8_t scale_device_changed;
        uint8_t scale_generation_known;
        uint32_t scale_generation;
        uint32_t previous_scale_generation;
        uint64_t scale_device_change_us;
        uint64_t scale_generation_change_us;
        uint64_t machine_end_us;
        uint8_t tail_reason;
        uint32_t scale_quality_flags;
        coffee_shot_scale_metrics_t scale_metrics;
        uint8_t scale_onset_prefix_valid;
        uint8_t scale_onset_confirmed;
        uint8_t scale_complete;
        uint8_t scale_baseline_valid;
        uint8_t onset_candidate_count;
        uint64_t onset_candidate_start_us;
        uint64_t onset_candidate_last_us;
        uint64_t scale_last_sample_us;
        int32_t scale_last_filtered_weight_cg;
    };
    struct PendingScale {
        coffee_shot_scale_event_t event;
    };
    struct ScalePoint {
        uint64_t received_us;
        int32_t filtered_weight_cg;
        uint32_t generation;
    };
    struct PendingPressure {
        coffee_pressure_event_t event;
    };
    struct PendingThermalClose {
        coffee_shot_start_t start;
        uint32_t trace_index;
        uint64_t at_us;
        coffee_shot_thermal_sample_t sample;
        uint8_t valid;
    };

    bool deliver(coffee_shot_event_t *event, uint64_t *sequence);
    bool start_shot(uint64_t at_us);
    bool append_cycle(uint64_t at_us, float temperature_c,
                      float display_offset_c);
    bool close_interval(uint64_t at_us, bool partial);
    bool finish_shot(uint64_t at_us, uint8_t status,
                     uint8_t thermal_close_reason =
                         COFFEE_SHOT_THERMAL_CLOSE_NONE);
    bool emit_thermal(const coffee_shot_start_t &start,
                      uint64_t at_us,
                      coffee_shot_thermal_sample_t sample);
    void emit_thermal_pre_context(uint64_t at_us);
    void close_thermal(uint64_t at_us, uint8_t reason);
    void flush_thermal_closes();
    bool emit_current_quality(uint64_t at_us, uint32_t quality_flags);
    bool emit_span_quality(RecentSpan *span, uint64_t at_us,
                           uint32_t quality_flags);
    bool emit_scale_event(const coffee_shot_start_t &start,
                          uint64_t *sequence,
                          const coffee_shot_scale_event_t &event);
    bool emit_pressure_event(const coffee_shot_start_t &start,
                             uint64_t *sequence,
                             const coffee_pressure_event_t &event);
    void route_pressure_event(const coffee_pressure_event_t &event);
    bool insert_pending_pressure(const coffee_pressure_event_t &event);
    void flush_pending_pressure(uint64_t watermark_us);
    void route_scale_event(const coffee_shot_scale_event_t &event);
    void route_scale_loss_range(const coffee_shot_scale_event_t &event);
    void route_recent_scale_event(RecentSpan *span,
                                  const coffee_shot_scale_event_t &event);
    void process_recent_scale_sample(RecentSpan *span,
                                     const coffee_shot_scale_event_t &event);
    void emit_recent_scale_update(RecentSpan *span, uint64_t at_us);
    void observe_prebrew_scale(const coffee_shot_scale_event_t &event);
    bool compute_scale_baseline(uint64_t at_us);
    void process_scale_sample(const coffee_shot_scale_event_t &event,
                              bool tail_sample);
    void invalidate_scale_derivation(const coffee_shot_scale_event_t &event);
    void emit_scale_update(uint64_t at_us);
    void close_scale_tail(uint64_t at_us, uint8_t reason, bool stable);
    void capture_completed_summary(uint64_t at_us);
    void advance_scale_flow_epoch();
    coffee_shot_scale_metrics_t scale_metrics_snapshot(
        uint8_t tail_reason, bool has_tail_reason) const;
    void reset_scale_policy();
    bool insert_pending_scale(const coffee_shot_scale_event_t &event);
    void flush_pending_scale(uint64_t watermark_us);
    void record_scale_device_change(const coffee_shot_scale_event_t &event,
                                    const coffee_shot_start_t &start,
                                    uint64_t *sequence);
    void remember_current(uint64_t end_us, uint8_t status);
    void reset_interval(uint64_t next_start_us);
    void reset_output_parser();
    void output_failure(uint64_t at_us, uint32_t quality_flags);
    bool insert_pending(const PendingObservation &observation);
    bool collect_pending(uint64_t interval_start_us, uint64_t interval_end_us,
                         bool first_interval, uint32_t *heater_count,
                         uint32_t *heater_on, bool *heat_invalid,
                         uint32_t *quality_flags);
    RecentSpan *find_recent(uint64_t at_us);
    void route_late_quality(uint64_t at_us, uint32_t quality_flags);
    void report_all_heat_unknown(uint64_t at_us, uint32_t quality_flags);
    bool parse_output_frame(const uint8_t *frame, uint64_t at_us);
    void feed_output_bytes(const uint8_t *bytes, size_t length,
                           uint64_t chunk_at_us);

    coffee_shot_emit_fn emit_;
    void *emit_context_;
    coffee_shot_start_fn make_start_;
    void *start_context_;
    coffee_shot_start_t current_start_;
    coffee_shot_preinfusion_t current_preinfusion_;
    uint64_t current_recipe_identity_hash_;
    uint64_t current_sequence_;
    uint64_t sample_interval_start_us_;
    uint64_t last_closed_end_us_;
    uint64_t latest_cycle_us_;
    int64_t signed_temperature_sum_milli_c_;
    int64_t signed_display_offset_sum_milli_c_;
    uint8_t cycle_count_;
    uint8_t temperature_observations_;
    uint16_t sample_index_;
    uint8_t machine_state_known_;
    uint8_t machine_brew_running_;
    uint8_t owner_managed_;
    uint8_t native_request_pending_;
    uint64_t native_request_us_;
    uint64_t native_admission_us_;
    uint8_t current_terminal_status_;
    uint32_t thermal_trace_index_;
    uint32_t thermal_lost_;
    uint64_t thermal_recovery_deadline_us_;
    uint8_t thermal_trace_active_;
    uint8_t thermal_recovery_active_;
    uint8_t thermal_loading_active_;
    uint8_t thermal_context_emitted_;
    uint8_t thermal_request_context_frozen_;
    coffee_shot_start_t thermal_start_;
    coffee_shot_thermal_observation_t thermal_pre_context_[
        COFFEE_SHOT_THERMAL_PRE_CONTEXT_CAPACITY];
    uint8_t thermal_pre_context_head_;
    uint8_t thermal_pre_context_count_;
    PendingThermalClose thermal_closes_[2];
    uint8_t thermal_close_next_;
    uint8_t active_;
    uint8_t blocked_;
    uint8_t all_heat_unknown_;
    uint32_t current_quality_flags_;
    PendingObservation pending_[COFFEE_SHOT_PENDING_OBSERVATIONS];
    uint8_t pending_count_;
    RecentSpan recent_[COFFEE_SHOT_RECENT_SPANS];
    uint8_t recent_next_;
    PendingScale pending_scale_[COFFEE_SHOT_PENDING_SCALE_EVENTS];
    uint8_t pending_scale_count_;
    PendingPressure pending_pressure_[COFFEE_SHOT_PENDING_PRESSURE_EVENTS];
    uint8_t pending_pressure_count_;
    uint32_t pending_pressure_high_water_;
    uint32_t pending_pressure_dropped_;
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
    uint32_t pending_scale_high_water_;
    uint32_t pending_scale_dropped_;
    uint32_t pending_scale_unreported_;
    uint64_t pending_scale_drop_first_us_;
    uint64_t pending_scale_drop_last_us_;
    uint64_t last_machine_event_us_;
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
    uint8_t current_persistence_frozen_;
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
    coffee_shot_review_stats_t review_stats_;
    coffee_shot_completed_summary_t completed_summary_;
    uint32_t completed_sequence_;
    uint8_t output_bytes_[2U * COFFEE_BUILTIN_FRAME_LCC_COMMAND_LENGTH];
    uint64_t output_times_[2U * COFFEE_BUILTIN_FRAME_LCC_COMMAND_LENGTH];
    uint8_t output_length_;
    // Recorder is telemetry-owned (in PSRAM in production). The queue copies
    // each event before the emitter returns, so thermal sends reuse this slot.
    coffee_shot_event_t thermal_event_scratch_;
};

#endif
