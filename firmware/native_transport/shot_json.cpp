#include "coffee_text.h"
#include "shot_json.h"

#include <math.h>
#include <stdio.h>

namespace {

class Writer {
public:
    Writer(char *output, size_t capacity)
        : output_(output), capacity_(capacity), length_(0), okay_(
              output != nullptr && capacity != 0) {
        if (okay_) output_[0] = '\0';
    }

    void raw(const char *value) {
        if (!okay_ || value == nullptr) return;
        while (*value != '\0') put(*value++);
    }

    void character(char value) { put(value); }

    void string(const char *value) {
        if (value == nullptr) {
            raw("null");
            return;
        }
        put('"');
        for (const unsigned char *p =
                 reinterpret_cast<const unsigned char *>(value);
             *p != 0 && okay_; ++p) {
            if (*p == '"' || *p == '\\') {
                put('\\');
                put(static_cast<char>(*p));
            } else if (*p < 0x20) {
                static const char hex[] = "0123456789abcdef";
                put('\\'); put('u'); put('0'); put('0');
                put(hex[*p >> 4]); put(hex[*p & 0x0f]);
            } else {
                put(static_cast<char>(*p));
            }
        }
        put('"');
    }

    void unsigned_number(uint64_t value) {
        char buffer[24];
        coffee_text_u64(buffer, sizeof(buffer), value, 0);
        raw(buffer);
    }

    void signed_number(int64_t value) {
        char buffer[24];
        coffee_text_i64(buffer, sizeof(buffer), value);
        raw(buffer);
    }

    void real_number(float value) {
        if (!isfinite(value)) {
            raw("null");
            return;
        }
        char buffer[32];
        snprintf(buffer, sizeof(buffer), "%.6g", static_cast<double>(value));
        raw(buffer);
    }

    void boolean(bool value) { raw(value ? "true" : "false"); }

    size_t finish() const { return okay_ ? length_ : 0; }

private:
    void put(char value) {
        if (!okay_) return;
        if (length_ + 1 >= capacity_) {
            okay_ = false;
            return;
        }
        output_[length_++] = value;
        output_[length_] = '\0';
    }

    char *output_;
    size_t capacity_;
    size_t length_;
    bool okay_;
};

const char *shot_status(uint8_t status) {
    switch (status) {
        case COFFEE_SHOT_ACTIVE: return "active";
        case COFFEE_SHOT_COMPLETE: return "complete";
        case COFFEE_SHOT_INCOMPLETE: return "incomplete";
        case COFFEE_SHOT_INTERRUPTED: return "interrupted";
        default: return "unknown";
    }
}

const char *scale_reason(uint8_t reason) {
    switch (reason) {
        case COFFEE_SHOT_SCALE_REASON_MALFORMED: return "malformed";
        case COFFEE_SHOT_SCALE_REASON_STALE_GENERATION: return "stale_generation";
        case COFFEE_SHOT_SCALE_REASON_HANDOFF_LOSS: return "handoff_loss";
        case COFFEE_SHOT_SCALE_REASON_CALLBACK_LOSS: return "callback_loss";
        case COFFEE_SHOT_SCALE_REASON_DISCONNECT: return "disconnect";
        case COFFEE_SHOT_SCALE_REASON_HOST_FAILURE: return "host_failure";
        case COFFEE_SHOT_SCALE_REASON_DEVICE_SELECTION: return "device_selection";
        case COFFEE_SHOT_SCALE_REASON_TARE_REQUEST: return "tare_request";
        case COFFEE_SHOT_SCALE_REASON_TARE_SUBMITTED: return "tare_submitted";
        case COFFEE_SHOT_SCALE_REASON_TARE_TRANSPORT_COMPLETE:
            return "tare_transport_complete";
        case COFFEE_SHOT_SCALE_REASON_TARE_VERIFIED: return "tare_verified";
        case COFFEE_SHOT_SCALE_REASON_TARE_UNKNOWN: return "tare_unknown";
        case COFFEE_SHOT_SCALE_REASON_INGRESS_LOSS: return "ingress_loss";
        case COFFEE_SHOT_SCALE_REASON_DISCONTINUITY: return "discontinuity";
        case COFFEE_SHOT_SCALE_REASON_GAP: return "gap";
        case COFFEE_SHOT_SCALE_REASON_GENERATION_CHANGE:
            return "generation_change";
        case COFFEE_SHOT_SCALE_REASON_STREAM_READY: return "stream_ready";
        default: return "unknown";
    }
}

const char *scale_tail_reason(uint8_t reason) {
    switch (reason) {
        case COFFEE_SHOT_SCALE_TAIL_NONE: return "none";
        case COFFEE_SHOT_SCALE_TAIL_NO_STREAM: return "no_stream";
        case COFFEE_SHOT_SCALE_TAIL_OPEN: return "open";
        case COFFEE_SHOT_SCALE_TAIL_STABLE: return "stable";
        case COFFEE_SHOT_SCALE_TAIL_TIMEOUT: return "timeout";
        case COFFEE_SHOT_SCALE_TAIL_NEW_BREW: return "new_brew";
        case COFFEE_SHOT_SCALE_TAIL_MACHINE_INTERRUPTED:
            return "machine_interrupted";
        case COFFEE_SHOT_SCALE_TAIL_REBOOT: return "reboot";
        case COFFEE_SHOT_SCALE_TAIL_STORAGE_LOSS: return "storage_loss";
        default: return "unknown";
    }
}

void scale_address(Writer *writer, const uint8_t address[6]) {
    static const char hex[] = "0123456789abcdef";
    char text[18];
    for (size_t i = 0; i < 6; ++i) {
        const uint8_t byte = address[5 - i];
        text[i * 3] = hex[byte >> 4];
        text[i * 3 + 1] = hex[byte & 0x0f];
        if (i != 5) text[i * 3 + 2] = ':';
    }
    text[17] = '\0';
    writer->string(text);
}

void recipe_value(Writer *writer, const coffee_shot_recipe_t &recipe) {
    writer->raw("{\"id\":"); writer->string(recipe.id);
    writer->raw(",\"revision\":"); writer->unsigned_number(recipe.revision);
    writer->raw(",\"name\":"); writer->string(recipe.name);
    writer->raw(",\"coffee_kind\":");
    writer->string(recipe.coffee_kind[0] == '\0' ? nullptr : recipe.coffee_kind);
    writer->raw(",\"coffee_beans\":");
    writer->string(recipe.coffee_beans[0] == '\0' ? nullptr : recipe.coffee_beans);
    writer->raw(",\"coffee_weight_g\":");
    if (recipe.coffee_weight_g > 0.0f) writer->real_number(recipe.coffee_weight_g);
    else writer->raw("null");
    writer->raw(",\"grind_number\":");
    if (recipe.grind_number != 0) writer->unsigned_number(recipe.grind_number);
    else writer->raw("null");
    writer->raw(",\"grind_letter\":");
    if (recipe.grind_letter != '\0') {
        char letter[2] = {recipe.grind_letter, '\0'};
        writer->string(letter);
    } else writer->raw("null");
    writer->raw(",\"target_time_s\":");
    if (recipe.target_time_s > 0.0f) writer->real_number(recipe.target_time_s);
    else writer->raw("null");
    writer->raw(",\"target_output_g\":");
    if (recipe.target_output_g > 0.0f) writer->real_number(recipe.target_output_g);
    else writer->raw("null");
    writer->raw(",\"target_temperature_c\":");
    if (recipe.target_temperature_c > 0.0f)
        writer->real_number(recipe.target_temperature_c);
    else writer->raw("null");
    writer->raw(",\"pump_strength_percent\":");
    writer->unsigned_number(recipe.pump_strength_percent);
    writer->raw(",\"preinfusion_enabled\":");
    writer->boolean(recipe.preinfusion_enabled != 0);
    writer->raw(",\"preinfusion_start_percent\":");
    writer->unsigned_number(recipe.preinfusion_start_percent);
    writer->raw(",\"preinfusion_target_pressure_mbar\":");
    writer->unsigned_number(recipe.preinfusion_target_pressure_mbar);
    writer->raw(",\"bloom_duration_s\":");
    writer->real_number(recipe.bloom_duration_s);
    writer->raw(",\"pressurized_bloom_duration_s\":");
    writer->real_number(recipe.pressurized_bloom_duration_s);
    writer->raw(",\"is_unspecified\":"); writer->boolean(recipe.is_unspecified != 0);
    writer->raw(",\"archived\":"); writer->boolean(recipe.archived != 0);
    if (recipe.profile_kind != COFFEE_RECIPE_VICTORIA) {
        writer->raw(",\"profile_kind\":");
        writer->string(recipe.profile_kind == COFFEE_RECIPE_STAGES ? "stages" : "draft");
        writer->raw(",\"stage_count\":"); writer->unsigned_number(recipe.stage_count);
    }
    writer->character('}');
}

void page_start(Writer *writer, uint32_t offset, uint32_t next, bool eof) {
    writer->raw("{\"offset\":"); writer->unsigned_number(offset);
    writer->raw(",\"next_offset\":"); writer->unsigned_number(next);
    writer->raw(",\"eof\":"); writer->boolean(eof);
    writer->raw(",\"items\":[");
}

void page_end(Writer *writer) { writer->raw("]}"); }

void sample_page_items(Writer *writer,
                       const coffee_shot_sample_page_t *page,
                       uint16_t count) {
    for (uint16_t i = 0; i < count; ++i) {
        const coffee_shot_sample_t &sample = page->samples[i];
        if (i != 0) writer->character(',');
        writer->raw("{\"sample_index\":"); writer->unsigned_number(sample.index);
        writer->raw(",\"interval_start_us\":"); writer->unsigned_number(sample.start_us);
        writer->raw(",\"interval_end_us\":"); writer->unsigned_number(sample.end_us);
        writer->raw(",\"cycle_count\":"); writer->unsigned_number(sample.cycle_count);
        writer->raw(",\"temperature_mean_c\":");
        if (sample.temperature_valid) writer->real_number(sample.temperature_mean_c);
        else writer->raw("null");
        writer->raw(",\"display_offset_c\":");
        if (sample.display_offset_valid) writer->real_number(sample.display_offset_c);
        else writer->raw("null");
        writer->raw(",\"temperature_observations\":");
        writer->unsigned_number(sample.temperature_observations);
        writer->raw(",\"heat_percent\":");
        if (sample.heat_valid) writer->real_number(sample.heater_percent);
        else writer->raw("null");
        writer->raw(",\"heater_observations\":");
        writer->unsigned_number(sample.heater_observations);
        writer->raw(",\"pump_strength_percent\":");
        if (sample.pump_strength_percent_valid &&
            sample.pump_strength_percent <= 100U)
            writer->unsigned_number(sample.pump_strength_percent);
        else
            writer->raw("null");
        writer->raw(",\"quality_flags\":"); writer->unsigned_number(sample.quality_flags);
        writer->character('}');
    }
}

void sample_page_columns_items(Writer *writer,
                               const coffee_shot_sample_page_t *page,
                               uint16_t count) {
    for (uint16_t i = 0; i < count; ++i) {
        const coffee_shot_sample_t &sample = page->samples[i];
        if (i != 0) writer->character(',');
        writer->character('[');
        writer->unsigned_number(sample.index);
        writer->character(','); writer->unsigned_number(sample.start_us);
        writer->character(','); writer->unsigned_number(sample.end_us);
        writer->character(','); writer->unsigned_number(sample.cycle_count);
        writer->character(',');
        if (sample.temperature_valid) writer->real_number(sample.temperature_mean_c);
        else writer->raw("null");
        writer->character(',');
        if (sample.display_offset_valid) writer->real_number(sample.display_offset_c);
        else writer->raw("null");
        writer->character(','); writer->unsigned_number(sample.temperature_observations);
        writer->character(',');
        if (sample.heat_valid) writer->real_number(sample.heater_percent);
        else writer->raw("null");
        writer->character(','); writer->unsigned_number(sample.heater_observations);
        writer->character(',');
        if (sample.pump_strength_percent_valid &&
            sample.pump_strength_percent <= 100U)
            writer->unsigned_number(sample.pump_strength_percent);
        else
            writer->raw("null");
        writer->character(','); writer->unsigned_number(sample.quality_flags);
        writer->character(']');
    }
}

void thermal_sample_page_columns_items(Writer *writer,
                                       const coffee_shot_sample_page_t *page,
                                       uint16_t count) {
    for (uint16_t i = 0; i < count; ++i) {
        const coffee_shot_thermal_record_t &record =
            page->thermal_samples[i];
        const coffee_shot_thermal_sample_t &sample = record.sample;
        if (i != 0) writer->character(',');
        writer->character('[');
        writer->unsigned_number(record.trace_index);
        writer->character(','); writer->unsigned_number(record.at_us);
        writer->character(','); writer->unsigned_number(sample.phase);
        writer->character(','); writer->unsigned_number(sample.close_reason);
        writer->character(','); writer->unsigned_number(sample.lost_before);
        writer->character(',');
        if (sample.sensor_temperature_valid)
            writer->signed_number(sample.sensor_temperature_milli_c);
        else writer->raw("null");
        writer->character(',');
        if (sample.display_offset_valid)
            writer->signed_number(sample.display_offset_milli_c);
        else writer->raw("null");
        writer->character(',');
        if (sample.heater_request_valid)
            writer->signed_number(sample.heater_request_permille);
        else writer->raw("null");
        writer->character(',');
        if (sample.heater_actual_valid)
            writer->signed_number(sample.heater_actual_permille);
        else writer->raw("null");
        writer->character(','); writer->unsigned_number(sample.heater_owner_id);
        writer->character(','); writer->unsigned_number(sample.pump_on);
        writer->character(','); writer->unsigned_number(sample.valve_on);
        writer->character(','); writer->unsigned_number(sample.path_owner_id);
        writer->character(',');
        if (sample.reported_output_flow_valid)
            writer->signed_number(sample.reported_output_flow_cg_s);
        else writer->raw("null");
        writer->character(',');
        if (sample.reported_output_flow_valid)
            writer->unsigned_number(sample.reported_output_flow_at_us);
        else writer->raw("null");
        writer->character(',');
        writer->unsigned_number(sample.reported_output_flow_source);
        writer->character(',');
        if (sample.pump_inlet_estimate_valid)
            writer->signed_number(sample.pump_inlet_estimate_milli_g_s);
        else writer->raw("null");
        writer->character(',');
        if (sample.pump_inlet_estimate_valid)
            writer->unsigned_number(sample.pump_inlet_estimate_at_us);
        else writer->raw("null");
        writer->character(',');
        writer->unsigned_number(sample.pump_inlet_estimate_source);
        writer->character(',');
        if (sample.water_load_valid)
            writer->signed_number(sample.water_load_milli_g_s);
        else writer->raw("null");
        writer->character(','); writer->unsigned_number(sample.water_load_source);
        writer->character(']');
    }
}

void shot_summary(Writer *writer, const coffee_shot_record_t &record) {
    writer->raw("{\"id\":"); writer->string(record.identity.id);
    writer->raw(",\"recipe_id\":"); writer->string(record.identity.recipe_id);
    writer->raw(",\"recipe_revision\":");
    writer->unsigned_number(record.identity.recipe_revision);
    writer->raw(",\"start_monotonic_us\":");
    writer->unsigned_number(record.start_monotonic_us);
    writer->raw(",\"requested_monotonic_us\":");
    if (record.identity.requested_monotonic_us != 0)
        writer->unsigned_number(record.identity.requested_monotonic_us);
    else
        writer->raw("null");
    writer->raw(",\"admission_monotonic_us\":");
    if (record.identity.admission_monotonic_us != 0)
        writer->unsigned_number(record.identity.admission_monotonic_us);
    else
        writer->raw("null");
    writer->raw(",\"start_utc_us\":");
    if (record.has_start_utc) writer->signed_number(record.start_utc_us);
    else writer->raw("null");
    writer->raw(",\"end_monotonic_us\":");
    if (record.has_end) writer->unsigned_number(record.end_monotonic_us);
    else writer->raw("null");
    writer->raw(",\"status\":"); writer->string(shot_status(record.status));
    writer->raw(",\"quality_flags\":"); writer->unsigned_number(record.quality_flags);
    writer->character('}');
}

void shot_detail(Writer *writer, const coffee_shot_record_t &record) {
    writer->raw("{\"id\":"); writer->string(record.identity.id);
    writer->raw(",\"recipe_id\":"); writer->string(record.identity.recipe_id);
    writer->raw(",\"recipe_revision\":");
    writer->unsigned_number(record.identity.recipe_revision);
    writer->raw(",\"recipe\":"); recipe_value(writer, record.recipe);
    writer->raw(",\"runtime_id\":"); writer->string(record.identity.runtime_id);
    writer->raw(",\"firmware_revision\":");
    writer->string(record.identity.firmware_revision);
    writer->raw(",\"profile_revision\":");
    writer->string(record.identity.profile_revision);
    writer->raw(",\"start_monotonic_us\":");
    writer->unsigned_number(record.start_monotonic_us);
    writer->raw(",\"requested_monotonic_us\":");
    if (record.identity.requested_monotonic_us != 0)
        writer->unsigned_number(record.identity.requested_monotonic_us);
    else
        writer->raw("null");
    writer->raw(",\"admission_monotonic_us\":");
    if (record.identity.admission_monotonic_us != 0)
        writer->unsigned_number(record.identity.admission_monotonic_us);
    else
        writer->raw("null");
    writer->raw(",\"start_utc_us\":");
    if (record.has_start_utc) writer->signed_number(record.start_utc_us);
    else writer->raw("null");
    writer->raw(",\"end_monotonic_us\":");
    if (record.has_end) writer->unsigned_number(record.end_monotonic_us);
    else writer->raw("null");
    writer->raw(",\"status\":"); writer->string(shot_status(record.status));
    writer->raw(",\"quality_flags\":"); writer->unsigned_number(record.quality_flags);
    writer->raw(",\"stop_reason\":");
    if (record.stop_reason[0]) writer->string(record.stop_reason);
    else writer->raw("null");
    writer->raw(",\"metric_definition_revision\":");
    writer->unsigned_number(record.identity.metric_definition_revision);
    writer->raw(",\"scale_quality_flags\":");
    writer->unsigned_number(record.scale_quality_flags);
    writer->raw(",\"scale_policy_revision\":");
    if (record.has_scale_policy_revision)
        writer->unsigned_number(record.scale_policy_revision);
    else writer->raw("null");
    writer->raw(",\"scale_baseline_weight_cg\":");
    if (record.has_scale_baseline)
        writer->signed_number(record.scale_baseline_weight_cg);
    else writer->raw("null");
    writer->raw(",\"scale_baseline_start_us\":");
    if (record.has_scale_baseline)
        writer->unsigned_number(record.scale_baseline_start_us);
    else writer->raw("null");
    writer->raw(",\"scale_baseline_end_us\":");
    if (record.has_scale_baseline)
        writer->unsigned_number(record.scale_baseline_end_us);
    else writer->raw("null");
    writer->raw(",\"cup_onset_us\":");
    if (record.has_cup_onset) writer->unsigned_number(record.cup_onset_us);
    else writer->raw("null");
    writer->raw(",\"scale_tail_end_us\":");
    if (record.has_scale_tail_end)
        writer->unsigned_number(record.scale_tail_end_us);
    else writer->raw("null");
    writer->raw(",\"scale_tail_reason\":");
    if (record.has_scale_tail_reason)
        writer->string(scale_tail_reason(record.scale_tail_reason));
    else writer->raw("null");
    writer->raw(",\"last_weight_delta_cg\":");
    if (record.has_last_weight_delta)
        writer->signed_number(record.last_weight_delta_cg);
    else writer->raw("null");
    writer->raw(",\"final_yield_cg\":");
    if (record.has_final_yield) writer->signed_number(record.final_yield_cg);
    else writer->raw("null");
    writer->raw(",\"cup_duration_us\":");
    if (record.has_cup_duration) writer->unsigned_number(record.cup_duration_us);
    else writer->raw("null");
    writer->raw(",\"bloom_start_us\":");
    if (record.preinfusion.has_bloom_start_us)
        writer->unsigned_number(record.preinfusion.bloom_start_us);
    else writer->raw("null");
    writer->raw(",\"bloom_end_us\":");
    if (record.preinfusion.has_bloom_end_us)
        writer->unsigned_number(record.preinfusion.bloom_end_us);
    else writer->raw("null");
    writer->raw(",\"normal_brew_start_us\":");
    if (record.preinfusion.has_normal_brew_start_us)
        writer->unsigned_number(record.preinfusion.normal_brew_start_us);
    else writer->raw("null");
    writer->raw(",\"preinfusion_failure_reason\":");
    switch (record.preinfusion.failure_reason) {
        case COFFEE_SHOT_PREINFUSION_FAILURE_PRESSURE_UNAVAILABLE:
            writer->string("pressure_unavailable"); break;
        case COFFEE_SHOT_PREINFUSION_FAILURE_PRESSURE_TIMEOUT:
            writer->string("pressure_timeout"); break;
        case COFFEE_SHOT_PREINFUSION_FAILURE_STOP_REQUEST:
            writer->string("stop_request_failed"); break;
        case COFFEE_SHOT_PREINFUSION_FAILURE_CONTROL_CONFLICT:
            writer->string("control_owner_conflict"); break;
        default:
            writer->raw("null"); break;
    }
    writer->raw(",\"preinfusion_stop_request_failed\":");
    writer->boolean(record.preinfusion.stop_request_failed != 0);
    if (record.recipe.profile_kind == COFFEE_RECIPE_STAGES) {
        static const char *const objectives[] = {"off", "drive", "water_flow", "pressure", "time"};
        static const char *const target_units[] = {
            "", "percent", "estimated_inlet_mL/s", "bar", "cup_g/s"};
        static const char *const reasons[] = {
            "unknown", "entered", "stage_exit", "whole_shot_exit", "predictive_yield", "pump_on"};
        writer->raw(",\"stage_trace\":[");
        for (uint8_t i = 0; i < record.profile_trace_count; ++i) {
            const auto &entry = record.profile_trace[i];
            if (i) writer->character(',');
            writer->raw("{\"stage\":"); writer->unsigned_number(entry.stage);
            writer->raw(",\"elapsed_ms\":"); writer->unsigned_number(entry.elapsed_ms);
            writer->raw(",\"pump\":"); writer->string(entry.pump < 5 ? objectives[entry.pump] : nullptr);
            writer->raw(",\"target\":");
            if (isfinite(entry.target)) writer->real_number(entry.target);
            else writer->raw("null");
            writer->raw(",\"target_unit\":");
            writer->string(entry.pump < 5 ? target_units[entry.pump] : nullptr);
            writer->raw(",\"estimated_water_ml\":"); writer->real_number(entry.water_ml);
            writer->raw(",\"reason\":"); writer->string(entry.reason < sizeof(reasons) / sizeof(reasons[0]) ? reasons[entry.reason] : nullptr);
            if (entry.reason == COFFEE_PROFILE_TRACE_STAGE_EXIT ||
                entry.reason == COFFEE_PROFILE_TRACE_GLOBAL_EXIT) {
                writer->raw(",\"rule\":"); writer->unsigned_number(entry.rule);
                writer->raw(",\"action\":"); writer->unsigned_number(entry.action);
            }
            writer->character('}');
        }
        writer->character(']');
    }
    writer->character('}');
}

void scale_event_items(Writer *writer,
                       const coffee_shot_scale_page_t *page,
                       uint16_t count) {
    for (uint16_t i = 0; i < count; ++i) {
        const coffee_shot_scale_record_t &record = page->events[i];
        const coffee_shot_scale_event_t &event = record.event;
        if (i != 0) writer->character(',');
        writer->raw("{\"event_sequence\":");
        writer->unsigned_number(record.event_sequence);
        writer->raw(",\"kind\":");
        writer->string(event.kind == COFFEE_SHOT_SCALE_SAMPLE ? "sample" : "quality");
        writer->raw(",\"received_us\":");
        writer->unsigned_number(event.received_us);
        writer->raw(",\"connection_generation\":");
        writer->unsigned_number(event.generation);
        writer->raw(",\"scale_sequence\":");
        writer->unsigned_number(event.scale_sequence);
        writer->raw(",\"address_type\":");
        writer->unsigned_number(event.address_type);
        writer->raw(",\"address\":");
        scale_address(writer, event.address);
        writer->raw(",\"quality_flags\":");
        writer->unsigned_number(event.quality_flags);
        writer->raw(",\"loss_first_received_us\":");
        if (event.loss_first_us != 0)
            writer->unsigned_number(event.loss_first_us);
        else
            writer->raw("null");
        writer->raw(",\"loss_last_received_us\":");
        if (event.loss_last_us != 0)
            writer->unsigned_number(event.loss_last_us);
        else
            writer->raw("null");
        if (event.kind == COFFEE_SHOT_SCALE_SAMPLE) {
            writer->raw(",\"weight_cg\":");
            writer->signed_number(event.weight_cg);
            writer->raw(",\"filtered_weight_cg\":");
            writer->signed_number(event.filtered_weight_cg);
            writer->raw(",\"reported_flow_cg_s\":");
            writer->signed_number(event.reported_flow_cg_s);
            writer->raw(",\"scale_timer_ms\":");
            writer->unsigned_number(event.scale_timer_ms);
            writer->raw(",\"display_unit_code\":");
            writer->unsigned_number(event.display_unit_code);
            writer->raw(",\"battery_percent\":");
            writer->unsigned_number(event.battery_percent);
            writer->raw(",\"smoothing\":");
            writer->unsigned_number(event.smoothing);
            writer->raw(",\"raw_byte_18\":");
            writer->unsigned_number(event.raw_byte_18);
        } else {
            writer->raw(",\"reason\":");
            writer->string(scale_reason(event.reason));
            writer->raw(",\"count\":");
            writer->unsigned_number(event.count);
            writer->raw(",\"request_id\":");
            writer->unsigned_number(event.request_id);
            writer->raw(",\"detail_status\":");
            writer->signed_number(event.detail_status);
        }
        writer->character('}');
    }
}

void scale_event_columns_items(Writer *writer,
                               const coffee_shot_scale_page_t *page,
                               uint16_t count) {
    for (uint16_t i = 0; i < count; ++i) {
        const coffee_shot_scale_record_t &record = page->events[i];
        const coffee_shot_scale_event_t &event = record.event;
        if (i != 0) writer->character(',');
        writer->character('[');
        writer->string(event.kind == COFFEE_SHOT_SCALE_SAMPLE ?
                       "sample" : "quality");
        writer->character(','); writer->unsigned_number(record.event_sequence);
        writer->character(','); writer->unsigned_number(event.received_us);
        writer->character(','); writer->unsigned_number(event.generation);
        writer->character(','); writer->unsigned_number(event.scale_sequence);
        writer->character(','); writer->unsigned_number(event.address_type);
        writer->character(','); scale_address(writer, event.address);
        writer->character(','); writer->unsigned_number(event.quality_flags);
        writer->character(',');
        if (event.loss_first_us != 0) writer->unsigned_number(event.loss_first_us);
        else writer->raw("null");
        writer->character(',');
        if (event.loss_last_us != 0) writer->unsigned_number(event.loss_last_us);
        else writer->raw("null");
        if (event.kind == COFFEE_SHOT_SCALE_SAMPLE) {
            writer->character(','); writer->signed_number(event.weight_cg);
            writer->character(','); writer->signed_number(event.filtered_weight_cg);
            writer->character(','); writer->signed_number(event.reported_flow_cg_s);
            writer->character(','); writer->unsigned_number(event.scale_timer_ms);
            writer->character(','); writer->unsigned_number(event.display_unit_code);
            writer->character(','); writer->unsigned_number(event.battery_percent);
            writer->character(','); writer->unsigned_number(event.smoothing);
            writer->character(','); writer->unsigned_number(event.raw_byte_18);
        } else {
            writer->character(','); writer->string(scale_reason(event.reason));
            writer->character(','); writer->unsigned_number(event.count);
            writer->character(','); writer->unsigned_number(event.request_id);
            writer->character(','); writer->signed_number(event.detail_status);
        }
        writer->character(']');
    }
}

const char *pressure_reason(uint8_t reason) {
    switch (reason) {
        case COFFEE_PRESSURE_REASON_I2C_ERROR: return "i2c_error";
        case COFFEE_PRESSURE_REASON_CONVERSION_TIMEOUT:
            return "conversion_timeout";
        case COFFEE_PRESSURE_REASON_BUS_SUSPENDED: return "bus_suspended";
        case COFFEE_PRESSURE_REASON_BUS_RESUMED: return "bus_resumed";
        case COFFEE_PRESSURE_REASON_INGRESS_LOSS: return "ingress_loss";
        case COFFEE_PRESSURE_REASON_RECORDER_OVERFLOW:
            return "recorder_overflow";
        default: return "unknown";
    }
}

void pressure_event_items(Writer *writer,
                         const coffee_shot_pressure_page_t *page,
                         uint16_t count) {
    for (uint16_t i = 0; i < count; ++i) {
        const coffee_shot_pressure_record_t &record = page->events[i];
        const coffee_pressure_event_t &event = record.event;
        if (i != 0) writer->character(',');
        writer->raw("{\"event_sequence\":");
        writer->unsigned_number(record.event_sequence);
        writer->raw(",\"kind\":");
        writer->string(event.kind == COFFEE_PRESSURE_EVENT_SAMPLE ?
                       "sample" : "quality");
        writer->raw(",\"received_us\":");
        writer->unsigned_number(event.received_us);
        writer->raw(",\"generation\":");
        writer->unsigned_number(event.generation);
        writer->raw(",\"sequence\":");
        writer->unsigned_number(event.sequence);
        writer->raw(",\"quality_flags\":");
        writer->unsigned_number(event.quality_flags);
        writer->raw(",\"has_sample\":");
        writer->boolean(event.has_sample != 0);
        writer->raw(",\"pressure_valid\":");
        writer->boolean(event.pressure_valid != 0);
        writer->raw(",\"adc_code\":");
        if (event.has_sample) writer->signed_number(event.adc_code);
        else writer->raw("null");
        writer->raw(",\"sensor_voltage_uv\":");
        if (event.has_sample) writer->signed_number(event.sensor_voltage_uv);
        else writer->raw("null");
        writer->raw(",\"raw_pressure_millibar\":");
        if (event.has_sample)
            writer->signed_number(event.raw_pressure_millibar);
        else writer->raw("null");
        writer->raw(",\"filtered_pressure_millibar\":");
        if (event.has_filtered_pressure)
            writer->signed_number(event.filtered_pressure_millibar);
        else writer->raw("null");
        writer->raw(",\"has_filtered_pressure\":");
        writer->boolean(event.has_filtered_pressure != 0);
        writer->raw(",\"calibration_version\":");
        writer->unsigned_number(event.calibration_version);
        writer->raw(",\"reason\":");
        if (event.reason != COFFEE_PRESSURE_REASON_NONE)
            writer->string(pressure_reason(event.reason));
        else if ((event.quality_flags &
                  COFFEE_PRESSURE_QUALITY_OUT_OF_RANGE) != 0)
            writer->string("out_of_range");
        else
            writer->raw("null");
        writer->raw(",\"count\":");
        writer->unsigned_number(event.count);
        writer->raw(",\"loss_first_received_us\":");
        if (event.loss_first_us != 0)
            writer->unsigned_number(event.loss_first_us);
        else
            writer->raw("null");
        writer->raw(",\"loss_last_received_us\":");
        if (event.loss_last_us != 0)
            writer->unsigned_number(event.loss_last_us);
        else
            writer->raw("null");
        writer->character('}');
    }
}

void pressure_event_columns_items(Writer *writer,
    const coffee_shot_pressure_page_t *page, uint16_t count) {
    for (uint16_t i = 0; i < count; ++i) {
        const coffee_shot_pressure_record_t &record = page->events[i];
        const coffee_pressure_event_t &event = record.event;
        if (i != 0) writer->character(',');
        writer->character('[');
        writer->string(event.kind == COFFEE_PRESSURE_EVENT_SAMPLE ?
                       "sample" : "quality");
        writer->character(','); writer->unsigned_number(record.event_sequence);
        writer->character(','); writer->unsigned_number(event.received_us);
        writer->character(','); writer->unsigned_number(event.generation);
        writer->character(','); writer->unsigned_number(event.sequence);
        writer->character(','); writer->unsigned_number(event.quality_flags);
        if (event.kind == COFFEE_PRESSURE_EVENT_SAMPLE) {
            writer->character(','); writer->boolean(event.pressure_valid != 0);
            writer->character(','); writer->signed_number(event.adc_code);
            writer->character(','); writer->signed_number(event.sensor_voltage_uv);
            writer->character(','); writer->signed_number(event.raw_pressure_millibar);
            writer->character(',');
            if (event.has_filtered_pressure)
                writer->signed_number(event.filtered_pressure_millibar);
            else writer->raw("null");
            writer->character(','); writer->unsigned_number(event.calibration_version);
            writer->character(','); writer->boolean(event.has_filtered_pressure != 0);
        } else {
            writer->character(','); writer->string(pressure_reason(event.reason));
            writer->character(','); writer->unsigned_number(event.count);
            writer->character(',');
            if (event.loss_first_us != 0)
                writer->unsigned_number(event.loss_first_us);
            else writer->raw("null");
            writer->character(',');
            if (event.loss_last_us != 0)
                writer->unsigned_number(event.loss_last_us);
            else writer->raw("null");
            writer->character(','); writer->unsigned_number(event.calibration_version);
        }
        writer->character(']');
    }
}

}  // namespace

size_t coffee_shot_json_recipe(const coffee_shot_recipe_t *recipe,
                               char *output, size_t capacity) {
    if (recipe == nullptr) return 0;
    Writer writer(output, capacity);
    recipe_value(&writer, *recipe);
    return writer.finish();
}

size_t coffee_shot_json_recipe_page(const coffee_shot_recipe_page_t *page,
                                    uint32_t offset, char *output,
                                    size_t capacity) {
    if (page == nullptr) return 0;
    Writer writer(output, capacity);
    page_start(&writer, offset, page->next_offset, page->eof != 0);
    for (uint16_t i = 0; i < page->count; ++i) {
        if (i != 0) writer.character(',');
        recipe_value(&writer, page->recipes[i]);
    }
    page_end(&writer);
    return writer.finish();
}

size_t coffee_shot_json_recipe_page_bounded(
    const coffee_shot_recipe_page_t *page, uint32_t offset, char *output,
    size_t capacity, uint32_t *next_offset, uint8_t *eof) {
    if (page == nullptr || output == nullptr || next_offset == nullptr ||
        eof == nullptr) return 0;
    uint16_t count = page->count;
    while (true) {
        if (offset > UINT32_MAX - count) return 0;
        const bool truncated = count < page->count;
        const uint32_t next = offset + count;
        const bool at_eof = !truncated && page->eof != 0;
        Writer writer(output, capacity);
        page_start(&writer, offset, next, at_eof);
        for (uint16_t i = 0; i < count; ++i) {
            if (i != 0) writer.character(',');
            recipe_value(&writer, page->recipes[i]);
        }
        page_end(&writer);
        const size_t length = writer.finish();
        if (length != 0) {
            *next_offset = next;
            *eof = at_eof ? 1 : 0;
            return length;
        }
        if (count == 0) return 0;
        --count;
    }
}

size_t coffee_shot_json_shot_page(const coffee_shot_page_t *page,
                                  uint32_t offset, char *output,
                                  size_t capacity) {
    if (page == nullptr) return 0;
    Writer writer(output, capacity);
    page_start(&writer, offset, page->next_offset, page->eof != 0);
    for (uint16_t i = 0; i < page->count; ++i) {
        if (i != 0) writer.character(',');
        shot_summary(&writer, page->shots[i]);
    }
    writer.raw("],\"total_count\":");
    writer.unsigned_number(page->total_count);
    writer.character('}');
    return writer.finish();
}

size_t coffee_shot_json_shot_statistics_page(
    const coffee_shot_statistics_page_t *page, char *output,
    size_t capacity) {
    if (page == nullptr) return 0;
    Writer writer(output, capacity);
    writer.raw("{\"snapshot_rowid\":");
    writer.signed_number(page->snapshot_rowid);
    writer.raw(",\"items\":[");
    for (uint16_t i = 0; i < page->count; ++i) {
        const coffee_shot_statistics_record_t &shot = page->shots[i];
        if (i != 0) writer.character(',');
        writer.raw("{\"id\":"); writer.string(shot.id);
        writer.raw(",\"start_utc_us\":");
        writer.signed_number(shot.start_utc_us);
        writer.raw(",\"recipe_id\":"); writer.string(shot.recipe_id);
        writer.raw(",\"recipe_revision\":");
        writer.unsigned_number(shot.recipe_revision);
        writer.raw(",\"recipe_name\":"); writer.string(shot.recipe_name);
        writer.raw(",\"dry_dose_g\":");
        if (shot.has_dry_dose) writer.real_number(shot.dry_dose_g);
        else writer.raw("null");
        writer.raw(",\"final_yield_cg\":");
        if (shot.has_final_yield)
            writer.signed_number(shot.final_yield_cg);
        else
            writer.raw("null");
        writer.character('}');
    }
    writer.raw("],\"next_cursor\":");
    if (page->has_more && page->count != 0) {
        const coffee_shot_statistics_record_t &last =
            page->shots[page->count - 1];
        writer.raw("{\"start_utc_us\":");
        writer.signed_number(last.start_utc_us);
        writer.raw(",\"id\":"); writer.string(last.id);
        writer.character('}');
    } else {
        writer.raw("null");
    }
    writer.character('}');
    return writer.finish();
}

size_t coffee_shot_json_review(const coffee_shot_review_t *review,
                              char *output, size_t capacity) {
    Writer writer(output, capacity);
    writer.raw("{\"revision\":");
    writer.unsigned_number(review->revision);
    const char *fields[] = {"overall", "sweetness", "smoothness", "acidity"};
    for (unsigned i = 0; i < 4; ++i) {
        writer.character(',');
        writer.string(fields[i]);
        writer.character(':');
        if (review->scores[i] < 0) writer.raw("null");
        else writer.real_number(review->scores[i] * 0.5f);
    }
    writer.raw(",\"notes\":");
    writer.string(review->notes);
    writer.raw(",\"modifier\":");
    writer.string(review->modifier[0] ? review->modifier : nullptr);
    writer.character('}');
    return writer.finish();
}

size_t coffee_shot_json_shot_detail(const coffee_shot_record_t *record,
                                    char *output, size_t capacity) {
    if (record == nullptr) return 0;
    Writer writer(output, capacity);
    shot_detail(&writer, *record);
    return writer.finish();
}

size_t coffee_shot_json_sample_page(const coffee_shot_sample_page_t *page,
                                    uint32_t offset, char *output,
                                    size_t capacity) {
    if (page == nullptr) return 0;
    Writer writer(output, capacity);
    page_start(&writer, offset, page->next_offset, page->eof != 0);
    sample_page_items(&writer, page, page->count);
    page_end(&writer);
    return writer.finish();
}

size_t coffee_shot_json_sample_page_bounded(
    const coffee_shot_sample_page_t *page, uint32_t offset, char *output,
    size_t capacity, uint32_t *next_offset, uint8_t *eof) {
    if (page == nullptr || output == nullptr || next_offset == nullptr ||
        eof == nullptr) return 0;
    uint16_t count = page->count;
    while (true) {
        if (offset > UINT32_MAX - count) return 0;
        const bool truncated = count < page->count;
        const uint32_t next = offset + count;
        const bool at_eof = !truncated && page->eof != 0;
        Writer writer(output, capacity);
        page_start(&writer, offset, next, at_eof);
        sample_page_items(&writer, page, count);
        page_end(&writer);
        const size_t length = writer.finish();
        if (length != 0) {
            *next_offset = next;
            *eof = at_eof ? 1 : 0;
            return length;
        }
        if (count == 0) return 0;
        --count;
    }
}

size_t coffee_shot_json_sample_page_columns_bounded(
    const coffee_shot_sample_page_t *page, uint32_t offset, char *output,
    size_t capacity, uint32_t *next_offset, uint8_t *eof) {
    if (page == nullptr || output == nullptr || next_offset == nullptr ||
        eof == nullptr) return 0;
    uint16_t count = page->count;
    while (true) {
        if (offset > UINT32_MAX - count) return 0;
        const bool sample_eof = page->eof && count == page->count;
        const uint32_t next = offset + count;
        Writer writer(output, capacity);
        page_start(&writer, offset, next, sample_eof);
        sample_page_columns_items(&writer, page, count);
        page_end(&writer);
        const size_t length = writer.finish();
        if (length != 0) {
            *next_offset = next;
            *eof = sample_eof ? 1 : 0;
            return length;
        }
        if (count == 0) return 0;
        --count;
    }
}

size_t coffee_shot_json_thermal_page_columns_bounded(
    const coffee_shot_sample_page_t *page, uint32_t offset, char *output,
    size_t capacity, uint32_t *next_offset, uint8_t *eof) {
    uint16_t count = page->thermal_count;
    while (true) {
        const uint32_t next = offset + count;
        const bool at_eof = page->thermal_eof && count == page->thermal_count;
        Writer writer(output, capacity);
        page_start(&writer, offset, next, at_eof);
        thermal_sample_page_columns_items(&writer, page, count);
        page_end(&writer);
        const size_t length = writer.finish();
        if (length != 0) {
            *next_offset = next;
            *eof = at_eof;
            return length;
        }
        if (count == 0) return 0;
        --count;
    }
}

size_t coffee_shot_json_scale_event_page_bounded(
    const coffee_shot_scale_page_t *page, uint32_t offset, char *output,
    size_t capacity, uint32_t *next_offset, uint8_t *eof) {
    if (page == nullptr || output == nullptr || next_offset == nullptr ||
        eof == nullptr) return 0;
    uint16_t count = page->count;
    while (true) {
        if (offset > UINT32_MAX - count) return 0;
        const bool truncated = count < page->count;
        const uint32_t next = offset + count;
        const bool at_eof = !truncated && page->eof != 0;
        Writer writer(output, capacity);
        page_start(&writer, offset, next, at_eof);
        scale_event_items(&writer, page, count);
        page_end(&writer);
        const size_t length = writer.finish();
        if (length != 0) {
            *next_offset = next;
            *eof = at_eof ? 1 : 0;
            return length;
        }
        if (count == 0) return 0;
        --count;
    }
}

size_t coffee_shot_json_scale_event_page_columns_bounded(
    const coffee_shot_scale_page_t *page, uint32_t offset, char *output,
    size_t capacity, uint32_t *next_offset, uint8_t *eof) {
    if (page == nullptr || output == nullptr || next_offset == nullptr ||
        eof == nullptr) return 0;
    uint16_t count = page->count;
    while (true) {
        if (offset > UINT32_MAX - count) return 0;
        const bool truncated = count < page->count;
        const uint32_t next = offset + count;
        const bool at_eof = !truncated && page->eof != 0;
        Writer writer(output, capacity);
        page_start(&writer, offset, next, at_eof);
        scale_event_columns_items(&writer, page, count);
        page_end(&writer);
        const size_t length = writer.finish();
        if (length != 0) {
            *next_offset = next;
            *eof = at_eof ? 1 : 0;
            return length;
        }
        if (count == 0) return 0;
        --count;
    }
}

size_t coffee_shot_json_pressure_event_page_bounded(
    const coffee_shot_pressure_page_t *page, uint32_t offset, char *output,
    size_t capacity, uint32_t *next_offset, uint8_t *eof) {
    if (page == nullptr || output == nullptr || next_offset == nullptr ||
        eof == nullptr) return 0;
    uint16_t count = page->count;
    while (true) {
        if (offset > UINT32_MAX - count) return 0;
        const bool truncated = count < page->count;
        const uint32_t next = offset + count;
        const bool at_eof = !truncated && page->eof != 0;
        Writer writer(output, capacity);
        page_start(&writer, offset, next, at_eof);
        pressure_event_items(&writer, page, count);
        page_end(&writer);
        const size_t length = writer.finish();
        if (length != 0) {
            *next_offset = next;
            *eof = at_eof ? 1 : 0;
            return length;
        }
        if (count == 0) return 0;
        --count;
    }
}

size_t coffee_shot_json_pressure_event_page_columns_bounded(
    const coffee_shot_pressure_page_t *page, uint32_t offset, char *output,
    size_t capacity, uint32_t *next_offset, uint8_t *eof) {
    if (page == nullptr || output == nullptr || next_offset == nullptr ||
        eof == nullptr) return 0;
    uint16_t count = page->count;
    while (true) {
        if (offset > UINT32_MAX - count) return 0;
        const bool truncated = count < page->count;
        const uint32_t next = offset + count;
        const bool at_eof = !truncated && page->eof != 0;
        Writer writer(output, capacity);
        page_start(&writer, offset, next, at_eof);
        pressure_event_columns_items(&writer, page, count);
        page_end(&writer);
        const size_t length = writer.finish();
        if (length != 0) {
            *next_offset = next;
            *eof = at_eof ? 1 : 0;
            return length;
        }
        if (count == 0) return 0;
        --count;
    }
}
