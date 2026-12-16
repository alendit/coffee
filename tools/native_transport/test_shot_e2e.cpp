#include "shot_recorder.h"
#include "shot_store.h"
#include "shot_json.h"
#include "bookoo_scale.h"
#include "pressure_sensor.h"
#include "brew_runtime.h"

#include <sqlite3.h>

#include <math.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define CHECK(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #condition); \
        return 1; \
    } \
} while (0)

static int thermal_row_count(sqlite3 *connection, const char *shot_id,
                             bool pending, int *count) {
    const char *sql = pending ?
        "SELECT count(*) FROM temp.coffee_pending_thermal_samples WHERE shot_id=?" :
        "SELECT count(*) FROM main.shot_thermal_samples WHERE shot_id=?";
    sqlite3_stmt *statement = nullptr;
    int rc = sqlite3_prepare_v2(connection, sql, -1, &statement, nullptr);
    if (rc == SQLITE_OK) {
        sqlite3_bind_text(statement, 1, shot_id, -1, SQLITE_STATIC);
        rc = sqlite3_step(statement);
        if (rc == SQLITE_ROW) {
            *count = sqlite3_column_int(statement, 0);
            rc = SQLITE_OK;
        }
    }
    const int finalize_rc = sqlite3_finalize(statement);
    return rc == SQLITE_OK ? finalize_rc : rc;
}

#define DROP_THERMAL_MODEL_COLUMNS \
    "ALTER TABLE temperature_learning_state DROP COLUMN thermal_fit_recipe_revision;" \
    "ALTER TABLE temperature_learning_state DROP COLUMN thermal_fit_recipe_id;" \
    "ALTER TABLE temperature_learning_state DROP COLUMN thermal_fit_shot_id;" \
    "ALTER TABLE temperature_learning_state DROP COLUMN thermal_fit_reason;" \
    "ALTER TABLE temperature_learning_state DROP COLUMN thermal_fit_delay_grid_index;" \
    "ALTER TABLE temperature_learning_state DROP COLUMN thermal_fit_sample_count;" \
    "ALTER TABLE temperature_learning_state DROP COLUMN thermal_fit_support_count;" \
    "ALTER TABLE temperature_learning_state DROP COLUMN thermal_fit_rmse_milli_c;" \
    "ALTER TABLE temperature_learning_state DROP COLUMN heater_delay_ms;" \
    "ALTER TABLE temperature_learning_state DROP COLUMN heater_gain_micro_c_s;" \
    "ALTER TABLE temperature_learning_state DROP COLUMN thermal_model_available;"

int coffee_data_plane_process_shot_event(
    coffee_shot_store_t *store, const coffee_shot_event_t *event,
    coffee_temperature_learning_state_t *state);
bool coffee_data_plane_history_revision_witness();
static int read_thermal(coffee_shot_store_t *store, const char *id,
                        uint32_t offset, uint16_t limit, coffee_shot_sample_page_t *page) {
    return coffee_shot_store_thermal_page(store, id, 0, offset, limit, false,
        page->thermal_samples, &page->thermal_count, &page->thermal_eof);
}
static coffee_temperature_learning_state_t s_test_temperature_learning_state = {};

struct PressureAdcHarness {
    uint8_t conversion[3];
    uint8_t starts;
    uint8_t reads;
    int32_t read_result;
};

static coffee_pressure_io_result_t pressure_start_conversion(void *context) {
    PressureAdcHarness *adc = static_cast<PressureAdcHarness *>(context);
    if (adc == nullptr) return -1;
    ++adc->starts;
    return COFFEE_PRESSURE_IO_OK;
}

static coffee_pressure_io_result_t pressure_read_conversion(
    void *context, uint8_t output[3]) {
    PressureAdcHarness *adc = static_cast<PressureAdcHarness *>(context);
    if (adc == nullptr || output == nullptr) return -1;
    memcpy(output, adc->conversion, sizeof(adc->conversion));
    ++adc->reads;
    return adc->read_result;
}

struct RecorderBridge {
    coffee_shot_store_t *store;
    coffee_shot_event_t queue[128];
    uint8_t count;
    uint8_t capacity;
    uint32_t next_id;
    uint8_t preinfusion_enabled_for_start;
    coffee_shot_recipe_t selected;
};

static bool recorder_enqueue(void *context, coffee_shot_event_t *event,
                             uint32_t *loss_generation) {
    RecorderBridge *bridge = static_cast<RecorderBridge *>(context);
    *loss_generation = 0;
    if (bridge->count >= bridge->capacity) {
        *loss_generation = 1;
        return false;
    }
    bridge->queue[bridge->count++] = *event;
    return true;
}

static bool recorder_start(void *context, uint64_t at_us,
                           coffee_shot_start_t *start) {
    RecorderBridge *bridge = static_cast<RecorderBridge *>(context);
    snprintf(start->id, sizeof(start->id), "e2e-shot-%u", ++bridge->next_id);
    snprintf(start->recipe_id, sizeof(start->recipe_id), "%s",
             bridge->selected.id);
    start->recipe_revision = bridge->selected.revision;
    start->preinfusion_enabled = bridge->preinfusion_enabled_for_start;
    snprintf(start->runtime_id, sizeof(start->runtime_id), "runtime-e2e");
    snprintf(start->firmware_revision, sizeof(start->firmware_revision), "firmware-e2e");
    snprintf(start->profile_revision, sizeof(start->profile_revision), "profile-e2e");
    start->start_monotonic_us = at_us;
    start->start_utc_us = 1760000000000000LL;
    start->metric_definition_revision = 1;
    return true;
}

static int drain(RecorderBridge *bridge) {
    while (bridge->count != 0) {
        const coffee_shot_event_t event = bridge->queue[0];
        memmove(bridge->queue, bridge->queue + 1,
                (bridge->count - 1) * sizeof(bridge->queue[0]));
        --bridge->count;
        int rc = SQLITE_OK;
        if (event.type == COFFEE_SHOT_EVENT_TERMINAL ||
            (event.type == COFFEE_SHOT_EVENT_SCALE_UPDATE &&
             event.scale_metrics.has_scale_tail_end)) {
            const int processed = coffee_data_plane_process_shot_event(
                bridge->store, &event, &s_test_temperature_learning_state);
            rc = processed == 1 ? SQLITE_OK : SQLITE_ERROR;
        } else {
            rc = coffee_shot_store_apply_event(bridge->store, &event);
        }
        if (rc != SQLITE_OK) {
            fprintf(stderr, "store event %u for %s failed: %d %s\n",
                    event.type, event.start.id, rc, bridge->store->error);
            if (event.type == COFFEE_SHOT_EVENT_SCALE)
                fprintf(stderr, "scale event seq=%llu event_at=%llu received=%llu kind=%u reason=%u flags=%u count=%u request=%u battery=%u address_type=%u\n",
                    static_cast<unsigned long long>(event.sequence),
                    static_cast<unsigned long long>(event.event_at_us),
                    static_cast<unsigned long long>(event.scale.received_us),
                    event.scale.kind, event.scale.reason,
                    event.scale.quality_flags, event.scale.count,
                    event.scale.request_id, event.scale.battery_percent,
                    event.scale.address_type);
            if (event.type == COFFEE_SHOT_EVENT_THERMAL)
                fprintf(stderr, "thermal seq=%llu at=%llu phase=%u close=%u start=%llu req=%llu adm=%llu recipe=%s rev=%u water=%u/%u src=%u flow=%u src=%u\n",
                    static_cast<unsigned long long>(event.sequence),
                    static_cast<unsigned long long>(event.event_at_us),
                    event.thermal.phase, event.thermal.close_reason,
                    static_cast<unsigned long long>(event.start.start_monotonic_us),
                    static_cast<unsigned long long>(event.start.requested_monotonic_us),
                    static_cast<unsigned long long>(event.start.admission_monotonic_us),
                    event.start.recipe_id, event.start.recipe_revision,
                    event.thermal.water_load_valid,
                    event.thermal.water_load_milli_g_s,
                    event.thermal.water_load_source,
                    event.thermal.reported_output_flow_valid,
                    event.thermal.reported_output_flow_source);
            return rc;
        }
    }
    return SQLITE_OK;
}

static float fit_fixture_water_at(const float *water, uint32_t index,
                                  float delay_s) {
    const float position = (float)index - delay_s;
    if (position <= 0.0f) return water[0];
    const uint32_t before = (uint32_t)floorf(position);
    if (before >= 146U) return water[146U];
    const float fraction = position - (float)before;
    return water[before] + (water[before + 1U] - water[before]) * fraction;
}

static void build_thermal_fixture(uint8_t heater_pattern, float heater[147],
        float water[147], float temperature[147]) {
    uint32_t excitation = 0x1234abcdU;
    for (uint32_t index = 0; index < 147U; ++index) {
        if (heater_pattern == 0U) heater[index] = 0.039f;
        else if (heater_pattern == 1U) heater[index] = 0.5f;
        else if (index < 30U) heater[index] = 0.4f;
        else if (index < 56U) {
            excitation = excitation * 1664525U + 1013904223U;
            heater[index] = 0.15f +
                (float)((excitation >> 24) & 0xffU) / 255.0f * 0.8f;
        } else {
            heater[index] = index % 12U < 6U ? 0.8f : 0.2f;
        }
        water[index] = index < 31U ? 0.0f : index < 56U ? 1.3f : 0.0f;
    }
    float heater_lag = heater[0];
    float water_lag = 0.0f;
    float raw_temperature = 104.0f;
    const float heater_a = expf(-1.0f / 18.4408f);
    const float water_a = expf(-1.0f / 19.6286f);
    for (uint32_t index = 0; index < 147U; ++index) {
        const float delayed_heater = index >= 17U ? heater[index - 17U] :
            heater[0];
        const float delayed_water = fit_fixture_water_at(water, index, 7.344f);
        heater_lag = heater_a * heater_lag +
            (1.0f - heater_a) * delayed_heater;
        water_lag = water_a * water_lag +
            (1.0f - water_a) * delayed_water;
        const float cooling = expf(-4.18f / 998.2186313f * water_lag);
        raw_temperature = 22.0f + (raw_temperature - 22.0f) * cooling +
            0.8474f * (heater_lag - 0.0389380531f);
        temperature[index] = raw_temperature;
    }
}

static int store_synthetic_thermal_shot(coffee_shot_store_t *store,
        const coffee_shot_recipe_t *recipe, const char *shot_id,
        uint8_t heater_pattern, uint32_t recorded_extraction_s,
        coffee_shot_start_t *actual_start) {
    CHECK(store != nullptr && recipe != nullptr && actual_start != nullptr);
    const uint64_t base_us = 970000000ULL;
    const uint64_t request_us = base_us + 30000000ULL;
    const uint64_t admission_us = base_us + 30500000ULL;
    const uint64_t pump_start_us = base_us + 31000000ULL;
    float heater[147] = {};
    float water[147] = {};
    float temperature[147] = {};
    build_thermal_fixture(heater_pattern, heater, water, temperature);

    coffee_shot_start_t provisional = {};
    snprintf(provisional.id, sizeof(provisional.id), "%s", shot_id);
    snprintf(provisional.recipe_id, sizeof(provisional.recipe_id), "%s",
             recipe->id);
    provisional.recipe_revision = recipe->revision;
    snprintf(provisional.runtime_id, sizeof(provisional.runtime_id),
             "runtime-e2e");
    snprintf(provisional.firmware_revision,
             sizeof(provisional.firmware_revision), "firmware-e2e");
    snprintf(provisional.profile_revision,
             sizeof(provisional.profile_revision), "profile-e2e");
    provisional.requested_monotonic_us = request_us;
    provisional.admission_monotonic_us = admission_us;
    provisional.start_monotonic_us = static_cast<uint64_t>(INT64_MAX);
    uint64_t thermal_index = 0;
    for (uint32_t index = 0; index < 30U; ++index) {
        coffee_shot_event_t event = {};
        event.type = COFFEE_SHOT_EVENT_THERMAL;
        event.sequence = thermal_index++;
        event.event_at_us = base_us + (uint64_t)index * 1000000ULL;
        event.start = provisional;
        event.thermal.phase = COFFEE_SHOT_THERMAL_PRE_CONTEXT;
        event.thermal.sensor_temperature_valid = 1U;
        event.thermal.sensor_temperature_milli_c =
            (int32_t)lrintf(temperature[index] * 1000.0f);
        event.thermal.display_offset_valid = 1U;
        event.thermal.display_offset_milli_c = 10000;
        event.thermal.water_load_valid = 1U;
        event.thermal.heater_actual_valid = 1U;
        event.thermal.heater_actual_permille =
            (int32_t)lrintf(heater[index] * 1000.0f);
        CHECK(coffee_shot_store_apply_event(store, &event) == SQLITE_OK);
    }
    {
        const uint32_t index = 30U;
        coffee_shot_event_t event = {};
        event.type = COFFEE_SHOT_EVENT_THERMAL;
        event.sequence = thermal_index++;
        event.event_at_us = base_us + (uint64_t)index * 1000000ULL;
        event.start = provisional;
        event.thermal.phase = COFFEE_SHOT_THERMAL_LOADING;
        event.thermal.sensor_temperature_valid = 1U;
        event.thermal.sensor_temperature_milli_c =
            (int32_t)lrintf(temperature[index] * 1000.0f);
        event.thermal.display_offset_valid = 1U;
        event.thermal.display_offset_milli_c = 10000;
        event.thermal.heater_actual_valid = 1U;
        event.thermal.heater_actual_permille =
            (int32_t)lrintf(heater[index] * 1000.0f);
        event.thermal.water_load_valid = 1U;
        CHECK(coffee_shot_store_apply_event(store, &event) == SQLITE_OK);
    }
    coffee_shot_record_t hidden = {};
    CHECK(coffee_shot_store_shot_detail(store, shot_id, &hidden) ==
          SQLITE_NOTFOUND);
    *actual_start = provisional;
    actual_start->start_monotonic_us = pump_start_us;
    coffee_shot_event_t start = {};
    start.type = COFFEE_SHOT_EVENT_START;
    start.sequence = 1U;
    start.event_at_us = pump_start_us;
    start.start = *actual_start;
    CHECK(coffee_shot_store_apply_event(store, &start) == SQLITE_OK);
    for (uint32_t index = 31U;
         index < 31U + recorded_extraction_s; ++index) {
        coffee_shot_event_t event = {};
        event.type = COFFEE_SHOT_EVENT_THERMAL;
        event.sequence = thermal_index++;
        event.event_at_us = base_us + (uint64_t)index * 1000000ULL;
        event.start = *actual_start;
        event.thermal.phase = COFFEE_SHOT_THERMAL_EXTRACTION;
        event.thermal.sensor_temperature_valid = 1U;
        event.thermal.sensor_temperature_milli_c =
            (int32_t)lrintf(temperature[index] * 1000.0f);
        event.thermal.display_offset_valid = 1U;
        event.thermal.display_offset_milli_c = 10000;
        event.thermal.heater_request_valid = 1U;
        event.thermal.heater_request_permille =
            (int32_t)lrintf(heater[index] * 1000.0f);
        event.thermal.heater_actual_valid = 1U;
        event.thermal.heater_actual_permille =
            (int32_t)lrintf(heater[index] * 1000.0f);
        event.thermal.heater_owner_id = COFFEE_BREW_OWNER_ID;
        event.thermal.pump_on = 1U;
        event.thermal.valve_on = 1U;
        event.thermal.path_owner_id = COFFEE_BREW_OUTPUT_OWNER_ID;
        event.thermal.water_load_valid = 1U;
        event.thermal.water_load_milli_g_s = 1300;
        event.thermal.water_load_source =
            COFFEE_SHOT_WATER_LOAD_INITIAL_1P3_G_S;
        CHECK(coffee_shot_store_apply_event(store, &event) == SQLITE_OK);
    }
    (void)thermal_index;
    return 0;
}

static int process_synthetic_terminal(coffee_shot_store_t *store,
        const coffee_shot_start_t *start, uint32_t normal_duration_s,
        uint8_t status,
        uint8_t close_reason, coffee_temperature_learning_state_t *state,
        uint64_t terminal_sequence = 2U) {
    coffee_shot_event_t event = {};
    event.type = COFFEE_SHOT_EVENT_TERMINAL;
    event.sequence = terminal_sequence;
    event.expected_sequence = terminal_sequence;
    event.event_at_us = start->start_monotonic_us +
        (uint64_t)normal_duration_s * 1000000ULL;
    event.start = *start;
    event.terminal_status = status;
    event.thermal_close_reason = close_reason;
    return coffee_data_plane_process_shot_event(store, &event, state);
}

static int process_minimum_duration_sample(coffee_shot_store_t *store,
        const coffee_shot_start_t *start,
        coffee_temperature_learning_state_t *state) {
    coffee_shot_event_t event = {};
    event.type = COFFEE_SHOT_EVENT_SAMPLE;
    event.sequence = 2U;
    event.event_at_us = start->start_monotonic_us + 5000000ULL;
    event.start = *start;
    event.cycle_count = 5U;
    event.temperature_observations = 5U;
    event.heater_observations = 32U;
    event.temperature_valid = 1U;
    event.heat_valid = 1U;
    event.temperature_mean_c = 94.0f;
    event.display_offset_mean_c = 10.0f;
    event.heater_percent = 50.0f;
    event.interval_start_us = event.event_at_us - 5000000ULL;
    event.interval_end_us = event.event_at_us;
    return coffee_data_plane_process_shot_event(store, &event, state);
}

static int process_synthetic_recovery(coffee_shot_store_t *store,
        const coffee_shot_start_t *start, uint8_t heater_pattern,
        uint32_t normal_duration_s, uint32_t count, bool steam_heat,
        coffee_temperature_learning_state_t *state) {
    float heater[147] = {};
    float water[147] = {};
    float temperature[147] = {};
    build_thermal_fixture(heater_pattern, heater, water, temperature);
    for (uint32_t offset = 0; offset < count; ++offset) {
        const uint32_t index = 32U + normal_duration_s + offset;
        coffee_shot_event_t event = {};
        event.type = COFFEE_SHOT_EVENT_THERMAL;
        event.sequence = 31U + normal_duration_s + offset;
        event.event_at_us = 970000000ULL +
            (uint64_t)index * 1000000ULL;
        event.start = *start;
        event.thermal.phase = COFFEE_SHOT_THERMAL_RECOVERY;
        event.thermal.sensor_temperature_valid = 1U;
        event.thermal.sensor_temperature_milli_c = steam_heat ? 140000 :
            (int32_t)lrintf(temperature[index] * 1000.0f);
        event.thermal.display_offset_valid = 1U;
        event.thermal.display_offset_milli_c = 10000;
        event.thermal.heater_actual_valid = 1U;
        event.thermal.heater_actual_permille = steam_heat ? 1000 :
            (int32_t)lrintf(heater[index] * 1000.0f);
        event.thermal.water_load_valid = 1U;
        event.thermal.water_load_milli_g_s = 0;
        if (!coffee_data_plane_process_shot_event(store, &event, state))
            return 0;
    }
    return 1;
}

static int process_synthetic_close(coffee_shot_store_t *store,
        const coffee_shot_start_t *start, uint32_t normal_duration_s,
        uint32_t recovery_count,
        uint8_t reason, coffee_temperature_learning_state_t *state) {
    coffee_shot_event_t event = {};
    event.type = COFFEE_SHOT_EVENT_THERMAL;
    event.sequence = 31U + normal_duration_s + recovery_count;
    event.event_at_us = 970000000ULL +
        (uint64_t)(32U + normal_duration_s + recovery_count) * 1000000ULL;
    event.start = *start;
    event.thermal.phase = COFFEE_SHOT_THERMAL_CLOSE;
    event.thermal.close_reason = reason;
    return coffee_data_plane_process_shot_event(store, &event, state);
}

static void feed_chunk(CoffeeShotRecorder *recorder, uint8_t origin,
                       const uint8_t *bytes, size_t length, uint64_t at_us) {
    coffee_capture_record_t record = {};
    record.direction = COFFEE_DIR_LCC_TO_GICAR;
    record.origin = origin;
    record.flags = COFFEE_CAPTURE_COMPLETE;
    record.length = static_cast<uint16_t>(length);
    record.tx_fifo_enqueued = static_cast<uint16_t>(length);
    record.tx_fifo_enqueued_us = at_us;
    record.timing_flags = COFFEE_TIMING_TX_ENQUEUE;
    if (origin == COFFEE_ORIGIN_CONTROL) {
        record.output_length = static_cast<uint8_t>(length);
        memcpy(record.output_bytes, bytes, length);
    } else {
        memcpy(record.bytes, bytes, length);
    }
    recorder->capture_output(record);
}

static void lcc_frame(bool on, uint8_t frame[5]) {
    frame[0] = 0x80;
    frame[1] = 0;
    frame[2] = on ? 0x08 : 0;
    frame[3] = 0;
    frame[4] = static_cast<uint8_t>((frame[0] + frame[1] + frame[2] +
                                     frame[3]) & 0x7fU);
}

static void scale_frame(uint8_t frame[COFFEE_SCALE_FRAME_BYTES],
                        int32_t weight_cg, int32_t flow_cg_s,
                        uint8_t raw_byte_18) {
    memset(frame, 0, COFFEE_SCALE_FRAME_BYTES);
    frame[0] = 0x03;
    frame[1] = 0x0B;
    frame[2] = 0x01;
    frame[3] = 0x02;
    frame[4] = 0x03;
    frame[5] = 1;
    frame[6] = weight_cg < 0 ? '-' : '+';
    const uint32_t weight = weight_cg < 0 ?
        static_cast<uint32_t>(-weight_cg) : static_cast<uint32_t>(weight_cg);
    frame[7] = static_cast<uint8_t>(weight >> 16);
    frame[8] = static_cast<uint8_t>(weight >> 8);
    frame[9] = static_cast<uint8_t>(weight);
    frame[10] = flow_cg_s < 0 ? '-' : '+';
    const uint32_t flow = flow_cg_s < 0 ?
        static_cast<uint32_t>(-flow_cg_s) : static_cast<uint32_t>(flow_cg_s);
    frame[11] = static_cast<uint8_t>(flow >> 8);
    frame[12] = static_cast<uint8_t>(flow);
    frame[13] = 70;
    frame[17] = 1;
    frame[18] = raw_byte_18;
    for (size_t i = 0; i < COFFEE_SCALE_FRAME_BYTES - 1; ++i)
        frame[19] ^= frame[i];
}

static coffee_shot_scale_event_t scale_quality(uint8_t reason,
                                                uint64_t at_us,
                                                uint32_t generation,
                                                uint8_t address_type,
                                                const uint8_t address[6],
                                                uint32_t flags) {
    coffee_shot_scale_event_t event = {};
    event.kind = COFFEE_SHOT_SCALE_QUALITY;
    event.reason = reason;
    event.address_type = address_type;
    memcpy(event.address, address, sizeof(event.address));
    event.generation = generation;
    event.count = 1;
    event.quality_flags = flags;
    event.received_us = at_us;
    return event;
}

static bool process_scale_batch(CoffeeShotRecorder *recorder,
                               coffee_scale_processor_t *processor,
                               coffee_scale_handoff_t *handoff) {
    coffee_scale_raw_frame_t batch[COFFEE_SCALE_HANDOFF_CAPACITY] = {};
    uint32_t lost = 0;
    uint64_t lost_first_us = 0, lost_last_us = 0;
    size_t count = coffee_scale_handoff_take(handoff, batch,
        COFFEE_SCALE_HANDOFF_CAPACITY, &lost, &lost_first_us,
        &lost_last_us);
    (void)lost_first_us;
    (void)lost_last_us;
    if (lost != 0) return false;
    for (size_t i = 0; i < count; ++i) {
        coffee_scale_snapshot_t snapshot = {};
        const coffee_scale_process_result_t result =
            coffee_scale_processor_process_one(processor, &batch[i], lost,
                                                &snapshot);
        coffee_shot_scale_event_t event = {};
        if (!coffee_scale_record_event_from_frame(&batch[i], result,
                &snapshot, &event)) return false;
        recorder->scale_event(event);
    }
    return true;
}

static int verify_old_shot(coffee_shot_store_t *store) {
    coffee_shot_record_t detail = {};
    if (coffee_shot_store_shot_detail(store, "e2e-shot-1", &detail) != SQLITE_OK)
        return 1;
    if (detail.status != COFFEE_SHOT_COMPLETE ||
        detail.identity.recipe_revision != 1 || detail.recipe.revision != 1 ||
        !detail.has_end || detail.end_monotonic_us != 5000600 ||
        detail.quality_flags != 0 || detail.scale_quality_flags == 0 ||
        !detail.has_scale_policy_revision || detail.scale_policy_revision != 1 ||
        detail.has_scale_baseline || detail.has_cup_onset ||
        !detail.has_scale_tail_end ||
        detail.scale_tail_end_us != 5000810 ||
        !detail.has_scale_tail_reason ||
        detail.scale_tail_reason != COFFEE_SHOT_SCALE_TAIL_NEW_BREW ||
        detail.has_last_weight_delta || detail.has_final_yield ||
        detail.has_cup_duration ||
        strcmp(detail.recipe.name, "First revision") != 0) return 2;
    coffee_shot_sample_page_t samples = {};
    if (coffee_shot_store_sample_page(store, "e2e-shot-1", 0, 16,
                                      &samples) != SQLITE_OK) return 3;
    if (samples.count != 3 || !samples.eof ||
        samples.samples[0].cycle_count != 5 ||
        samples.samples[0].temperature_mean_c != 94.0f ||
        !samples.samples[0].display_offset_valid ||
        fabs(samples.samples[0].display_offset_c - 6.0f) > 0.001f ||
        !samples.samples[1].display_offset_valid ||
        samples.samples[1].display_offset_c != 10.0f ||
        !samples.samples[0].heat_valid ||
        fabs(samples.samples[0].heater_percent - 50.0f) > 0.001f ||
        samples.samples[1].heater_observations != 1 ||
        samples.samples[1].heater_percent != 100.0f ||
        samples.samples[2].cycle_count != 4 ||
        samples.samples[2].heat_valid) return 4;
    char json[2048] = {};
    size_t length = coffee_shot_json_shot_detail(&detail, json, sizeof(json));
    if (length == 0 || strstr(json, "\"recipe_revision\":1") == nullptr ||
        strstr(json, "\"name\":\"First revision\"") == nullptr) return 5;
    return 0;
}

static bool feed_policy_scale_generation(
                              CoffeeShotRecorder *recorder,
                              coffee_scale_processor_t *processor,
                              RecorderBridge *bridge, const uint8_t address[6],
                              uint32_t generation, uint64_t received_us,
                              int32_t weight_cg, uint8_t byte18,
                              uint32_t *scale_sequence) {
    uint8_t bytes[COFFEE_SCALE_FRAME_BYTES];
    scale_frame(bytes, weight_cg, 0, byte18);
    coffee_scale_raw_frame_t raw = {};
    memcpy(raw.bytes, bytes, sizeof(bytes));
    raw.length = COFFEE_SCALE_FRAME_BYTES;
    raw.address_type = 1;
    memcpy(raw.address, address, sizeof(raw.address));
    raw.received_us = received_us;
    raw.generation = generation;
    coffee_scale_snapshot_t snapshot = {};
    if (coffee_scale_processor_process_one(processor, &raw, 0, &snapshot) !=
            COFFEE_SCALE_PROCESS_VALID) return false;
    coffee_shot_scale_event_t event = {};
    if (!coffee_scale_record_event_from_frame(&raw,
            COFFEE_SCALE_PROCESS_VALID, &snapshot, &event)) return false;
    if (scale_sequence != nullptr) *scale_sequence = snapshot.sequence;
    recorder->scale_event(event);
    recorder->advance_scale_watermark(received_us);
    return drain(bridge) == SQLITE_OK;
}

static bool feed_policy_scale(CoffeeShotRecorder *recorder,
                              coffee_scale_processor_t *processor,
                              RecorderBridge *bridge, const uint8_t address[6],
                              uint64_t received_us, int32_t weight_cg,
                              uint8_t byte18, uint32_t *scale_sequence) {
    return feed_policy_scale_generation(recorder, processor, bridge, address,
        1, received_us, weight_cg, byte18, scale_sequence);
}

static int test_native_owner_lifecycle_store() {
    char directory[] = "/tmp/coffee-native-lifecycle-XXXXXX";
    CHECK(mkdtemp(directory) != nullptr);
    char path[256] = {};
    snprintf(path, sizeof(path), "%s/coffee.sqlite3", directory);
    extern coffee_shot_store_t &test_database();
    auto &store = test_database();
    CHECK(coffee_shot_store_open(&store, path) == SQLITE_OK);
    coffee_shot_record_t detail = {};
    coffee_shot_recipe_input_t recipe = {};
    snprintf(recipe.id, sizeof(recipe.id), "native-lifecycle");
    snprintf(recipe.name, sizeof(recipe.name), "Native lifecycle");
    snprintf(recipe.coffee_kind, sizeof(recipe.coffee_kind), "espresso");
    snprintf(recipe.coffee_beans, sizeof(recipe.coffee_beans), "Lifecycle blend");
    recipe.coffee_weight_g = 18.0f;
    recipe.grind_number = 9;
    recipe.grind_letter = 'E';
    recipe.target_time_s = 28.0f;
    recipe.target_output_g = 36.0f;
    recipe.target_temperature_c = 93.0f;
    recipe.pump_strength_percent = 100;
    recipe.preinfusion_enabled = 1;
    recipe.preinfusion_start_percent = 20;
    recipe.preinfusion_target_pressure_mbar = 300;
    recipe.bloom_duration_s = 0.5f;
    recipe.pressurized_bloom_duration_s = 0.5f;
    RecorderBridge bridge = {};
    bridge.store = &store;
    bridge.capacity = sizeof(bridge.queue) / sizeof(bridge.queue[0]);
    bridge.preinfusion_enabled_for_start = 1;
    CHECK(coffee_shot_store_recipe_create(&store, &recipe,
        &bridge.selected) == SQLITE_OK);
    CHECK(coffee_shot_store_recipe_select(&store, recipe.id, 1,
        &bridge.selected) == SQLITE_OK &&
        bridge.selected.pressurized_bloom_duration_s == 0.5f);
    CoffeeShotRecorder recorder{};
    recorder.configure(recorder_enqueue, &bridge, recorder_start, &bridge);
    printf("THERMAL_RESOURCE sizeof_sample=%zu sizeof_event=%zu "
           "baseline_event_bytes=712 event_queue_bytes=%zu "
           "added_queue_bytes=0 sizeof_recorder=%zu pre_ring_bytes=%zu "
           "observation_rate_hz=1 max_recovery_samples=90\n",
           sizeof(coffee_shot_thermal_sample_t), sizeof(coffee_shot_event_t),
           128U * sizeof(coffee_shot_event_t), sizeof(CoffeeShotRecorder),
           COFFEE_SHOT_THERMAL_PRE_CONTEXT_CAPACITY *
               sizeof(coffee_shot_thermal_observation_t));

    const uint64_t requested_us = 120000000;
    const uint64_t admitted_us = 121000000;
    const uint64_t pump_start_us = 147250000;
    for (uint32_t index = 0; index < 30; ++index) {
        coffee_shot_thermal_observation_t ready = {};
        ready.at_us = requested_us - 30000000ULL +
            static_cast<uint64_t>(index) * 1000000ULL;
        coffee_shot_thermal_sample_t &ready_sample = ready.sample;
        ready_sample.sensor_temperature_valid = 1;
        ready_sample.sensor_temperature_milli_c = 104000;
        ready_sample.display_offset_valid = 1;
        ready_sample.display_offset_milli_c = 10000;
        ready_sample.heater_request_valid = 1;
        ready_sample.heater_request_permille = 440;
        ready_sample.heater_actual_valid = 1;
        ready_sample.heater_actual_permille = 390;
        ready_sample.heater_owner_id = COFFEE_BREW_OWNER_ID;
        ready_sample.path_owner_id = COFFEE_BREW_OUTPUT_OWNER_ID;
        recorder.thermal_observation(ready);
    }
    coffee_shot_start_t provisional_start = {};
    snprintf(provisional_start.id, sizeof(provisional_start.id), "e2e-shot-1");
    snprintf(provisional_start.recipe_id, sizeof(provisional_start.recipe_id),
             "%s", bridge.selected.id);
    provisional_start.recipe_revision = bridge.selected.revision;
    snprintf(provisional_start.runtime_id,
             sizeof(provisional_start.runtime_id), "runtime-e2e");
    snprintf(provisional_start.firmware_revision,
             sizeof(provisional_start.firmware_revision), "firmware-e2e");
    snprintf(provisional_start.profile_revision,
             sizeof(provisional_start.profile_revision), "profile-e2e");
    provisional_start.preinfusion_enabled = 1U;
    provisional_start.requested_monotonic_us = requested_us;
    provisional_start.start_monotonic_us = requested_us;
    recorder.native_request(requested_us, provisional_start.id,
                            &provisional_start);
    recorder.native_admission(admitted_us);
    CHECK(drain(&bridge) == SQLITE_OK);
    CHECK(coffee_shot_store_shot_detail(&store, "e2e-shot-1", &detail) ==
        SQLITE_NOTFOUND);
    int provisional_rows = -1, durable_rows = -1;
    CHECK(thermal_row_count(static_cast<sqlite3 *>(coffee_shot_store_test_db(&store)),
        "e2e-shot-1", true, &provisional_rows) == SQLITE_OK &&
        provisional_rows == 30);
    CHECK(thermal_row_count(static_cast<sqlite3 *>(coffee_shot_store_test_db(&store)),
        "e2e-shot-1", false, &durable_rows) == SQLITE_OK &&
        durable_rows == 0);
    coffee_shot_thermal_observation_t loading = {};
    coffee_shot_thermal_sample_t &loading_sample = loading.sample;
    loading_sample.sensor_temperature_valid = 1;
    loading_sample.sensor_temperature_milli_c = 104100;
    loading_sample.display_offset_valid = 1;
    loading_sample.display_offset_milli_c = 10000;
    loading_sample.heater_request_valid = 1;
    loading_sample.heater_request_permille = 500;
    loading_sample.heater_actual_valid = 1;
    loading_sample.heater_actual_permille = 420;
    loading_sample.heater_owner_id = COFFEE_BREW_OWNER_ID;
    loading_sample.path_owner_id = COFFEE_BREW_OUTPUT_OWNER_ID;
    for (uint32_t index = 0; index < 25; ++index) {
        loading.at_us = admitted_us +
            static_cast<uint64_t>(index + 1U) * 1000000ULL;
        loading_sample.sensor_temperature_milli_c = 104100 +
            static_cast<int32_t>(index) * 10;
        loading_sample.water_load_valid = 1;
        loading_sample.water_load_milli_g_s = 0;
        recorder.thermal_observation(loading);
        CHECK(drain(&bridge) == SQLITE_OK);
        CHECK(thermal_row_count(static_cast<sqlite3 *>(coffee_shot_store_test_db(&store)),
            "e2e-shot-1", true, &provisional_rows) == SQLITE_OK);
        CHECK(provisional_rows == 30 + static_cast<int>(index) + 1);
        CHECK(thermal_row_count(static_cast<sqlite3 *>(coffee_shot_store_test_db(&store)),
            "e2e-shot-1", false, &durable_rows) == SQLITE_OK &&
            durable_rows == 0);
        CHECK(coffee_shot_store_shot_detail(&store, "e2e-shot-1", &detail) ==
            SQLITE_NOTFOUND);
    }
    recorder.native_start(pump_start_us);
    coffee_shot_preinfusion_t phase = {};
    phase.has_bloom_start_us = 1;
    phase.bloom_start_us = pump_start_us + 100000;
    phase.has_bloom_end_us = 1;
    phase.bloom_end_us = pump_start_us + 500000;
    phase.has_normal_brew_start_us = 1;
    phase.normal_brew_start_us = pump_start_us + 950000;
    recorder.preinfusion_update(phase);
    recorder.native_normal_brew_start(phase.normal_brew_start_us);
    recorder.qualified_cycle(pump_start_us, 94.0f, 10.0f, false);
    recorder.qualified_cycle(pump_start_us + 1000000ULL,
        94.0f, 10.0f, false);
    coffee_shot_thermal_observation_t extraction = {};
    extraction.at_us = pump_start_us + 1000000ULL;
    coffee_shot_thermal_sample_t &extraction_sample = extraction.sample;
    extraction_sample.sensor_temperature_valid = 1;
    extraction_sample.sensor_temperature_milli_c = 104300;
    extraction_sample.display_offset_valid = 1;
    extraction_sample.display_offset_milli_c = 10000;
    extraction_sample.heater_request_valid = 1;
    extraction_sample.heater_request_permille = 320;
    extraction_sample.heater_actual_valid = 1;
    extraction_sample.heater_actual_permille = 350;
    extraction_sample.heater_owner_id = COFFEE_BREW_OWNER_ID;
    extraction_sample.pump_on = 1;
    extraction_sample.valve_on = 1;
    extraction_sample.path_owner_id = COFFEE_BREW_OUTPUT_OWNER_ID;
    extraction_sample.reported_output_flow_valid = 1;
    extraction_sample.reported_output_flow_at_us = extraction.at_us - 100000ULL;
    extraction_sample.reported_output_flow_cg_s = 180;
    extraction_sample.reported_output_flow_source =
        COFFEE_SHOT_FLOW_SOURCE_SCALE_REPORTED;
    extraction_sample.pump_inlet_estimate_valid = 1;
    extraction_sample.pump_inlet_estimate_at_us = extraction.at_us - 100000ULL;
    extraction_sample.pump_inlet_estimate_milli_g_s = 1450;
    extraction_sample.pump_inlet_estimate_source =
        COFFEE_SHOT_FLOW_SOURCE_PUMP_MODEL;
    extraction_sample.water_load_milli_g_s = 1300;
    extraction_sample.water_load_valid = 1;
    extraction_sample.water_load_source =
        COFFEE_SHOT_WATER_LOAD_INITIAL_1P3_G_S;
    recorder.thermal_observation(extraction);
    bridge.capacity = bridge.count;
    recorder.qualified_cycle(pump_start_us + 2000000ULL,
        94.0f, 10.0f, false);
    extraction.at_us += 1000000ULL;
    extraction_sample.reported_output_flow_at_us = extraction.at_us - 100000ULL;
    extraction_sample.pump_inlet_estimate_at_us = extraction.at_us - 100000ULL;
    recorder.thermal_observation(extraction);  // Optional trace queue loss.
    CHECK(bridge.count < sizeof(bridge.queue) / sizeof(bridge.queue[0]));
    bridge.capacity = sizeof(bridge.queue) / sizeof(bridge.queue[0]);
    recorder.qualified_cycle(pump_start_us + 3000000ULL,
        94.0f, 10.0f, false);
    extraction.at_us += 1000000ULL;
    extraction_sample.reported_output_flow_at_us = extraction.at_us - 100000ULL;
    extraction_sample.pump_inlet_estimate_at_us = extraction.at_us - 100000ULL;
    recorder.thermal_observation(extraction);  // Carries lost_before=1.
    recorder.qualified_cycle(pump_start_us + 4000000ULL,
        94.0f, 10.0f, false);
    recorder.qualified_cycle(pump_start_us + 5000000ULL,
        94.0f, 10.0f, false);
    recorder.native_stop(pump_start_us + 6000000, COFFEE_SHOT_COMPLETE,
        COFFEE_SHOT_THERMAL_CLOSE_NONE, "weight_stop");
    CHECK(recorder.thermal_recording_active() &&
        recorder.thermal_recovery_active());
    CHECK(drain(&bridge) == SQLITE_OK);

    CHECK(coffee_shot_store_shot_detail(&store, "e2e-shot-1", &detail) ==
        SQLITE_OK);
    CHECK(detail.status == COFFEE_SHOT_COMPLETE &&
        detail.identity.requested_monotonic_us == requested_us &&
        detail.identity.admission_monotonic_us == admitted_us &&
        detail.start_monotonic_us == pump_start_us &&
        detail.preinfusion.has_normal_brew_start_us &&
        detail.preinfusion.normal_brew_start_us == phase.normal_brew_start_us);
    CHECK(detail.status == COFFEE_SHOT_COMPLETE && detail.quality_flags == 0);
    char detail_json[2048] = {};
    CHECK(coffee_shot_json_shot_detail(&detail, detail_json,
        sizeof(detail_json)) != 0 &&
        strstr(detail_json, "\"stop_reason\":\"weight_stop\"") != nullptr &&
        strstr(detail_json, "\"requested_monotonic_us\":120000000") != nullptr &&
        strstr(detail_json, "\"admission_monotonic_us\":121000000") != nullptr &&
        strstr(detail_json, "\"normal_brew_start_us\":148200000") != nullptr);

    coffee_shot_thermal_observation_t recovery = {};
    recovery.at_us = pump_start_us + 7000000ULL;
    coffee_shot_thermal_sample_t &recovery_sample = recovery.sample;
    recovery_sample.sensor_temperature_valid = 1;
    recovery_sample.sensor_temperature_milli_c = 104400;
    recovery_sample.display_offset_valid = 1;
    recovery_sample.display_offset_milli_c = 10000;
    recovery_sample.heater_request_valid = 1;
    recovery_sample.heater_request_permille = 250;
    recovery_sample.heater_actual_valid = 1;
    recovery_sample.heater_actual_permille = 300;
    recovery_sample.heater_owner_id = COFFEE_BREW_OWNER_ID;
    recovery_sample.path_owner_id = COFFEE_BREW_OUTPUT_OWNER_ID;
    recovery_sample.reported_output_flow_valid = 1;
    recovery_sample.reported_output_flow_at_us = recovery.at_us - 100000ULL;
    recovery_sample.reported_output_flow_cg_s = 180;
    recovery_sample.reported_output_flow_source =
        COFFEE_SHOT_FLOW_SOURCE_SCALE_REPORTED;
    recovery_sample.water_load_valid = 1;
    recovery_sample.water_load_milli_g_s = 0;
    recorder.thermal_observation(recovery);
    recovery.at_us = pump_start_us + 96000000ULL;
    recovery_sample.reported_output_flow_at_us = recovery.at_us - 100000ULL;
    recorder.thermal_observation(recovery);
    recovery.at_us = pump_start_us + 96000001ULL;
    recorder.thermal_observation(recovery);
    CHECK(drain(&bridge) == SQLITE_OK);
    CHECK(thermal_row_count(static_cast<sqlite3 *>(coffee_shot_store_test_db(&store)),
        "e2e-shot-1", false, &durable_rows) == SQLITE_OK &&
        durable_rows == 60);
    CHECK(thermal_row_count(static_cast<sqlite3 *>(coffee_shot_store_test_db(&store)),
        "e2e-shot-1", true, &provisional_rows) == SQLITE_OK &&
        provisional_rows == 0);
    coffee_shot_record_t after_recovery = {};
    CHECK(coffee_shot_store_shot_detail(&store, "e2e-shot-1",
        &after_recovery) == SQLITE_OK &&
        after_recovery.status == COFFEE_SHOT_COMPLETE &&
        after_recovery.quality_flags == 0);
    coffee_shot_sample_page_t recording = {};
    CHECK(coffee_shot_store_sample_page(&store, "e2e-shot-1", 0,
        64, &recording) == SQLITE_OK);
    CHECK(read_thermal(&store, "e2e-shot-1", 0,
        64, &recording) == SQLITE_OK);
    CHECK(recording.eof &&
        recording.thermal_eof && recording.thermal_count == 60);
    CHECK(recording.thermal_samples[0].sample.phase ==
            COFFEE_SHOT_THERMAL_PRE_CONTEXT &&
        recording.thermal_samples[0].sample.sensor_temperature_milli_c == 104000 &&
        recording.thermal_samples[0].sample.display_offset_milli_c == 10000 &&
        recording.thermal_samples[0].sample.heater_request_permille == 440 &&
        recording.thermal_samples[0].sample.path_owner_id ==
            COFFEE_BREW_OUTPUT_OWNER_ID);
    CHECK(recording.thermal_samples[30].sample.phase ==
            COFFEE_SHOT_THERMAL_LOADING &&
        recording.thermal_samples[30].sample.water_load_valid &&
        recording.thermal_samples[30].sample.water_load_milli_g_s == 0 &&
        recording.thermal_samples[30].sample.water_load_source ==
            COFFEE_SHOT_WATER_LOAD_NONE);
    CHECK(recording.thermal_samples[55].sample.phase ==
            COFFEE_SHOT_THERMAL_EXTRACTION &&
        recording.thermal_samples[56].sample.phase ==
            COFFEE_SHOT_THERMAL_EXTRACTION &&
        recording.thermal_samples[56].sample.lost_before == 1 &&
        recording.thermal_samples[56].sample.reported_output_flow_cg_s == 180 &&
        recording.thermal_samples[56].sample.reported_output_flow_source ==
            COFFEE_SHOT_FLOW_SOURCE_SCALE_REPORTED &&
        recording.thermal_samples[56].sample.pump_inlet_estimate_milli_g_s == 1450 &&
        recording.thermal_samples[56].sample.pump_inlet_estimate_source ==
            COFFEE_SHOT_FLOW_SOURCE_PUMP_MODEL &&
        recording.thermal_samples[56].sample.water_load_milli_g_s == 1300 &&
        recording.thermal_samples[56].sample.water_load_valid &&
        recording.thermal_samples[56].sample.water_load_source ==
            COFFEE_SHOT_WATER_LOAD_INITIAL_1P3_G_S);
    CHECK(recording.thermal_samples[59].sample.phase ==
            COFFEE_SHOT_THERMAL_CLOSE &&
        recording.thermal_samples[59].sample.close_reason ==
            COFFEE_SHOT_THERMAL_CLOSE_RECOVERY_COMPLETE);
    CHECK(recording.count != recording.thermal_count);
    // History uses request-to-start and stop-to-tail context only. Verify
    // the SQL projection against the unabridged recording across pages.
    coffee_shot_thermal_record_t window[8] = {};
    uint16_t plotted = 0, page_count = 0;
    uint8_t window_eof = 0;
    uint16_t next = 0;
    do {
        CHECK(coffee_shot_store_thermal_page(&store, "e2e-shot-1", 0,
            plotted, 8, true, window, &page_count, &window_eof) == SQLITE_OK);
        CHECK(window_eof || page_count);
        for (unsigned i = 0; i < page_count; ++i) {
            while (next < recording.thermal_count) {
                const auto at = recording.thermal_samples[next].at_us;
                if ((at >= requested_us && at < pump_start_us) ||
                    (at >= detail.end_monotonic_us && at <= detail.scale_tail_end_us)) break;
                ++next;
            }
            CHECK(next < recording.thermal_count &&
                window[i].trace_index == recording.thermal_samples[next++].trace_index);
            ++plotted;
        }
    } while (!window_eof);
    CHECK(plotted >= 25 && plotted < recording.thermal_count);
    char recording_json[8192] = {};
    char thermal_json[8192] = {};
    char expected_prefix[128] = {};
    uint32_t recording_next = 0;
    uint8_t recording_eof = 0;
    const size_t recording_length = coffee_shot_json_sample_page_columns_bounded(
        &recording, 0, recording_json, sizeof(recording_json),
        &recording_next, &recording_eof);
    const int recording_prefix_length = snprintf(expected_prefix,
        sizeof(expected_prefix),
        "{\"offset\":0,\"next_offset\":%u,\"eof\":%s,\"items\":[",
        static_cast<unsigned>(recording.count),
        recording_eof ? "true" : "false");
    CHECK(recording_length != 0 && recording_eof == recording.eof &&
        recording_next == recording.count && recording_prefix_length > 0 &&
        static_cast<size_t>(recording_prefix_length) < sizeof(expected_prefix) &&
        strncmp(recording_json, expected_prefix,
            static_cast<size_t>(recording_prefix_length)) == 0 &&
        strlen(recording_json) >= 2 &&
        strcmp(recording_json + strlen(recording_json) - 2, "]}") == 0 &&
        strstr(recording_json, "thermal_") == nullptr);

    uint32_t thermal_next = 0;
    uint8_t thermal_eof = 0;
    const size_t thermal_length = coffee_shot_json_thermal_page_columns_bounded(
        &recording, 0, thermal_json, sizeof(thermal_json), &thermal_next,
        &thermal_eof);
    const int thermal_prefix_length = snprintf(expected_prefix,
        sizeof(expected_prefix),
        "{\"offset\":0,\"next_offset\":%u,\"eof\":%s,\"items\":[",
        static_cast<unsigned>(recording.thermal_count),
        thermal_eof ? "true" : "false");
    CHECK(thermal_length != 0 && thermal_eof == recording.thermal_eof &&
        thermal_next == recording.thermal_count && thermal_prefix_length > 0 &&
        static_cast<size_t>(thermal_prefix_length) < sizeof(expected_prefix) &&
        strncmp(thermal_json, expected_prefix,
            static_cast<size_t>(thermal_prefix_length)) == 0 &&
        strlen(thermal_json) >= 2 &&
        strcmp(thermal_json + strlen(thermal_json) - 2, "]}") == 0 &&
        strstr(thermal_json, "104000") != nullptr);

    uint32_t sample_offset = 0;
    uint32_t sample_total = 0;
    uint8_t sample_eof = 0;
    do {
        coffee_shot_sample_page_t sample_page = {};
        CHECK(coffee_shot_store_sample_page(&store, "e2e-shot-1",
            sample_offset, 16, &sample_page) == SQLITE_OK);
        char sample_json[8192] = {};
        uint32_t next = 0;
        CHECK(coffee_shot_json_sample_page_columns_bounded(&sample_page,
            sample_offset, sample_json, sizeof(sample_json), &next,
            &sample_eof) != 0 && next == sample_offset + sample_page.count &&
            sample_eof == sample_page.eof);
        for (uint16_t i = 0; i < sample_page.count; ++i)
            CHECK(sample_page.samples[i].index == sample_offset + i);
        sample_total += sample_page.count;
        sample_offset = next;
    } while (!sample_eof);
    CHECK(sample_total == recording.count);

    uint32_t thermal_offset = 0;
    uint32_t thermal_total = 0;
    thermal_eof = 0;
    do {
        coffee_shot_sample_page_t thermal_page = {};
        CHECK(read_thermal(&store, "e2e-shot-1",
            thermal_offset, 16, &thermal_page) == SQLITE_OK);
        char thermal_page_json[8192] = {};
        uint32_t next = 0;
        uint8_t eof = 0;
        CHECK(coffee_shot_json_thermal_page_columns_bounded(&thermal_page,
            thermal_offset, thermal_page_json, sizeof(thermal_page_json),
            &next, &eof) != 0 && next == thermal_offset +
                thermal_page.thermal_count && eof == thermal_page.thermal_eof);
        for (uint16_t i = 0; i < thermal_page.thermal_count; ++i)
            CHECK(thermal_page.thermal_samples[i].trace_index ==
                thermal_offset + i);
        thermal_total += thermal_page.thermal_count;
        thermal_offset = next;
        thermal_eof = eof;
    } while (!thermal_eof);
    CHECK(thermal_total == recording.thermal_count);

    // A later request closes the completed shot's recovery immediately with
    // NEW_SHOT. A mode interruption closes its own trace with the mode reason.
    const uint64_t second_request_us = 250000000;
    const uint64_t second_start_us = 251250000;
    recorder.native_request(second_request_us);
    recorder.native_admission(second_request_us + 1000000ULL);
    recorder.native_start(second_start_us);
    recorder.transport_gap(second_start_us + 2000000ULL,
        COFFEE_SHOT_QUALITY_TELEMETRY_GAP);
    recorder.qualified_cycle(second_start_us + 3000000ULL, 94.0f, 10.0f, true);
    recorder.native_stop(second_start_us + 6000000ULL,
        COFFEE_SHOT_COMPLETE, COFFEE_SHOT_THERMAL_CLOSE_NONE, "manual_stop");
    bridge.capacity = bridge.count;  // Preserve terminal, drop optional close.
    recorder.native_request(second_start_us + 7000000ULL);
    bridge.capacity = sizeof(bridge.queue) / sizeof(bridge.queue[0]);
    coffee_shot_thermal_observation_t retry_close = {};
    retry_close.at_us = second_start_us + 8000000ULL;
    recorder.thermal_observation(retry_close);
    CHECK(drain(&bridge) == SQLITE_OK);
    CHECK(coffee_shot_store_shot_detail(&store, "e2e-shot-2", &detail) ==
        SQLITE_OK && detail.status == COFFEE_SHOT_INCOMPLETE &&
        (detail.quality_flags & COFFEE_SHOT_QUALITY_TELEMETRY_GAP) &&
        detail.end_monotonic_us == second_start_us + 6000000ULL &&
        strcmp(detail.stop_reason, "manual_stop") == 0);
    coffee_shot_sample_page_t preempted = {};
    CHECK(read_thermal(&store, "e2e-shot-2", 0,
        64, &preempted) == SQLITE_OK && preempted.thermal_count == 1 &&
        preempted.thermal_samples[0].sample.phase == COFFEE_SHOT_THERMAL_CLOSE &&
        preempted.thermal_samples[0].sample.close_reason ==
            COFFEE_SHOT_THERMAL_CLOSE_NEW_SHOT &&
        preempted.thermal_samples[0].sample.lost_before == 1);
    recorder.native_cancel(second_start_us + 8000000ULL);

    const uint64_t third_request_us = 280000000;
    const uint64_t third_start_us = 281250000;
    recorder.native_request(third_request_us);
    recorder.native_admission(third_request_us + 1000000ULL);
    recorder.native_start(third_start_us);
    for (uint64_t elapsed = 1000000ULL; elapsed <= 5000000ULL;
         elapsed += 1000000ULL)
        recorder.qualified_cycle(third_start_us + elapsed,
            94.0f, 10.0f, false);
    recorder.native_stop(third_start_us + 6000000ULL,
        COFFEE_SHOT_INTERRUPTED, COFFEE_SHOT_THERMAL_CLOSE_STEAM);
    CHECK(drain(&bridge) == SQLITE_OK);
    CHECK(coffee_shot_store_shot_detail(&store, "e2e-shot-3", &detail) ==
        SQLITE_OK && detail.status == COFFEE_SHOT_INTERRUPTED);
    coffee_shot_sample_page_t mode_closed = {};
    CHECK(read_thermal(&store, "e2e-shot-3", 0,
        64, &mode_closed) == SQLITE_OK && mode_closed.thermal_count >= 1 &&
        mode_closed.thermal_samples[mode_closed.thermal_count - 1].sample.phase ==
            COFFEE_SHOT_THERMAL_CLOSE &&
        mode_closed.thermal_samples[mode_closed.thermal_count - 1].sample.close_reason ==
            COFFEE_SHOT_THERMAL_CLOSE_STEAM);

    const uint64_t cancelled_request_us = 300000000ULL;
    coffee_shot_start_t cancelled_start = {};
    snprintf(cancelled_start.id, sizeof(cancelled_start.id),
             "cancel-loading");
    snprintf(cancelled_start.recipe_id, sizeof(cancelled_start.recipe_id),
             "%s", bridge.selected.id);
    cancelled_start.recipe_revision = bridge.selected.revision;
    snprintf(cancelled_start.runtime_id, sizeof(cancelled_start.runtime_id),
             "runtime-e2e");
    snprintf(cancelled_start.firmware_revision,
             sizeof(cancelled_start.firmware_revision), "firmware-e2e");
    snprintf(cancelled_start.profile_revision,
             sizeof(cancelled_start.profile_revision), "profile-e2e");
    cancelled_start.requested_monotonic_us = cancelled_request_us;
    cancelled_start.start_monotonic_us = cancelled_request_us;
    recorder.native_request(cancelled_request_us, cancelled_start.id,
                            &cancelled_start);
    recorder.native_admission(cancelled_request_us + 1000000ULL);
    CHECK(drain(&bridge) == SQLITE_OK);
    for (uint32_t index = 0; index < 20; ++index) {
        coffee_shot_thermal_observation_t streamed = {};
        streamed.at_us = cancelled_request_us + 2000000ULL +
            static_cast<uint64_t>(index) * 1000000ULL;
        streamed.sample.sensor_temperature_valid = 1;
        streamed.sample.sensor_temperature_milli_c = 104000 +
            static_cast<int32_t>(index);
        streamed.sample.display_offset_valid = 1;
        streamed.sample.display_offset_milli_c = 10000;
        streamed.sample.heater_actual_valid = 1;
        streamed.sample.heater_actual_permille = 400;
        recorder.thermal_observation(streamed);
        CHECK(drain(&bridge) == SQLITE_OK);
    }
    int cancelled_rows = -1;
    CHECK(thermal_row_count(static_cast<sqlite3 *>(coffee_shot_store_test_db(&store)),
        "cancel-loading", true, &cancelled_rows) == SQLITE_OK &&
        cancelled_rows == 20);
    CHECK(thermal_row_count(static_cast<sqlite3 *>(coffee_shot_store_test_db(&store)),
        "cancel-loading", false, &cancelled_rows) == SQLITE_OK &&
        cancelled_rows == 0);
    CHECK(coffee_shot_store_shot_detail(&store, "cancel-loading", &detail) ==
        SQLITE_NOTFOUND);
    recorder.native_cancel(cancelled_request_us + 23000000ULL);
    CHECK(drain(&bridge) == SQLITE_OK);
    CHECK(thermal_row_count(static_cast<sqlite3 *>(coffee_shot_store_test_db(&store)),
        "cancel-loading", true, &cancelled_rows) == SQLITE_OK &&
        cancelled_rows == 0);
    CHECK(thermal_row_count(static_cast<sqlite3 *>(coffee_shot_store_test_db(&store)),
        "cancel-loading", false, &cancelled_rows) == SQLITE_OK &&
        cancelled_rows == 0);
    CHECK(coffee_shot_store_shot_detail(&store, "cancel-loading", &detail) ==
        SQLITE_NOTFOUND);

    coffee_shot_start_t known_fit_start = {};
    CHECK(store_synthetic_thermal_shot(&store, &bridge.selected,
        "known-fit-shot", 2U, 25U, &known_fit_start) == 0);
    coffee_temperature_learning_state_t thermal_state = {};
    CHECK(coffee_shot_store_temperature_learning_load(&store, &thermal_state) ==
        SQLITE_OK);
    const uint32_t seed_delay = thermal_state.heater_delay_ms;
    CHECK(process_synthetic_terminal(&store, &known_fit_start,
        25U, COFFEE_SHOT_COMPLETE, COFFEE_SHOT_THERMAL_CLOSE_NONE,
        &thermal_state) == 1);
    CHECK(coffee_shot_store_shot_detail(&store, "known-fit-shot", &detail) ==
        SQLITE_OK && detail.status == COFFEE_SHOT_COMPLETE &&
        detail.identity.requested_monotonic_us == 1000000000ULL &&
        detail.identity.admission_monotonic_us == 1000500000ULL &&
        detail.start_monotonic_us == 1001000000ULL);
    CHECK(coffee_shot_store_temperature_learning_load(&store, &thermal_state) ==
        SQLITE_OK && thermal_state.thermal_fit_shot_id[0] == '\0' &&
        !thermal_state.thermal_model_available);
    CHECK(process_synthetic_recovery(&store, &known_fit_start, 2U, 25U, 90U,
        false, &thermal_state));
    CHECK(coffee_shot_store_temperature_learning_load(&store, &thermal_state) ==
        SQLITE_OK && thermal_state.thermal_fit_shot_id[0] == '\0');
    // Regression: a fit used to reread the entire shot for each delay,
    // starving recording of the next shot. Count real SQL reads at close.
    unsigned reads[2] = {};
    auto trace = [](unsigned, void *data, void *, void *sql) -> int {
        auto *counts = static_cast<unsigned *>(data);
        const auto *text = static_cast<const char *>(sql);
        if (strstr(text, "FROM shot_thermal_samples ")) ++counts[0];
        if (strstr(text, "FROM shot_samples ")) ++counts[1];
        return 0;
    };
    auto *connection = static_cast<sqlite3 *>(coffee_shot_store_test_db(&store));
    CHECK(sqlite3_trace_v2(connection, SQLITE_TRACE_STMT, trace, reads) == SQLITE_OK);
    CHECK(process_synthetic_close(&store, &known_fit_start, 25U, 90U,
        COFFEE_SHOT_THERMAL_CLOSE_RECOVERY_COMPLETE, &thermal_state) == 1);
    CHECK(sqlite3_trace_v2(connection, 0, nullptr, nullptr) == SQLITE_OK);
    CHECK(reads[0] == 3 && reads[1] == 0);
    CHECK(coffee_shot_store_temperature_learning_load(&store, &thermal_state) ==
        SQLITE_OK && thermal_state.thermal_model_available &&
        (thermal_state.thermal_fit_reason == COFFEE_THERMAL_FIT_ACCEPTED ||
         thermal_state.thermal_fit_reason ==
             COFFEE_THERMAL_FIT_DELAY_UNIDENTIFIABLE) &&
        thermal_state.heater_gain_micro_c_s > 760000U &&
        thermal_state.heater_gain_micro_c_s < 930000U &&
        thermal_state.thermal_fit_sample_count >= 100U &&
        strcmp(thermal_state.thermal_fit_shot_id, "known-fit-shot") == 0 &&
        strcmp(thermal_state.thermal_fit_recipe_id, bridge.selected.id) == 0);
    if (thermal_state.thermal_fit_reason == COFFEE_THERMAL_FIT_ACCEPTED)
        CHECK(thermal_state.heater_delay_ms >= 16000U &&
              thermal_state.heater_delay_ms <= 18000U);
    else
        CHECK(thermal_state.heater_delay_ms == seed_delay);
    const uint32_t known_revision = thermal_state.revision;
    coffee_shot_store_close(&store);
    CHECK(coffee_shot_store_open(&store, path) == SQLITE_OK);
    CHECK(coffee_shot_store_temperature_learning_load(&store, &thermal_state) ==
        SQLITE_OK && thermal_state.thermal_model_available &&
        thermal_state.revision == known_revision &&
        strcmp(thermal_state.thermal_fit_shot_id, "known-fit-shot") == 0);

    coffee_shot_start_t constant_fit_start = {};
    CHECK(store_synthetic_thermal_shot(&store, &bridge.selected,
        "constant-fit-shot", 1U, 25U, &constant_fit_start) == 0);
    const uint32_t retained_delay = thermal_state.heater_delay_ms;
    CHECK(process_synthetic_terminal(&store, &constant_fit_start,
        25U, COFFEE_SHOT_COMPLETE, COFFEE_SHOT_THERMAL_CLOSE_NONE,
        &thermal_state) == 1);
    CHECK(process_synthetic_recovery(&store, &constant_fit_start, 1U, 25U, 90U,
        false, &thermal_state));
    CHECK(process_synthetic_close(&store, &constant_fit_start, 25U, 90U,
        COFFEE_SHOT_THERMAL_CLOSE_RECOVERY_COMPLETE, &thermal_state) == 1);
    CHECK(coffee_shot_store_temperature_learning_load(&store, &thermal_state) ==
        SQLITE_OK);
    CHECK(thermal_state.thermal_model_available &&
        thermal_state.thermal_fit_reason ==
            COFFEE_THERMAL_FIT_DELAY_UNIDENTIFIABLE &&
        thermal_state.heater_delay_ms == retained_delay &&
        thermal_state.heater_gain_micro_c_s > 760000U &&
        thermal_state.heater_gain_micro_c_s < 930000U &&
        strcmp(thermal_state.thermal_fit_shot_id, "constant-fit-shot") == 0);

    const uint32_t retained_gain = thermal_state.heater_gain_micro_c_s;
    const uint32_t retained_model_delay = thermal_state.heater_delay_ms;
    coffee_shot_start_t short_start = {};
    CHECK(store_synthetic_thermal_shot(&store, &bridge.selected,
        "short-uninformative-shot", 2U, 2U, &short_start) == 0);
    CHECK(process_synthetic_terminal(&store, &short_start,
        25U, COFFEE_SHOT_COMPLETE, COFFEE_SHOT_THERMAL_CLOSE_NONE,
        &thermal_state) == 1);
    CHECK(coffee_shot_store_shot_detail(&store, "short-uninformative-shot",
        &detail) == SQLITE_OK && detail.status == COFFEE_SHOT_COMPLETE);
    CHECK(process_synthetic_close(&store, &short_start, 25U, 0U,
        COFFEE_SHOT_THERMAL_CLOSE_RECOVERY_COMPLETE, &thermal_state) == 1);
    CHECK(coffee_shot_store_temperature_learning_load(&store, &thermal_state) ==
        SQLITE_OK && thermal_state.thermal_model_available &&
        thermal_state.thermal_fit_reason != COFFEE_THERMAL_FIT_ACCEPTED &&
        thermal_state.thermal_fit_reason !=
            COFFEE_THERMAL_FIT_DELAY_UNIDENTIFIABLE &&
        thermal_state.heater_gain_micro_c_s == retained_gain &&
        thermal_state.heater_delay_ms == retained_model_delay);

    coffee_shot_start_t mode_close_start = {};
    CHECK(store_synthetic_thermal_shot(&store, &bridge.selected,
        "complete-mode-close-shot", 2U, 25U, &mode_close_start) == 0);
    CHECK(process_synthetic_terminal(&store, &mode_close_start,
        25U, COFFEE_SHOT_COMPLETE, COFFEE_SHOT_THERMAL_CLOSE_NONE,
        &thermal_state) == 1);
    CHECK(process_synthetic_recovery(&store, &mode_close_start, 2U, 25U, 20U,
        false, &thermal_state));
    CHECK(process_synthetic_close(&store, &mode_close_start, 25U, 20U,
        COFFEE_SHOT_THERMAL_CLOSE_STEAM, &thermal_state) == 1);
    CHECK(coffee_shot_store_shot_detail(&store,
        "complete-mode-close-shot", &detail) == SQLITE_OK &&
        detail.status == COFFEE_SHOT_COMPLETE);
    CHECK(coffee_shot_store_temperature_learning_load(&store, &thermal_state) ==
        SQLITE_OK && strcmp(thermal_state.thermal_fit_shot_id,
            "complete-mode-close-shot") == 0 &&
        thermal_state.thermal_fit_sample_count == 45U);

    const uint32_t before_interrupted_gain =
        thermal_state.heater_gain_micro_c_s;
    coffee_shot_start_t steam_start = {};
    CHECK(store_synthetic_thermal_shot(&store, &bridge.selected,
        "steam-preempted-shot", 2U, 25U, &steam_start) == 0);
    CHECK(process_minimum_duration_sample(&store, &steam_start,
        &thermal_state) == 1);
    CHECK(process_synthetic_terminal(&store, &steam_start,
        25U, COFFEE_SHOT_INTERRUPTED, COFFEE_SHOT_THERMAL_CLOSE_STEAM,
        &thermal_state, 3U) == 1);
    const int interrupted_detail_rc = coffee_shot_store_shot_detail(&store,
        "steam-preempted-shot", &detail);
    CHECK(interrupted_detail_rc == SQLITE_OK &&
          detail.status == COFFEE_SHOT_INTERRUPTED);
    CHECK(process_synthetic_recovery(&store, &steam_start, 2U, 25U, 5U, true,
        &thermal_state));
    CHECK(process_synthetic_close(&store, &steam_start, 25U, 5U,
        COFFEE_SHOT_THERMAL_CLOSE_STEAM, &thermal_state) == 1);
    CHECK(coffee_shot_store_temperature_learning_load(&store, &thermal_state) ==
        SQLITE_OK);
    CHECK(thermal_state.heater_gain_micro_c_s ==
            before_interrupted_gain && thermal_state.thermal_fit_reason ==
            COFFEE_THERMAL_FIT_MODE_PREEMPTED &&
        strcmp(thermal_state.thermal_fit_shot_id, "steam-preempted-shot") == 0);
    CHECK(coffee_shot_store_temperature_learning_reset(&store,
        COFFEE_THERMAL_MODEL_PROFILE_KEY, &thermal_state) == SQLITE_OK &&
        !thermal_state.thermal_model_available &&
        thermal_state.heater_gain_micro_c_s ==
            COFFEE_THERMAL_MODEL_SEED_GAIN_MICRO_C_S &&
        thermal_state.heater_delay_ms == COFFEE_THERMAL_MODEL_SEED_DELAY_MS);
    coffee_shot_store_close(&store);
    CHECK(coffee_shot_store_open(&store, path) == SQLITE_OK);
    CHECK(sqlite3_exec(static_cast<sqlite3 *>(coffee_shot_store_test_db(&store)),
        "ALTER TABLE shots DROP COLUMN admission_monotonic_us;"
        "ALTER TABLE shots DROP COLUMN requested_monotonic_us;"
        "DROP INDEX shot_thermal_samples_by_time;"
        "DROP TABLE shot_thermal_samples;"
        DROP_THERMAL_MODEL_COLUMNS
        "ALTER TABLE recipe_revisions DROP COLUMN profile_kind;"
        "ALTER TABLE recipe_revisions DROP COLUMN stage_count;"
        "ALTER TABLE recipe_revisions DROP COLUMN profile_program;"
        "ALTER TABLE recipe_revisions DROP COLUMN pressurized_bloom_duration_s;"
        "DROP TABLE recipe_profile_text_chunks;"
        "ALTER TABLE shots DROP COLUMN stage_trace;"
        "ALTER TABLE shots DROP COLUMN stop_reason;"
        "DROP INDEX shots_by_utc_id;"
        "DROP TABLE shot_reviews;"
        "PRAGMA user_version=13;", nullptr, nullptr, nullptr) == SQLITE_OK);
    coffee_shot_store_close(&store);
    CHECK(coffee_shot_store_open(&store, path) == SQLITE_OK);
    coffee_shot_record_t migrated = {};
    CHECK(coffee_shot_store_shot_detail(&store, "e2e-shot-1", &migrated) ==
        SQLITE_OK && migrated.status == COFFEE_SHOT_COMPLETE &&
        migrated.stop_reason[0] == '\0' &&
        migrated.start_monotonic_us == pump_start_us &&
        migrated.identity.requested_monotonic_us == 0 &&
        migrated.identity.admission_monotonic_us == 0 &&
        migrated.preinfusion.has_normal_brew_start_us &&
        migrated.preinfusion.normal_brew_start_us == phase.normal_brew_start_us);
    coffee_shot_store_close(&store);
    char journal[272] = {};
    snprintf(journal, sizeof(journal), "%s-journal", path);
    unlink(path);
    unlink(journal);
    rmdir(directory);
    return 0;
}

static int test_stable_scale_policy_and_machine_end() {
    char directory[] = "/tmp/coffee-scale-policy-XXXXXX";
    CHECK(mkdtemp(directory) != nullptr);
    char path[256] = {};
    snprintf(path, sizeof(path), "%s/coffee.sqlite3", directory);
    extern coffee_shot_store_t &test_database();
    auto &store = test_database();
    CHECK(coffee_shot_store_open(&store, path) == SQLITE_OK);
    coffee_shot_recipe_input_t recipe = {};
    snprintf(recipe.id, sizeof(recipe.id), "policy-recipe");
    snprintf(recipe.name, sizeof(recipe.name), "Policy replay");
    snprintf(recipe.coffee_kind, sizeof(recipe.coffee_kind), "espresso");
    snprintf(recipe.coffee_beans, sizeof(recipe.coffee_beans), "Replay blend");
    recipe.coffee_weight_g = 18.0f;
    recipe.grind_number = 8;
    recipe.grind_letter = 'D';
    recipe.target_time_s = 28.0f;
    recipe.target_output_g = 36.0f;
    recipe.pump_strength_percent = 100;
    RecorderBridge bridge = {};
    bridge.store = &store;
    bridge.capacity = sizeof(bridge.queue) / sizeof(bridge.queue[0]);
    CHECK(coffee_shot_store_recipe_create(&store, &recipe,
        &bridge.selected) == SQLITE_OK);
    CHECK(coffee_shot_store_recipe_select(&store, recipe.id, 1,
        &bridge.selected) == SQLITE_OK);

    CoffeeShotRecorder recorder{};
    recorder.configure(recorder_enqueue, &bridge, recorder_start, &bridge);
    const uint64_t start_us = 10000000;
    recorder.qualified_cycle(start_us - 2000000, 92.0f, 0.0f, false);
    const uint8_t address[6] = {0x10, 0x21, 0x32, 0x43, 0x54, 0x65};
    const uint8_t other_address[6] = {0x65, 0x54, 0x43, 0x32, 0x21, 0x10};
    coffee_shot_scale_event_t selected = scale_quality(
        COFFEE_SHOT_SCALE_REASON_DEVICE_SELECTION, start_us - 1100000,
        1, 1, address, COFFEE_SHOT_SCALE_QUALITY_DEVICE_SELECTION);
    recorder.scale_event(selected);
    recorder.advance_scale_watermark(selected.received_us);
    coffee_shot_scale_event_t ready = scale_quality(
        COFFEE_SHOT_SCALE_REASON_STREAM_READY, start_us - 1000000,
        1, 1, address, 0);
    recorder.scale_event(ready);
    recorder.advance_scale_watermark(ready.received_us);
    coffee_scale_processor_t processor = {};
    coffee_scale_processor_init(&processor);
    CHECK(coffee_scale_processor_new_generation(&processor) == 1);
    uint32_t scale_sequence = 0;
    const uint64_t baseline_times[] = {
        start_us - 700000, start_us - 600000, start_us - 500000,
        start_us - 400000, start_us - 300000, start_us - 200000,
    };
    for (size_t i = 0; i < sizeof(baseline_times) / sizeof(baseline_times[0]); ++i)
        CHECK(feed_policy_scale(&recorder, &processor, &bridge, address,
            baseline_times[i], 8200, (uint8_t)i, &scale_sequence));

    const uint64_t machine_times[] = {
        start_us, start_us + 200000, start_us + 400000,
        start_us + 600000, start_us + 800000,
    };
    recorder.qualified_cycle(machine_times[0], 94.0f, 10.0f, true);
    CHECK(drain(&bridge) == SQLITE_OK);
    coffee_shot_scale_event_t startup_tare = scale_quality(
        COFFEE_SHOT_SCALE_REASON_TARE_SUBMITTED, start_us + 10000, 1, 1,
        address, COFFEE_SHOT_SCALE_QUALITY_TARE);
    startup_tare.request_id = 1;
    startup_tare.detail_status = COFFEE_SHOT_SCALE_TARE_AT_SHOT_START;
    recorder.scale_event(startup_tare);
    recorder.advance_scale_watermark(startup_tare.received_us);
    CHECK(feed_policy_scale(&recorder, &processor, &bridge, address,
        start_us + 20000, 8200, 0x10, &scale_sequence));
    coffee_shot_live_summary_t live = {};
    recorder.live_summary(&live);
    CHECK(!live.has_last_weight_delta);
    CHECK(feed_policy_scale(&recorder, &processor, &bridge, address,
        start_us + 40000, 0, 0x11, &scale_sequence));
    CHECK(feed_policy_scale(&recorder, &processor, &bridge, address,
        start_us + 50000, 0, 0x12, &scale_sequence));
    startup_tare.reason = COFFEE_SHOT_SCALE_REASON_TARE_VERIFIED;
    startup_tare.received_us = start_us + 50000;
    startup_tare.detail_status = 0;
    recorder.scale_event(startup_tare);
    recorder.advance_scale_watermark(startup_tare.received_us);
    const int32_t machine_weights[] = {30, 30, 30, 30, 200, 200, 200, 200};
    for (size_t i = 0; i < 8; ++i) {
        const uint64_t at_us = start_us + 100000 + i * 100000;
        CHECK(feed_policy_scale(&recorder, &processor, &bridge, address,
            at_us, machine_weights[i], (uint8_t)(0x20 + i), &scale_sequence));
        if (i == 1) recorder.qualified_cycle(start_us + 200000, 94.5f, 10.0f, true);
        else if (i == 3) recorder.qualified_cycle(start_us + 400000, 95.0f, 10.0f, true);
        else if (i == 5) recorder.qualified_cycle(start_us + 600000, 95.5f, 10.0f, true);
        else if (i == 7) recorder.qualified_cycle(start_us + 800000, 96.0f, 10.0f, true);
        if (i == 1 || i == 3 || i == 5 || i == 7)
            CHECK(drain(&bridge) == SQLITE_OK);
    }
    const uint64_t machine_end_us = start_us + 5400000;
    recorder.live_summary(&live);
    CHECK(live.phase == COFFEE_SHOT_LIVE_MACHINE && live.scale_eligible &&
          live.has_cup_onset && live.cup_onset_us == start_us + 200000 &&
          live.has_last_weight_delta && live.last_weight_delta_cg == 200);
    for (uint64_t at_us = start_us + 900000;
         at_us <= machine_end_us; at_us += 100000)
        CHECK(feed_policy_scale(&recorder, &processor, &bridge, address,
            at_us, 300, (uint8_t)(at_us / 100000), &scale_sequence));

    recorder.qualified_cycle(machine_end_us, 96.5f, 10.0f, false);
    CHECK(drain(&bridge) == SQLITE_OK);
    coffee_shot_page_t shots = {};
    coffee_shot_record_t detail = {};
    CHECK(coffee_shot_store_shot_detail(&store, "e2e-shot-1", &detail) ==
          SQLITE_NOTFOUND);
    CHECK(coffee_shot_store_shot_page(&store, 0, 8, &shots) == SQLITE_OK &&
          shots.count == 0);
    coffee_shot_sample_page_t machine_samples = {};
    CHECK(coffee_shot_store_sample_page(&store, "e2e-shot-1", 0, 16,
        &machine_samples) == SQLITE_NOTFOUND);
    recorder.live_summary(&live);
    CHECK(live.phase == COFFEE_SHOT_LIVE_TAIL && live.has_machine_end &&
          live.machine_end_us == machine_end_us && live.has_cup_onset &&
          live.cup_onset_us == start_us + 200000);

    // A conversion from just before valve close can arrive after the machine
    // terminal, while subsequent scale readings still belong to its drip tail.
    coffee_pressure_event_t delayed_tail_pressure = {};
    delayed_tail_pressure.kind = COFFEE_PRESSURE_EVENT_SAMPLE;
    delayed_tail_pressure.received_us = machine_end_us - 50000;
    delayed_tail_pressure.generation = 1;
    delayed_tail_pressure.sequence = 1;
    delayed_tail_pressure.has_sample = true;
    delayed_tail_pressure.pressure_valid = true;
    delayed_tail_pressure.has_filtered_pressure = true;
    delayed_tail_pressure.raw_pressure_millibar = 8100;
    delayed_tail_pressure.filtered_pressure_millibar = 8000;
    delayed_tail_pressure.calibration_version = 1;
    recorder.pressure_event(delayed_tail_pressure);
    recorder.advance_pressure_watermark(machine_end_us + 1);
    CHECK(drain(&bridge) == SQLITE_OK);

    coffee_pressure_event_t finishing_pressure = delayed_tail_pressure;
    finishing_pressure.received_us = machine_end_us + 100000;
    finishing_pressure.sequence = 3;
    finishing_pressure.raw_pressure_millibar = 0;
    finishing_pressure.filtered_pressure_millibar = 0;
    recorder.pressure_event(finishing_pressure);
    recorder.qualified_cycle(machine_end_us + 100000, 96.5f, 10.0f, false);
    CHECK(drain(&bridge) == SQLITE_OK);

    const uint64_t tail_end_us = machine_end_us + 2400000;
    recorder.stale_machine(machine_end_us + 500000);
    recorder.transport_gap(machine_end_us + 600000, COFFEE_SHOT_QUALITY_TELEMETRY_GAP);
    for (uint64_t at_us = machine_end_us + 100000;
         at_us <= tail_end_us; at_us += 100000) {
        int32_t weight = 300;
        if (at_us == machine_end_us + 100000) weight = 230;
        else if (at_us == machine_end_us + 200000) weight = 260;
        else if (at_us == machine_end_us + 300000) weight = 290;
        CHECK(feed_policy_scale(&recorder, &processor, &bridge, address,
            at_us, weight, (uint8_t)(at_us / 100000), &scale_sequence));
        if (at_us == machine_end_us + 200000) {
            delayed_tail_pressure.received_us = machine_end_us - 25000;
            delayed_tail_pressure.sequence = 2;
            delayed_tail_pressure.raw_pressure_millibar = 8300;
            delayed_tail_pressure.filtered_pressure_millibar = 8200;
            recorder.pressure_event(delayed_tail_pressure);
            recorder.advance_pressure_watermark(at_us);
            CHECK(drain(&bridge) == SQLITE_OK);
        }
        recorder.live_summary(&live);
        if (live.phase != COFFEE_SHOT_LIVE_TAIL) break;
    }
    CHECK(live.phase == COFFEE_SHOT_LIVE_IDLE &&
        live.completed.available && live.completed.sequence != 0 &&
        strcmp(live.completed.shot_id, "e2e-shot-1") == 0 &&
        live.completed.terminal_status == COFFEE_SHOT_COMPLETE &&
        live.completed.scale_tail_reason == COFFEE_SHOT_SCALE_TAIL_STABLE &&
        live.completed.has_final_yield &&
        live.completed.final_yield_cg == 300 &&
        live.completed.quality_flags == 0 &&
        live.completed.scale_quality_flags == 0 &&
        live.completed.machine_end_us == machine_end_us &&
        live.completed.tail_end_us == tail_end_us);
    coffee_pressure_event_t late_finishing_pressure = finishing_pressure;
    late_finishing_pressure.received_us = machine_end_us + 800000;
    late_finishing_pressure.sequence = 4;
    late_finishing_pressure.raw_pressure_millibar = 4200;
    late_finishing_pressure.filtered_pressure_millibar = 4000;
    recorder.pressure_event(late_finishing_pressure);
    recorder.advance_pressure_watermark(tail_end_us + 1);
    CHECK(drain(&bridge) == SQLITE_OK);
    coffee_pressure_event_t after_finishing_pressure = late_finishing_pressure;
    after_finishing_pressure.received_us = tail_end_us + 1;
    after_finishing_pressure.sequence = 5;
    recorder.pressure_event(after_finishing_pressure);
    recorder.advance_pressure_watermark(tail_end_us + 2);
    CHECK(drain(&bridge) == SQLITE_OK);
    coffee_pressure_event_t finishing_pressure_loss = {};
    finishing_pressure_loss.kind = COFFEE_PRESSURE_EVENT_QUALITY;
    finishing_pressure_loss.reason = COFFEE_PRESSURE_REASON_INGRESS_LOSS;
    finishing_pressure_loss.quality_flags =
        COFFEE_PRESSURE_QUALITY_INGRESS_LOSS;
    finishing_pressure_loss.count = 2;
    finishing_pressure_loss.generation = 1;
    finishing_pressure_loss.sequence = 6;
    finishing_pressure_loss.received_us = machine_end_us + 1900000;
    finishing_pressure_loss.loss_first_us = finishing_pressure_loss.received_us;
    finishing_pressure_loss.loss_last_us = tail_end_us + 500000;
    recorder.pressure_event(finishing_pressure_loss);
    recorder.advance_pressure_watermark(tail_end_us + 3);
    CHECK(drain(&bridge) == SQLITE_OK);
    CHECK(coffee_shot_store_shot_detail(&store, "e2e-shot-1", &detail) == SQLITE_OK &&
          detail.status == COFFEE_SHOT_COMPLETE && detail.has_end &&
          detail.end_monotonic_us == machine_end_us &&
          detail.has_scale_tail_reason &&
          detail.scale_tail_reason == COFFEE_SHOT_SCALE_TAIL_STABLE &&
          detail.has_scale_tail_end && detail.scale_tail_end_us == tail_end_us &&
          detail.has_scale_baseline && detail.scale_baseline_weight_cg == 0 &&
          detail.scale_baseline_start_us == start_us + 50000 &&
          detail.has_final_yield && detail.final_yield_cg == 300 &&
          detail.has_cup_duration &&
          detail.cup_duration_us == tail_end_us - (start_us + 200000) &&
          detail.has_last_weight_delta && detail.last_weight_delta_cg == 300);
    CHECK(coffee_shot_store_sample_page(&store, "e2e-shot-1", 0, 16,
        &machine_samples) == SQLITE_OK && machine_samples.count == 2 &&
        machine_samples.samples[0].cycle_count == 5 &&
        machine_samples.samples[1].cycle_count == 1);
    coffee_shot_scale_page_t compact_scale = {};
    CHECK(coffee_shot_store_scale_event_page(&store, "e2e-shot-1", 0, 16,
        &compact_scale) == SQLITE_OK && compact_scale.eof);
    uint16_t trace_samples = 0;
    const uint64_t expected_times[] = {start_us + 800000, machine_end_us,
        machine_end_us + 800000, machine_end_us + 1600000, tail_end_us};
    for (uint16_t i = 0; i < compact_scale.count; ++i) {
        const coffee_shot_scale_event_t &event = compact_scale.events[i].event;
        if (event.kind != COFFEE_SHOT_SCALE_SAMPLE) continue;
        CHECK(trace_samples < sizeof(expected_times) / sizeof(expected_times[0]));
        CHECK(event.received_us == expected_times[trace_samples++]);
    }
    CHECK(trace_samples == sizeof(expected_times) / sizeof(expected_times[0]));
    coffee_shot_pressure_page_t averaged_pressure = {};
    CHECK(coffee_shot_store_pressure_event_page(&store, "e2e-shot-1", 0, 16,
        &averaged_pressure) == SQLITE_OK && averaged_pressure.eof &&
        averaged_pressure.count >= 2);
    bool saw_machine_pressure = false;
    bool saw_open_tail_zero = false;
    bool saw_late_tail_pressure = false;
    bool saw_after_tail_pressure = false;
    bool saw_clipped_tail_loss = false;
    for (uint16_t i = 0; i < averaged_pressure.count; ++i) {
        const coffee_pressure_event_t &event =
            averaged_pressure.events[i].event;
        if (event.raw_pressure_millibar == 8200 &&
            event.filtered_pressure_millibar == 8100)
            saw_machine_pressure = true;
        if (event.received_us == finishing_pressure.received_us &&
            event.pressure_valid && event.filtered_pressure_millibar == 0)
            saw_open_tail_zero = true;
        if (event.received_us == late_finishing_pressure.received_us &&
            event.pressure_valid && event.filtered_pressure_millibar == 4000)
            saw_late_tail_pressure = true;
        if (event.received_us == after_finishing_pressure.received_us)
            saw_after_tail_pressure = true;
        if (event.kind == COFFEE_PRESSURE_EVENT_QUALITY &&
            event.loss_first_us == finishing_pressure_loss.loss_first_us &&
            event.loss_last_us == tail_end_us)
            saw_clipped_tail_loss = true;
    }
    CHECK(saw_machine_pressure && saw_open_tail_zero &&
        saw_late_tail_pressure && !saw_after_tail_pressure &&
        saw_clipped_tail_loss);

    CHECK(feed_policy_scale(&recorder, &processor, &bridge, address,
        start_us + 4000000, 300, 0x70, &scale_sequence));
    const uint64_t timeout_start_us = tail_end_us + 800000;
    CHECK(feed_policy_scale(&recorder, &processor, &bridge, address,
        timeout_start_us - 100000, 300, 0x71, &scale_sequence));
    recorder.qualified_cycle(timeout_start_us, 95.0f, 10.0f, true);
    CHECK(drain(&bridge) == SQLITE_OK);
    recorder.pressure_event(after_finishing_pressure);
    recorder.advance_pressure_watermark(timeout_start_us);
    CHECK(drain(&bridge) == SQLITE_OK);
    recorder.qualified_cycle(timeout_start_us + 100000, 95.0f, 10.0f, true);
    recorder.qualified_cycle(timeout_start_us + 200000, 95.0f, 10.0f, true);
    const uint64_t timeout_end_us = timeout_start_us + 5400000;
    recorder.qualified_cycle(timeout_end_us, 95.0f, 10.0f, false);
    CHECK(drain(&bridge) == SQLITE_OK);
    coffee_shot_record_t timeout_detail = {};
    CHECK(coffee_shot_store_shot_detail(&store, "e2e-shot-2",
        &timeout_detail) == SQLITE_NOTFOUND);
    recorder.advance_scale_watermark(timeout_end_us + 10000000);
    CHECK(drain(&bridge) == SQLITE_OK);
    CHECK(coffee_shot_store_shot_detail(&store, "e2e-shot-2",
        &timeout_detail) == SQLITE_OK && timeout_detail.has_end &&
        timeout_detail.end_monotonic_us == timeout_end_us &&
        timeout_detail.scale_tail_reason == COFFEE_SHOT_SCALE_TAIL_TIMEOUT &&
        timeout_detail.has_scale_tail_end &&
        timeout_detail.scale_tail_end_us == timeout_end_us + 10000000 &&
        !timeout_detail.has_final_yield && !timeout_detail.has_cup_duration &&
        !timeout_detail.has_scale_baseline);

    coffee_shot_scale_event_t reselected = scale_quality(
        COFFEE_SHOT_SCALE_REASON_DEVICE_SELECTION, 34100000, 1, 1,
        address, COFFEE_SHOT_SCALE_QUALITY_DEVICE_SELECTION);
    recorder.scale_event(reselected);
    recorder.advance_scale_watermark(reselected.received_us);
    coffee_shot_scale_event_t reready = scale_quality(
        COFFEE_SHOT_SCALE_REASON_STREAM_READY, 34200000, 1, 1, address, 0);
    recorder.scale_event(reready);
    recorder.advance_scale_watermark(reready.received_us);
    for (uint64_t at_us = 34210000; at_us <= 34270000; at_us += 30000)
        CHECK(feed_policy_scale(&recorder, &processor, &bridge, address,
            at_us, 0, (uint8_t)(at_us / 1000), &scale_sequence));
    for (uint64_t at_us = 34300000; at_us <= 34800000; at_us += 100000)
        CHECK(feed_policy_scale(&recorder, &processor, &bridge, address,
            at_us, 0, (uint8_t)(at_us / 100000), &scale_sequence));
    const uint64_t zero_start_us = 35000000;
    recorder.qualified_cycle(zero_start_us, 95.0f, 10.0f, true);
    CHECK(drain(&bridge) == SQLITE_OK);
    for (uint32_t i = 1; i <= 53; ++i) {
        const uint64_t at_us = zero_start_us + i * 100000ULL;
        CHECK(feed_policy_scale(&recorder, &processor, &bridge, address,
            at_us, 0, (uint8_t)(0x80 + i), &scale_sequence));
        if ((i & 1U) == 0) {
            recorder.qualified_cycle(at_us, 95.0f, 10.0f, true);
            CHECK(drain(&bridge) == SQLITE_OK);
        }
    }
    const uint64_t zero_machine_end_us = zero_start_us + 5400000;
    recorder.qualified_cycle(zero_machine_end_us, 95.0f, 10.0f, false);
    CHECK(drain(&bridge) == SQLITE_OK);
    for (uint64_t at_us = zero_machine_end_us + 100000;
         at_us <= zero_machine_end_us + 2300000; at_us += 100000)
        CHECK(feed_policy_scale(&recorder, &processor, &bridge, address,
            at_us, 0, (uint8_t)(at_us / 100000), &scale_sequence));
    coffee_shot_record_t zero_detail = {};
    CHECK(coffee_shot_store_shot_detail(&store, "e2e-shot-3",
        &zero_detail) == SQLITE_OK);
    CHECK(zero_detail.status == COFFEE_SHOT_COMPLETE && zero_detail.has_end &&
        zero_detail.end_monotonic_us == zero_machine_end_us &&
        zero_detail.has_scale_baseline && zero_detail.scale_baseline_weight_cg == 0 &&
        !zero_detail.has_cup_onset &&
        zero_detail.scale_tail_reason == COFFEE_SHOT_SCALE_TAIL_STABLE &&
        zero_detail.has_final_yield && zero_detail.final_yield_cg == 0 &&
        !zero_detail.has_cup_duration);
    const uint64_t machine_only_start = 45000000;
    coffee_shot_scale_event_t disconnected = scale_quality(
        COFFEE_SHOT_SCALE_REASON_DISCONNECT, machine_only_start - 100000,
        1, 1, address, 0);
    recorder.scale_event(disconnected);
    recorder.advance_scale_watermark(disconnected.received_us);
    recorder.qualified_cycle(machine_only_start, 94.0f, 10.0f, true);
    CHECK(drain(&bridge) == SQLITE_OK);
    recorder.qualified_cycle(machine_only_start + 200000, 94.0f, 10.0f, true);
    recorder.qualified_cycle(machine_only_start + 400000, 94.0f, 10.0f, true);
    recorder.qualified_cycle(machine_only_start + 600000, 94.0f, 10.0f, true);
    recorder.qualified_cycle(machine_only_start + 800000, 94.0f, 10.0f, true);
    const uint64_t machine_only_end = machine_only_start + 5400000;
    recorder.qualified_cycle(machine_only_end, 94.0f, 10.0f, false);
    CHECK(drain(&bridge) == SQLITE_OK);
    coffee_shot_record_t machine_only = {};
    CHECK(coffee_shot_store_shot_detail(&store, "e2e-shot-4",
        &machine_only) == SQLITE_OK && machine_only.status ==
        COFFEE_SHOT_COMPLETE && machine_only.has_end &&
        machine_only.end_monotonic_us == machine_only_end &&
        machine_only.has_scale_tail_reason &&
        machine_only.scale_tail_reason == COFFEE_SHOT_SCALE_TAIL_NO_STREAM &&
        !machine_only.has_scale_policy_revision &&
        !machine_only.has_scale_tail_end);

    const uint64_t tare_start_us = 52000000;
    coffee_shot_scale_event_t tare_selection = scale_quality(
        COFFEE_SHOT_SCALE_REASON_DEVICE_SELECTION, tare_start_us - 1200000,
        1, 1, address, COFFEE_SHOT_SCALE_QUALITY_DEVICE_SELECTION);
    recorder.scale_event(tare_selection);
    recorder.advance_scale_watermark(tare_selection.received_us);
    coffee_shot_scale_event_t tare_ready = scale_quality(
        COFFEE_SHOT_SCALE_REASON_STREAM_READY, tare_start_us - 1100000,
        1, 1, address, 0);
    recorder.scale_event(tare_ready);
    recorder.advance_scale_watermark(tare_ready.received_us);
    coffee_scale_processor_init(&processor);
    CHECK(coffee_scale_processor_new_generation(&processor) == 1);
    for (uint64_t at_us = tare_start_us - 700000;
         at_us <= tare_start_us - 200000; at_us += 100000)
        CHECK(feed_policy_scale(&recorder, &processor, &bridge, address,
            at_us, 0, (uint8_t)(at_us / 100000), &scale_sequence));
    recorder.qualified_cycle(tare_start_us, 95.0f, 10.0f, true);
    CHECK(drain(&bridge) == SQLITE_OK);
    for (uint64_t at_us = tare_start_us + 100000;
         at_us <= tare_start_us + 800000; at_us += 100000)
        CHECK(feed_policy_scale(&recorder, &processor, &bridge, address,
            at_us, 200, (uint8_t)(at_us / 100000), &scale_sequence));
    coffee_shot_live_summary_t tare_live = {};
    recorder.live_summary(&tare_live);
    CHECK(tare_live.has_last_weight_delta &&
          tare_live.last_weight_delta_cg == 200);
    coffee_shot_scale_event_t tare_request = scale_quality(
        COFFEE_SHOT_SCALE_REASON_TARE_REQUEST, tare_start_us + 850000,
        1, 1, address, 0);
    tare_request.request_id = 77;
    tare_request.scale_sequence = scale_sequence;
    recorder.scale_event(tare_request);
    recorder.advance_scale_watermark(tare_request.received_us);
    CHECK(drain(&bridge) == SQLITE_OK);
    recorder.live_summary(&tare_live);
    CHECK(tare_live.has_last_weight_delta &&
          tare_live.last_weight_delta_cg == 200);
    coffee_shot_record_t tare_detail = {};
    CHECK(coffee_shot_store_shot_detail(&store, "e2e-shot-5",
        &tare_detail) == SQLITE_NOTFOUND);
    coffee_shot_scale_event_t tare_submitted = tare_request;
    tare_submitted.reason = COFFEE_SHOT_SCALE_REASON_TARE_SUBMITTED;
    tare_submitted.received_us += 10000;
    tare_submitted.scale_sequence++;
    recorder.scale_event(tare_submitted);
    recorder.advance_scale_watermark(tare_submitted.received_us);
    CHECK(drain(&bridge) == SQLITE_OK);
    recorder.live_summary(&tare_live);
    CHECK(tare_live.has_last_weight_delta &&
          tare_live.last_weight_delta_cg == 200);
    CHECK(coffee_shot_store_shot_detail(&store, "e2e-shot-5",
        &tare_detail) == SQLITE_NOTFOUND);
    coffee_shot_scale_event_t tare_unknown = tare_submitted;
    tare_unknown.reason = COFFEE_SHOT_SCALE_REASON_TARE_UNKNOWN;
    tare_unknown.received_us += 10000;
    tare_unknown.scale_sequence++;
    recorder.scale_event(tare_unknown);
    recorder.advance_scale_watermark(tare_unknown.received_us);
    CHECK(drain(&bridge) == SQLITE_OK);
    CHECK(feed_policy_scale(&recorder, &processor, &bridge, address,
        tare_start_us + 900000, 200, (uint8_t)0x91, &scale_sequence));
    CHECK(coffee_shot_store_shot_detail(&store, "e2e-shot-5",
        &tare_detail) == SQLITE_NOTFOUND);
    const uint64_t tare_machine_end_us = tare_start_us + 5400000;
    recorder.qualified_cycle(tare_machine_end_us, 95.0f, 10.0f, false);
    CHECK(drain(&bridge) == SQLITE_OK);
    coffee_shot_record_t tare_open = {};
    CHECK(coffee_shot_store_shot_detail(&store, "e2e-shot-5",
        &tare_open) == SQLITE_NOTFOUND);
    recorder.advance_scale_watermark(tare_machine_end_us + 10000000);
    CHECK(drain(&bridge) == SQLITE_OK);
    CHECK(coffee_shot_store_shot_detail(&store, "e2e-shot-5",
        &tare_detail) == SQLITE_OK && tare_detail.has_end &&
        tare_detail.end_monotonic_us == tare_machine_end_us &&
        tare_detail.scale_tail_reason == COFFEE_SHOT_SCALE_TAIL_TIMEOUT &&
        !tare_detail.has_final_yield && tare_detail.has_last_weight_delta &&
        tare_detail.last_weight_delta_cg == 200 &&
        tare_detail.has_scale_baseline &&
        tare_detail.scale_baseline_weight_cg == 0 &&
        tare_detail.scale_baseline_start_us == tare_start_us - 700000 &&
        tare_detail.scale_baseline_end_us == tare_start_us - 200000);
    char tare_detail_json[4096] = {};
    const size_t tare_detail_json_length = coffee_shot_json_shot_detail(
        &tare_detail, tare_detail_json, sizeof(tare_detail_json));
    CHECK(tare_detail_json_length != 0 &&
        strstr(tare_detail_json, "\"scale_baseline_weight_cg\":0") != nullptr &&
        strstr(tare_detail_json, "\"scale_baseline_start_us\":51300000") != nullptr &&
        strstr(tare_detail_json, "\"last_weight_delta_cg\":200") != nullptr &&
        strstr(tare_detail_json, "\"final_yield_cg\":null") != nullptr);
    coffee_shot_scale_page_t tare_page = {};
    CHECK(coffee_shot_store_scale_event_page(&store, "e2e-shot-5", 0,
        COFFEE_SHOT_SCALE_EVENT_PAGE_MAX, &tare_page) == SQLITE_OK);
    bool saw_tare_request = false, saw_tare_submitted = false,
         saw_tare_unknown = false;
    for (uint16_t i = 0; i < tare_page.count; ++i) {
        const coffee_shot_scale_event_t &event = tare_page.events[i].event;
        if (event.reason == COFFEE_SHOT_SCALE_REASON_TARE_REQUEST &&
            event.request_id == 77) saw_tare_request = true;
        if (event.reason == COFFEE_SHOT_SCALE_REASON_TARE_SUBMITTED &&
            event.request_id == 77) saw_tare_submitted = true;
        if (event.reason == COFFEE_SHOT_SCALE_REASON_TARE_UNKNOWN &&
            event.request_id == 77) saw_tare_unknown = true;
    }
    CHECK(saw_tare_request && saw_tare_submitted && saw_tare_unknown);

    const uint64_t recovery_start_us = 70000000;
    coffee_shot_scale_event_t idle_tare = scale_quality(
        COFFEE_SHOT_SCALE_REASON_TARE_SUBMITTED,
        recovery_start_us - 1400000, 1, 1, address,
        COFFEE_SHOT_SCALE_QUALITY_TARE);
    idle_tare.request_id = 88;
    recorder.scale_event(idle_tare);
    recorder.advance_scale_watermark(idle_tare.received_us);
    coffee_shot_scale_event_t idle_disconnect = scale_quality(
        COFFEE_SHOT_SCALE_REASON_DISCONNECT,
        recovery_start_us - 1300000, 1, 1, address,
        COFFEE_SHOT_SCALE_QUALITY_DISCONNECT);
    recorder.scale_event(idle_disconnect);
    recorder.advance_scale_watermark(idle_disconnect.received_us);
    coffee_scale_processor_init(&processor);
    uint32_t recovery_generation = coffee_scale_processor_new_generation(&processor);
    CHECK(recovery_generation == 1);
    recovery_generation = coffee_scale_processor_new_generation(&processor);
    CHECK(recovery_generation == 2);
    coffee_shot_scale_event_t recovery_ready = scale_quality(
        COFFEE_SHOT_SCALE_REASON_STREAM_READY,
        recovery_start_us - 1100000, recovery_generation, 1, address, 0);
    recorder.scale_event(recovery_ready);
    recorder.advance_scale_watermark(recovery_ready.received_us);
    CHECK(feed_policy_scale_generation(&recorder, &processor, &bridge,
        address, recovery_generation, recovery_start_us - 700000, 500,
        0x91, &scale_sequence));
    CHECK(feed_policy_scale_generation(&recorder, &processor, &bridge,
        address, recovery_generation, recovery_start_us - 500000, 500,
        0x92, &scale_sequence));
    recorder.qualified_cycle(recovery_start_us, 95.0f, 10.0f, true);
    CHECK(drain(&bridge) == SQLITE_OK);
    const uint64_t late_baseline_times[] = {
        recovery_start_us - 400000, recovery_start_us - 300000,
        recovery_start_us - 200000,
    };
    for (size_t i = 0; i < sizeof(late_baseline_times) /
            sizeof(late_baseline_times[0]); ++i)
        CHECK(feed_policy_scale_generation(&recorder, &processor, &bridge,
            address, recovery_generation, late_baseline_times[i], 500,
            (uint8_t)(0x93 + i), &scale_sequence));
    coffee_shot_record_t recovery_detail = {};
    CHECK(coffee_shot_store_shot_detail(&store, "e2e-shot-6",
        &recovery_detail) == SQLITE_NOTFOUND);
    for (uint64_t at_us = recovery_start_us + 100000;
         at_us <= recovery_start_us + 700000; at_us += 100000) {
        CHECK(feed_policy_scale_generation(&recorder, &processor, &bridge,
            address, recovery_generation, at_us, 500,
            (uint8_t)(at_us / 100000), &scale_sequence));
        if (at_us == recovery_start_us + 200000 ||
            at_us == recovery_start_us + 400000 ||
            at_us == recovery_start_us + 600000)
            recorder.qualified_cycle(at_us, 95.0f, 10.0f, true);
    }
    CHECK(feed_policy_scale_generation(&recorder, &processor, &bridge,
        address, recovery_generation, recovery_start_us + 800000, 530,
        0xa0, &scale_sequence));
    CHECK(feed_policy_scale_generation(&recorder, &processor, &bridge,
        address, recovery_generation, recovery_start_us + 900000, 530,
        0xa1, &scale_sequence));
    const uint64_t recovery_machine_end_us = recovery_start_us + 5400000;
    for (uint64_t at_us = recovery_start_us + 1000000;
         at_us < recovery_machine_end_us; at_us += 100000)
        CHECK(feed_policy_scale_generation(&recorder, &processor, &bridge,
            address, recovery_generation, at_us, 530,
            (uint8_t)(at_us / 100000), &scale_sequence));
    recorder.qualified_cycle(recovery_machine_end_us, 95.0f, 10.0f, false);
    CHECK(drain(&bridge) == SQLITE_OK);
    CHECK(coffee_shot_store_shot_detail(&store, "e2e-shot-6",
        &recovery_detail) == SQLITE_NOTFOUND);
    for (uint64_t at_us = recovery_machine_end_us + 100000;
         at_us <= recovery_machine_end_us + 200000; at_us += 100000)
        CHECK(feed_policy_scale_generation(&recorder, &processor, &bridge,
            address, recovery_generation, at_us, 530,
            (uint8_t)(at_us / 100000), &scale_sequence));
    coffee_shot_live_summary_t recovery_live = {};
    recorder.live_summary(&recovery_live);
    CHECK(recovery_live.phase == COFFEE_SHOT_LIVE_TAIL &&
        recovery_live.has_machine_end &&
        recovery_live.machine_end_us == recovery_machine_end_us &&
        recovery_live.has_cup_onset &&
        recovery_live.cup_onset_us == recovery_start_us + 900000);
    for (uint64_t at_us = recovery_machine_end_us + 300000;
         at_us <= recovery_machine_end_us + 4000000; at_us += 100000) {
        const int32_t weight = at_us < recovery_machine_end_us + 400000 ?
            600 : 700;
        CHECK(feed_policy_scale_generation(&recorder, &processor, &bridge,
            address, recovery_generation, at_us, weight,
            (uint8_t)(at_us / 100000), &scale_sequence));
        recorder.live_summary(&recovery_live);
        if (recovery_live.phase != COFFEE_SHOT_LIVE_TAIL) break;
    }
    CHECK(coffee_shot_store_shot_detail(&store, "e2e-shot-6",
        &recovery_detail) == SQLITE_OK && recovery_detail.has_end &&
        recovery_detail.end_monotonic_us == recovery_machine_end_us &&
        recovery_detail.scale_baseline_weight_cg == 500 &&
        recovery_detail.has_cup_onset &&
        recovery_detail.cup_onset_us == recovery_start_us + 900000 &&
        recovery_detail.scale_tail_reason == COFFEE_SHOT_SCALE_TAIL_STABLE &&
        recovery_detail.has_final_yield && recovery_detail.final_yield_cg == 200);

    const uint64_t tail_loss_start_us = 80000000;
    coffee_shot_scale_event_t loss_disconnect = scale_quality(
        COFFEE_SHOT_SCALE_REASON_DISCONNECT, tail_loss_start_us - 1400000,
        recovery_generation, 1, address, COFFEE_SHOT_SCALE_QUALITY_DISCONNECT);
    recorder.scale_event(loss_disconnect);
    recorder.advance_scale_watermark(loss_disconnect.received_us);
    coffee_scale_processor_init(&processor);
    uint32_t tail_loss_generation = coffee_scale_processor_new_generation(&processor);
    CHECK(tail_loss_generation == 1);
    tail_loss_generation = coffee_scale_processor_new_generation(&processor);
    CHECK(tail_loss_generation == 2);
    tail_loss_generation = coffee_scale_processor_new_generation(&processor);
    CHECK(tail_loss_generation == 3);
    coffee_shot_scale_event_t tail_loss_ready = scale_quality(
        COFFEE_SHOT_SCALE_REASON_STREAM_READY,
        tail_loss_start_us - 1300000, tail_loss_generation, 1, address, 0);
    recorder.scale_event(tail_loss_ready);
    recorder.advance_scale_watermark(tail_loss_ready.received_us);
    for (uint64_t at_us = tail_loss_start_us - 700000;
         at_us <= tail_loss_start_us - 200000; at_us += 100000)
        CHECK(feed_policy_scale_generation(&recorder, &processor, &bridge,
            address, tail_loss_generation, at_us, 300,
            (uint8_t)(at_us / 100000), &scale_sequence));
    recorder.qualified_cycle(tail_loss_start_us, 95.0f, 10.0f, true);
    CHECK(drain(&bridge) == SQLITE_OK);
    for (uint64_t at_us = tail_loss_start_us + 100000;
         at_us <= tail_loss_start_us + 800000; at_us += 100000) {
        CHECK(feed_policy_scale_generation(&recorder, &processor, &bridge,
            address, tail_loss_generation, at_us, 300,
            (uint8_t)(at_us / 100000), &scale_sequence));
        if ((at_us - tail_loss_start_us) % 200000 == 0)
            recorder.qualified_cycle(at_us, 95.0f, 10.0f, true);
    }
    const uint64_t tail_loss_machine_end_us = tail_loss_start_us + 5400000;
    for (uint64_t at_us = tail_loss_start_us + 900000;
         at_us < tail_loss_machine_end_us; at_us += 100000)
        CHECK(feed_policy_scale_generation(&recorder, &processor, &bridge,
            address, tail_loss_generation, at_us, 300,
            (uint8_t)(at_us / 100000), &scale_sequence));
    recorder.qualified_cycle(tail_loss_machine_end_us, 95.0f, 10.0f, false);
    CHECK(drain(&bridge) == SQLITE_OK);
    for (uint64_t at_us = tail_loss_machine_end_us + 100000;
         at_us <= tail_loss_machine_end_us + 400000; at_us += 100000)
        CHECK(feed_policy_scale_generation(&recorder, &processor, &bridge,
            address, tail_loss_generation, at_us, 330,
            (uint8_t)(at_us / 100000), &scale_sequence));
    coffee_shot_live_summary_t tail_loss_live = {};
    recorder.live_summary(&tail_loss_live);
    CHECK(tail_loss_live.has_cup_onset &&
        tail_loss_live.cup_onset_us == tail_loss_machine_end_us + 200000);
    coffee_shot_scale_event_t tail_loss = scale_quality(
        COFFEE_SHOT_SCALE_REASON_INGRESS_LOSS,
        tail_loss_machine_end_us + 450000, tail_loss_generation, 1,
        address, COFFEE_SHOT_SCALE_QUALITY_INGRESS_LOSS);
    tail_loss.count = 2;
    tail_loss.loss_first_us = tail_loss_machine_end_us + 450000;
    tail_loss.loss_last_us = tail_loss_machine_end_us + 550000;
    tail_loss.scale_sequence = scale_sequence;
    recorder.scale_event(tail_loss);
    recorder.advance_scale_watermark(tail_loss.loss_last_us);
    CHECK(drain(&bridge) == SQLITE_OK);
    for (uint64_t at_us = tail_loss_machine_end_us + 600000;
         at_us <= tail_loss_machine_end_us + 3000000; at_us += 100000)
        CHECK(feed_policy_scale_generation(&recorder, &processor, &bridge,
            address, tail_loss_generation, at_us, 600,
            (uint8_t)(at_us / 100000), &scale_sequence));
    coffee_shot_record_t tail_loss_detail = {};
    CHECK(coffee_shot_store_shot_detail(&store, "e2e-shot-7",
        &tail_loss_detail) == SQLITE_OK && tail_loss_detail.has_end &&
        tail_loss_detail.end_monotonic_us == tail_loss_machine_end_us &&
        tail_loss_detail.has_cup_onset &&
        tail_loss_detail.cup_onset_us == tail_loss_machine_end_us + 200000 &&
        tail_loss_detail.scale_tail_reason == COFFEE_SHOT_SCALE_TAIL_STABLE &&
        !tail_loss_detail.has_final_yield &&
        (tail_loss_detail.scale_quality_flags &
            COFFEE_SHOT_SCALE_QUALITY_INGRESS_LOSS) != 0);
    bool saw_tail_loss = false;
    uint32_t scale_offset = 0;
    uint32_t tail_loss_page_offset = 0;
    coffee_shot_scale_page_t tail_loss_json_page = {};
    for (uint8_t page_index = 0; page_index < 8 && !saw_tail_loss;
         ++page_index) {
        const uint32_t page_offset = scale_offset;
        coffee_shot_scale_page_t page = {};
        CHECK(coffee_shot_store_scale_event_page(&store, "e2e-shot-7",
            scale_offset, COFFEE_SHOT_SCALE_EVENT_PAGE_MAX, &page) == SQLITE_OK);
        for (uint16_t i = 0; i < page.count; ++i) {
            const coffee_shot_scale_event_t &event = page.events[i].event;
            if (event.reason == COFFEE_SHOT_SCALE_REASON_INGRESS_LOSS &&
                event.received_us == tail_loss.loss_first_us &&
                event.loss_first_us == tail_loss.loss_first_us &&
                event.loss_last_us == tail_loss.loss_last_us && event.count == 2) {
                saw_tail_loss = true;
                tail_loss_json_page = page;
                tail_loss_page_offset = page_offset;
            }
        }
        scale_offset = page.next_offset;
        if (page.eof) break;
    }
    CHECK(saw_tail_loss);
    char tail_loss_detail_json[4096] = {};
    const size_t tail_loss_detail_json_length = coffee_shot_json_shot_detail(
        &tail_loss_detail, tail_loss_detail_json, sizeof(tail_loss_detail_json));
    CHECK(tail_loss_detail_json_length != 0 &&
        strstr(tail_loss_detail_json, "\"scale_baseline_weight_cg\":300") != nullptr &&
        strstr(tail_loss_detail_json, "\"cup_onset_us\":85600000") != nullptr &&
        strstr(tail_loss_detail_json, "\"scale_tail_reason\":\"stable\"") != nullptr &&
        strstr(tail_loss_detail_json, "\"final_yield_cg\":null") != nullptr);
    char tail_loss_events_json[8192] = {};
    uint32_t tail_loss_json_next = 0;
    uint8_t tail_loss_json_eof = 0;
    const size_t tail_loss_events_json_length =
        coffee_shot_json_scale_event_page_bounded(&tail_loss_json_page,
            tail_loss_page_offset,
            tail_loss_events_json, sizeof(tail_loss_events_json),
            &tail_loss_json_next, &tail_loss_json_eof);
    CHECK(tail_loss_events_json_length != 0 &&
        strstr(tail_loss_events_json, "\"reason\":\"ingress_loss\"") != nullptr &&
        strstr(tail_loss_events_json, "\"loss_first_received_us\":85850000") != nullptr &&
        strstr(tail_loss_events_json, "\"loss_last_received_us\":85950000") != nullptr);

    const uint64_t negative_baseline_start_us = 90000000;
    coffee_shot_scale_event_t negative_disconnect = scale_quality(
        COFFEE_SHOT_SCALE_REASON_DISCONNECT,
        negative_baseline_start_us - 1400000, tail_loss_generation, 1,
        address, COFFEE_SHOT_SCALE_QUALITY_DISCONNECT);
    recorder.scale_event(negative_disconnect);
    recorder.advance_scale_watermark(negative_disconnect.received_us);
    coffee_scale_processor_init(&processor);
    uint32_t negative_generation = 0;
    for (uint8_t i = 0; i < 4; ++i)
        negative_generation = coffee_scale_processor_new_generation(&processor);
    CHECK(negative_generation == 4);
    coffee_shot_scale_event_t negative_ready = scale_quality(
        COFFEE_SHOT_SCALE_REASON_STREAM_READY,
        negative_baseline_start_us - 1300000, negative_generation, 1,
        address, 0);
    recorder.scale_event(negative_ready);
    recorder.advance_scale_watermark(negative_ready.received_us);
    for (uint64_t at_us = negative_baseline_start_us - 700000;
         at_us <= negative_baseline_start_us - 200000; at_us += 100000)
        CHECK(feed_policy_scale_generation(&recorder, &processor, &bridge,
            address, negative_generation, at_us, -500,
            (uint8_t)(at_us / 100000), &scale_sequence));
    recorder.qualified_cycle(negative_baseline_start_us, 95.0f, 10.0f, true);
    CHECK(drain(&bridge) == SQLITE_OK);
    const uint32_t discontinuity_generation =
        coffee_scale_processor_new_generation(&processor);
    CHECK(discontinuity_generation == 5);
    CHECK(feed_policy_scale_generation(&recorder, &processor, &bridge, address,
        discontinuity_generation, negative_baseline_start_us + 100000, -1500,
        0xd0, &scale_sequence));
    coffee_shot_scale_event_t selected_after_baseline = scale_quality(
        COFFEE_SHOT_SCALE_REASON_DEVICE_SELECTION,
        negative_baseline_start_us + 200000, discontinuity_generation, 1,
        other_address, COFFEE_SHOT_SCALE_QUALITY_DEVICE_SELECTION);
    recorder.scale_event(selected_after_baseline);
    recorder.advance_scale_watermark(selected_after_baseline.received_us);
    CHECK(drain(&bridge) == SQLITE_OK);
    coffee_shot_record_t negative_detail = {};
    CHECK(coffee_shot_store_shot_detail(&store, "e2e-shot-8",
        &negative_detail) == SQLITE_NOTFOUND);
    for (uint64_t at_us = negative_baseline_start_us + 200000;
         at_us <= negative_baseline_start_us + 800000; at_us += 200000)
        recorder.qualified_cycle(at_us, 95.0f, 10.0f, true);
    const uint64_t negative_machine_end_us = negative_baseline_start_us + 5400000;
    recorder.qualified_cycle(negative_machine_end_us, 95.0f, 10.0f, false);
    CHECK(drain(&bridge) == SQLITE_OK);
    recorder.stale_machine(negative_machine_end_us + 500000);
    recorder.advance_scale_watermark(negative_machine_end_us + 10000000);
    CHECK(drain(&bridge) == SQLITE_OK);
    CHECK(coffee_shot_store_shot_detail(&store, "e2e-shot-8",
        &negative_detail) == SQLITE_OK && negative_detail.has_end &&
        negative_detail.end_monotonic_us == negative_machine_end_us &&
        negative_detail.scale_tail_reason ==
            COFFEE_SHOT_SCALE_TAIL_TIMEOUT &&
        negative_detail.has_scale_tail_end &&
        negative_detail.scale_tail_end_us == negative_machine_end_us + 10000000 &&
        negative_detail.has_scale_baseline &&
        negative_detail.scale_baseline_weight_cg == -500 &&
        negative_detail.scale_baseline_start_us == negative_baseline_start_us - 700000 &&
        negative_detail.scale_baseline_end_us == negative_baseline_start_us - 200000 &&
        negative_detail.has_last_weight_delta &&
        negative_detail.last_weight_delta_cg == -1000 &&
        !negative_detail.has_final_yield);
    char negative_detail_json[4096] = {};
    const size_t negative_detail_json_length = coffee_shot_json_shot_detail(
        &negative_detail, negative_detail_json, sizeof(negative_detail_json));
    CHECK(negative_detail_json_length != 0 &&
        strstr(negative_detail_json, "\"scale_baseline_weight_cg\":-500") != nullptr &&
        strstr(negative_detail_json, "\"scale_baseline_start_us\":89300000") != nullptr &&
        strstr(negative_detail_json, "\"last_weight_delta_cg\":-1000") != nullptr &&
        strstr(negative_detail_json, "\"final_yield_cg\":null") != nullptr &&
        strstr(negative_detail_json,
               "\"scale_tail_reason\":\"timeout\"") != nullptr);
    coffee_shot_scale_page_t negative_page = {};
    CHECK(coffee_shot_store_scale_event_page(&store, "e2e-shot-8", 0,
        COFFEE_SHOT_SCALE_EVENT_PAGE_MAX, &negative_page) == SQLITE_OK);
    bool saw_generation_gap = false, saw_discontinuity = false,
         saw_device_change = false, saw_stale_tail_gap = false;
    for (uint16_t i = 0; i < negative_page.count; ++i) {
        const coffee_shot_scale_event_t &event = negative_page.events[i].event;
        if (event.reason == COFFEE_SHOT_SCALE_REASON_GENERATION_CHANGE)
            saw_generation_gap = true;
        if (event.reason == COFFEE_SHOT_SCALE_REASON_DISCONTINUITY)
            saw_discontinuity = true;
        if (event.reason == COFFEE_SHOT_SCALE_REASON_DEVICE_SELECTION &&
            memcmp(event.address, other_address, sizeof(other_address)) == 0)
            saw_device_change = true;
        if (event.reason == COFFEE_SHOT_SCALE_REASON_GAP &&
            event.received_us == negative_machine_end_us + 500000)
            saw_stale_tail_gap = true;
    }
    CHECK(saw_generation_gap && saw_discontinuity && saw_device_change &&
          !saw_stale_tail_gap);
    coffee_shot_store_close(&store);
    char journal[272] = {};
    snprintf(journal, sizeof(journal), "%s-journal", path);
    unlink(path);
    unlink(journal);
    rmdir(directory);
    return 0;
}

int main() {
    char directory[] = "/tmp/coffee-shot-e2e-XXXXXX";
    CHECK(mkdtemp(directory) != nullptr);
    char path[256] = {};
    snprintf(path, sizeof(path), "%s/coffee.sqlite3", directory);
    extern coffee_shot_store_t &test_database();
    auto &store = test_database();
    CHECK(coffee_shot_store_open(&store, path) == SQLITE_OK);

    coffee_shot_recipe_input_t input = {};
    snprintf(input.id, sizeof(input.id), "espresso-a");
    snprintf(input.name, sizeof(input.name), "First revision");
    snprintf(input.coffee_kind, sizeof(input.coffee_kind), "espresso");
    snprintf(input.coffee_beans, sizeof(input.coffee_beans), "House blend");
    input.coffee_weight_g = 18.0f;
    input.grind_number = 9;
    input.grind_letter = 'E';
    input.target_time_s = 28.0f;
    input.target_output_g = 36.0f;
    input.pump_strength_percent = 100;
    RecorderBridge bridge = {};
    bridge.store = &store;
    bridge.capacity = sizeof(bridge.queue) / sizeof(bridge.queue[0]);
    CHECK(coffee_shot_store_recipe_create(&store, &input,
        &bridge.selected) == SQLITE_OK);
    CHECK(coffee_shot_store_recipe_select(&store, input.id, 1,
        &bridge.selected) == SQLITE_OK);

    CoffeeShotRecorder recorder{};
    recorder.configure(recorder_enqueue, &bridge, recorder_start, &bridge);
    const uint64_t shot_one_end_us = 5000600;
    const uint64_t shot_two_start_us = shot_one_end_us + 210;
    const uint64_t shot_two_end_us = shot_two_start_us + 5000100;
    recorder.qualified_cycle(100, 90.0f, 10.0f, false);
    const uint8_t scale_a[6] = { 1, 2, 3, 4, 5, 6 };
    const uint8_t scale_b[6] = { 6, 5, 4, 3, 2, 1 };
    coffee_shot_scale_event_t ready = scale_quality(
        COFFEE_SHOT_SCALE_REASON_STREAM_READY, 150, 1, 1, scale_a, 0);
    recorder.scale_event(ready);

    coffee_scale_handoff_t scale_handoff = {};
    coffee_scale_processor_t scale_processor = {};
    coffee_scale_handoff_init(&scale_handoff);
    coffee_scale_processor_init(&scale_processor);
    uint32_t scale_generation =
        coffee_scale_processor_new_generation(&scale_processor);
    CHECK(scale_generation == 1);
    uint8_t scale_bytes[COFFEE_SCALE_FRAME_BYTES];
    scale_frame(scale_bytes, 0, 0, 0x10);
    CHECK(coffee_scale_handoff_push(&scale_handoff, scale_bytes,
        sizeof(scale_bytes), 180, scale_generation, 1, scale_a));
    scale_frame(scale_bytes, 550, 0, 0x11);
    CHECK(coffee_scale_handoff_push(&scale_handoff, scale_bytes,
        sizeof(scale_bytes), 220, scale_generation, 1, scale_a));
    scale_frame(scale_bytes, 720, 35, 0x12);
    CHECK(coffee_scale_handoff_push(&scale_handoff, scale_bytes,
        sizeof(scale_bytes), 240, scale_generation, 1, scale_a));
    scale_frame(scale_bytes, 800, 0, 0x13);
    scale_bytes[19] ^= 1;
    CHECK(coffee_scale_handoff_push(&scale_handoff, scale_bytes,
        sizeof(scale_bytes), 260, scale_generation, 1, scale_a));
    CHECK(process_scale_batch(&recorder, &scale_processor, &scale_handoff));

    coffee_scale_raw_frame_t delayed_raw = {};
    scale_frame(delayed_raw.bytes, 840, 42, 0x14);
    delayed_raw.length = COFFEE_SCALE_FRAME_BYTES;
    delayed_raw.address_type = 1;
    memcpy(delayed_raw.address, scale_a, sizeof(scale_a));
    delayed_raw.received_us = 350;
    delayed_raw.generation = scale_generation;
    coffee_scale_snapshot_t delayed_snapshot = {};
    CHECK(coffee_scale_processor_process_one(&scale_processor, &delayed_raw,
        0, &delayed_snapshot) == COFFEE_SCALE_PROCESS_VALID);
    coffee_shot_scale_event_t delayed_scale = {};
    CHECK(coffee_scale_record_event_from_frame(&delayed_raw,
        COFFEE_SCALE_PROCESS_VALID, &delayed_snapshot, &delayed_scale));

    recorder.qualified_cycle(210, 90.0f, 10.0f, true);
    coffee_shot_scale_event_t late_prestart_ready = ready;
    late_prestart_ready.received_us = 205;
    recorder.scale_event(late_prestart_ready);
    CHECK(drain(&bridge) == SQLITE_OK);
    recorder.qualified_cycle(317, 92.0f, 10.0f, true);
    CHECK(drain(&bridge) == SQLITE_OK);
    recorder.qualified_cycle(425, 94.0f, 10.0f, true);
    coffee_shot_scale_event_t disconnect = scale_quality(
        COFFEE_SHOT_SCALE_REASON_DISCONNECT, 400, scale_generation, 1,
        scale_a, COFFEE_SHOT_SCALE_QUALITY_DISCONNECT);
    recorder.scale_event(disconnect);
    scale_generation = coffee_scale_processor_new_generation(&scale_processor);
    CHECK(scale_generation == 2);
    coffee_shot_scale_event_t reconnected = scale_quality(
        COFFEE_SHOT_SCALE_REASON_STREAM_READY, 450, scale_generation, 1,
        scale_a, 0);
    recorder.scale_event(reconnected);
    scale_frame(scale_bytes, 1010, 80, 0x15);
    CHECK(coffee_scale_handoff_push(&scale_handoff, scale_bytes,
        sizeof(scale_bytes), 480, scale_generation, 1, scale_a));
    CHECK(process_scale_batch(&recorder, &scale_processor, &scale_handoff));
    coffee_shot_scale_event_t tare = scale_quality(
        COFFEE_SHOT_SCALE_REASON_TARE_REQUEST, 490, scale_generation, 1,
        scale_a, 0);
    tare.request_id = 17;
    recorder.scale_event(tare);
    coffee_shot_scale_event_t tare_submitted = scale_quality(
        COFFEE_SHOT_SCALE_REASON_TARE_SUBMITTED, 495, scale_generation, 1,
        scale_a, COFFEE_SHOT_SCALE_QUALITY_TARE);
    tare_submitted.request_id = 17;
    recorder.scale_event(tare_submitted);
    coffee_shot_scale_event_t selected_b = scale_quality(
        COFFEE_SHOT_SCALE_REASON_DEVICE_SELECTION, 500, scale_generation, 1,
        scale_b, COFFEE_SHOT_SCALE_QUALITY_DEVICE_SELECTION);
    recorder.scale_event(selected_b);
    scale_frame(scale_bytes, 250, 10, 0x16);
    CHECK(coffee_scale_handoff_push(&scale_handoff, scale_bytes,
        sizeof(scale_bytes), 520, scale_generation, 1, scale_b));
    CHECK(process_scale_batch(&recorder, &scale_processor, &scale_handoff));
    coffee_shot_scale_event_t disconnect_b = scale_quality(
        COFFEE_SHOT_SCALE_REASON_DISCONNECT, 525, scale_generation, 1,
        scale_b, COFFEE_SHOT_SCALE_QUALITY_DISCONNECT);
    recorder.scale_event(disconnect_b);
    coffee_shot_scale_event_t ready_b = scale_quality(
        COFFEE_SHOT_SCALE_REASON_STREAM_READY, 530, scale_generation, 1,
        scale_b, 0);
    recorder.scale_event(ready_b);
    recorder.qualified_cycle(542, 96.0f, 0.0f, true);
    uint8_t on[5], off[5];
    lcc_frame(true, on);
    lcc_frame(false, off);
    feed_chunk(&recorder, COFFEE_ORIGIN_MIRRORED, on, 2, 490);
    feed_chunk(&recorder, COFFEE_ORIGIN_MIRRORED, on + 2, 3, 500);
    coffee_capture_record_t transformed = {};
    transformed.direction = COFFEE_DIR_LCC_TO_GICAR;
    transformed.origin = COFFEE_ORIGIN_CONTROL;
    transformed.flags = COFFEE_CAPTURE_COMPLETE;
    transformed.length = sizeof(on);
    transformed.output_length = sizeof(off);
    transformed.tx_fifo_enqueued = sizeof(off);
    transformed.tx_fifo_enqueued_us = 600;
    transformed.timing_flags = COFFEE_TIMING_TX_ENQUEUE;
    memcpy(transformed.bytes, on, sizeof(on));
    memcpy(transformed.output_bytes, off, sizeof(off));
    recorder.capture_output(transformed);
    recorder.qualified_cycle(650, 98.0f, 0.0f, true);
    CHECK(drain(&bridge) == SQLITE_OK);

    input.expected_revision = 1;
    snprintf(input.name, sizeof(input.name), "Second revision");
    input.target_output_g = 38.0f;
    coffee_shot_recipe_t second_revision = {};
    CHECK(coffee_shot_store_recipe_revise(&store, &input,
        &second_revision) == SQLITE_OK);
    CHECK(coffee_shot_store_recipe_select(&store, input.id, 2,
        &bridge.selected) == SQLITE_OK);

    feed_chunk(&recorder, COFFEE_ORIGIN_GENERATED, on, sizeof(on), 690);
    recorder.qualified_cycle(760, 95.0f, 10.0f, true);
    recorder.qualified_cycle(870, 96.0f, 10.0f, true);
    recorder.qualified_cycle(980, 97.0f, 10.0f, true);
    recorder.qualified_cycle(1090, 98.0f, 10.0f, true);
    recorder.qualified_cycle(5000210, 99.0f, 10.0f, true);
    CHECK(drain(&bridge) == SQLITE_OK);
    recorder.qualified_cycle(5000320, 100.0f, 10.0f, true);
    recorder.qualified_cycle(5000420, 101.0f, 10.0f, true);
    recorder.qualified_cycle(5000530, 102.0f, 0.0f, true);
    PressureAdcHarness adc = {{0x17, 0x70, 0x00}, 0, 0, 0x107};
    const coffee_pressure_io_t pressure_io = {
        &adc, pressure_start_conversion, pressure_read_conversion};
    coffee_pressure_acquisition_t acquisition = {};
    coffee_pressure_acquisition_init(&acquisition);
    const uint64_t pressure_received_us = shot_one_end_us - 100;
    const uint64_t pressure_started_us = pressure_received_us -
        COFFEE_PRESSURE_SAMPLE_PERIOD_US;
    coffee_pressure_event_t pressure_in_shot = {};
    coffee_pressure_status_t pressure_status = {};
    const uint64_t failed_read_us = pressure_started_us - COFFEE_PRESSURE_SAMPLE_PERIOD_US;
    CHECK(!coffee_pressure_acquisition_step(&acquisition, &pressure_io, true,
        failed_read_us - COFFEE_PRESSURE_SAMPLE_PERIOD_US, &pressure_in_shot, &pressure_status));
    CHECK(coffee_pressure_acquisition_step(&acquisition, &pressure_io, true,
        failed_read_us, &pressure_in_shot, &pressure_status));
    recorder.pressure_event(pressure_in_shot);
    adc.read_result = COFFEE_PRESSURE_IO_OK;
    CHECK(!coffee_pressure_acquisition_step(&acquisition, &pressure_io, true,
        pressure_started_us, &pressure_in_shot, &pressure_status));
    CHECK(adc.starts == 2 && adc.reads == 1);
    CHECK(coffee_pressure_acquisition_step(&acquisition, &pressure_io, true,
        pressure_received_us, &pressure_in_shot, &pressure_status));
    CHECK(adc.starts == 2 && adc.reads == 2);
    CHECK(pressure_in_shot.kind == COFFEE_PRESSURE_EVENT_SAMPLE &&
        pressure_in_shot.sequence == 2 && pressure_in_shot.generation == 1 &&
        pressure_in_shot.received_us == pressure_received_us &&
        pressure_in_shot.has_sample && pressure_in_shot.pressure_valid &&
        pressure_in_shot.adc_code == 6000 &&
        pressure_in_shot.sensor_voltage_uv == 2287500 &&
        pressure_in_shot.raw_pressure_millibar == 7865 &&
        pressure_in_shot.filtered_pressure_millibar == 7865 &&
        pressure_in_shot.has_filtered_pressure &&
        pressure_in_shot.calibration_version ==
            COFFEE_PRESSURE_CALIBRATION_VERSION);
    recorder.pressure_event(pressure_in_shot);
    recorder.qualified_cycle(shot_one_end_us, 100.0f, 0.0f, false);
    CHECK(drain(&bridge) == SQLITE_OK);
    coffee_pressure_event_t delayed_pressure = pressure_in_shot;
    delayed_pressure.sequence = 3;
    delayed_pressure.received_us = shot_one_end_us - 10;
    delayed_pressure.raw_pressure_millibar = 7350;
    delayed_pressure.filtered_pressure_millibar = 7250;
    recorder.pressure_event(delayed_pressure);
    recorder.advance_pressure_watermark(shot_one_end_us + 50);
    CHECK(drain(&bridge) == SQLITE_OK);
    coffee_pressure_event_t after_machine_end = pressure_in_shot;
    after_machine_end.sequence = 4;
    after_machine_end.received_us = shot_one_end_us + 100;
    recorder.pressure_event(after_machine_end);
    recorder.advance_pressure_watermark(shot_one_end_us + 200);
    CHECK(drain(&bridge) == SQLITE_OK);
    coffee_shot_record_t machine_stopped = {};
    CHECK(coffee_shot_store_shot_detail(&store, "e2e-shot-1",
        &machine_stopped) == SQLITE_NOTFOUND);
    recorder.scale_event(delayed_scale);
    CHECK(drain(&bridge) == SQLITE_OK);
    coffee_shot_scale_event_t after_end = delayed_scale;
    after_end.received_us = shot_one_end_us + 100;
    after_end.scale_sequence = 99;
    recorder.scale_event(after_end);

    scale_frame(scale_bytes, 250, 10, 0x26);
    coffee_scale_raw_frame_t selected_prebrew_raw = {};
    memcpy(selected_prebrew_raw.bytes, scale_bytes, sizeof(scale_bytes));
    selected_prebrew_raw.length = COFFEE_SCALE_FRAME_BYTES;
    selected_prebrew_raw.address_type = 1;
    memcpy(selected_prebrew_raw.address, scale_b, sizeof(scale_b));
    selected_prebrew_raw.received_us = shot_one_end_us + 200;
    selected_prebrew_raw.generation = 2;
    coffee_scale_snapshot_t selected_prebrew_snapshot = {};
    CHECK(coffee_scale_processor_process_one(&scale_processor,
        &selected_prebrew_raw, 0, &selected_prebrew_snapshot) ==
        COFFEE_SCALE_PROCESS_VALID);
    coffee_shot_scale_event_t selected_prebrew_sample = {};
    CHECK(coffee_scale_record_event_from_frame(&selected_prebrew_raw,
        COFFEE_SCALE_PROCESS_VALID, &selected_prebrew_snapshot,
        &selected_prebrew_sample));
    recorder.scale_event(selected_prebrew_sample);
    recorder.qualified_cycle(shot_two_start_us, 90.0f, 0.0f, true);
    CHECK(drain(&bridge) == SQLITE_OK);
    coffee_shot_record_t overlap_closed = {};
    CHECK(coffee_shot_store_shot_detail(&store, "e2e-shot-1",
        &overlap_closed) == SQLITE_OK && overlap_closed.has_end &&
        overlap_closed.end_monotonic_us == shot_one_end_us &&
        overlap_closed.has_scale_tail_reason &&
        overlap_closed.scale_tail_reason == COFFEE_SHOT_SCALE_TAIL_NEW_BREW &&
        overlap_closed.has_scale_tail_end &&
        overlap_closed.scale_tail_end_us == shot_two_start_us &&
        !overlap_closed.has_final_yield);

    coffee_shot_page_t page = {};
    CHECK(coffee_shot_store_shot_page(&store, 0, 8, &page) == SQLITE_OK);
    CHECK(page.count == 1 && page.eof);
    coffee_shot_record_t old = {};
    CHECK(coffee_shot_store_shot_detail(&store, "e2e-shot-1", &old) == SQLITE_OK);
    CHECK(old.recipe.revision == 1 && strcmp(old.recipe.name, "First revision") == 0);
    CHECK(verify_old_shot(&store) == 0);
    CHECK(coffee_data_plane_history_revision_witness());
    coffee_shot_pressure_page_t old_pressure = {};
    CHECK(coffee_shot_store_pressure_event_page(&store, "e2e-shot-1", 0, 16,
        &old_pressure) == SQLITE_OK && old_pressure.count == 2 && old_pressure.eof);
    const auto &fault = old_pressure.events[0].event;
    CHECK(fault.received_us == failed_read_us && fault.reason == COFFEE_PRESSURE_REASON_I2C_ERROR &&
          fault.i2c_operation == COFFEE_PRESSURE_I2C_READ && fault.i2c_error_code == 0x107);
    const auto &recovered = old_pressure.events[1].event;
    CHECK(recovered.received_us == shot_one_end_us - 10 &&
          recovered.i2c_operation == COFFEE_PRESSURE_I2C_NONE &&
          recovered.raw_pressure_millibar == 7608 && recovered.filtered_pressure_millibar == 7558);
    coffee_shot_scale_page_t old_scale = {};
    CHECK(coffee_shot_store_scale_event_page(&store, "e2e-shot-1", 0, 16,
        &old_scale) == SQLITE_OK && old_scale.count == 9 && old_scale.eof);
    CHECK(old_scale.events[0].event.kind == COFFEE_SHOT_SCALE_QUALITY &&
          old_scale.events[0].event.reason == COFFEE_SHOT_SCALE_REASON_MALFORMED &&
          old_scale.events[0].event.received_us == 260);
    bool saw_tare_submitted = false;
    for (uint16_t i = 0; i < old_scale.count; ++i) {
        const coffee_shot_scale_event_t &event = old_scale.events[i].event;
        if (event.reason == COFFEE_SHOT_SCALE_REASON_TARE_SUBMITTED &&
            event.received_us == 495 && event.request_id == 17)
            saw_tare_submitted = true;
    }
    CHECK(saw_tare_submitted);
    bool saw_selection = false;
    bool saw_generation_change = false;
    bool saw_sample = false;
    bool mixed_device_sample = false;
    for (uint16_t i = 0; i < old_scale.count; ++i) {
        const coffee_shot_scale_event_t &event = old_scale.events[i].event;
        if (event.kind == COFFEE_SHOT_SCALE_QUALITY &&
            event.reason == COFFEE_SHOT_SCALE_REASON_DEVICE_SELECTION &&
            memcmp(event.address, scale_b, sizeof(scale_b)) == 0)
            saw_selection = true;
        if (event.kind == COFFEE_SHOT_SCALE_QUALITY &&
            event.reason == COFFEE_SHOT_SCALE_REASON_GENERATION_CHANGE &&
            event.received_us == 480) saw_generation_change = true;
        if (event.kind == COFFEE_SHOT_SCALE_SAMPLE) {
            saw_sample = true;
            if (memcmp(event.address, scale_b, sizeof(scale_b)) == 0)
                mixed_device_sample = true;
        }
    }
    CHECK(saw_selection && saw_generation_change && saw_sample &&
          !mixed_device_sample);
    char scale_json[4096] = {};
    uint32_t scale_next = 0;
    uint8_t scale_eof = 0;
    const size_t scale_json_length = coffee_shot_json_scale_event_page_bounded(
        &old_scale, 0, scale_json, sizeof(scale_json), &scale_next, &scale_eof);
    CHECK(scale_json_length != 0 && scale_next == 9 && scale_eof == 1 &&
          strstr(scale_json, "\"raw_byte_18\":21") != nullptr &&
          strstr(scale_json, "\"address\":\"06:05:04:03:02:01\"") != nullptr &&
          strstr(scale_json, "\"reason\":\"malformed\"") != nullptr &&
          strstr(scale_json, "\"reason\":\"tare_submitted\"") != nullptr);
    coffee_shot_sample_page_t old_samples = {};
    CHECK(coffee_shot_store_sample_page(&store, "e2e-shot-1", 0, 16,
        &old_samples) == SQLITE_OK);
    char sample_json[2048] = {};
    const size_t sample_json_length = coffee_shot_json_sample_page(
        &old_samples, 0, sample_json, sizeof(sample_json));
    CHECK(sample_json_length != 0 &&
          strstr(sample_json, "\"temperature_mean_c\":94") != nullptr &&
          strstr(sample_json, "\"display_offset_c\":6") != nullptr &&
          strstr(sample_json, "\"display_offset_c\":10") != nullptr);

    coffee_shot_scale_page_t after_boundary = {};
    CHECK(coffee_shot_store_scale_event_page(&store, "e2e-shot-1", 0, 16,
        &after_boundary) == SQLITE_OK && after_boundary.count == 9);
    coffee_shot_scale_event_t delayed_a_sample = delayed_scale;
    delayed_a_sample.received_us = 320;
    delayed_a_sample.scale_sequence = 88;
    recorder.scale_event(delayed_a_sample);
    coffee_shot_scale_event_t delayed_a_marker = scale_quality(
        COFFEE_SHOT_SCALE_REASON_STALE_GENERATION, 430, 1, 1, scale_a,
        COFFEE_SHOT_SCALE_QUALITY_STALE_GENERATION);
    recorder.scale_event(delayed_a_marker);
    CHECK(drain(&bridge) == SQLITE_OK);
    scale_frame(scale_bytes, 1200, 30, 0x27);
    coffee_scale_raw_frame_t device_b_raw = {};
    memcpy(device_b_raw.bytes, scale_bytes, sizeof(scale_bytes));
    device_b_raw.length = COFFEE_SCALE_FRAME_BYTES;
    device_b_raw.address_type = 1;
    memcpy(device_b_raw.address, scale_b, sizeof(scale_b));
    device_b_raw.received_us = shot_two_start_us + 90;
    device_b_raw.generation = 2;
    coffee_scale_snapshot_t device_b_snapshot = {};
    CHECK(coffee_scale_processor_process_one(&scale_processor, &device_b_raw,
        0, &device_b_snapshot) == COFFEE_SCALE_PROCESS_VALID);
    coffee_shot_scale_event_t device_b_sample = {};
    CHECK(coffee_scale_record_event_from_frame(&device_b_raw,
        COFFEE_SCALE_PROCESS_VALID, &device_b_snapshot, &device_b_sample));
    recorder.scale_event(device_b_sample);
    coffee_shot_scale_event_t spanning_loss = scale_quality(
        COFFEE_SHOT_SCALE_REASON_INGRESS_LOSS, shot_one_end_us - 50, 2, 1, scale_b,
        COFFEE_SHOT_SCALE_QUALITY_INGRESS_LOSS);
    spanning_loss.count = 3;
    spanning_loss.loss_first_us = shot_one_end_us - 50;
    spanning_loss.loss_last_us = shot_two_start_us + 140;
    recorder.scale_event(spanning_loss);
    recorder.qualified_cycle(shot_two_start_us + 110, 91.0f, 0.0f, true);
    recorder.qualified_cycle(shot_two_start_us + 220, 92.0f, 0.0f, true);
    recorder.qualified_cycle(shot_two_start_us + 3000000, 93.0f, 0.0f, true);
    recorder.qualified_cycle(shot_two_start_us + 4000000, 94.0f, 0.0f, true);
    recorder.qualified_cycle(shot_two_start_us + 5000000, 95.0f, 0.0f, true);
    recorder.qualified_cycle(shot_two_end_us, 96.0f, 0.0f, false);
    CHECK(drain(&bridge) == SQLITE_OK);
    coffee_shot_scale_page_t cross_boundary_a = {};
    coffee_shot_scale_page_t cross_boundary_b = {};
    CHECK(coffee_shot_store_scale_event_page(&store, "e2e-shot-1", 0, 16,
        &cross_boundary_a) == SQLITE_OK && cross_boundary_a.count == 9);
    CHECK(coffee_shot_store_scale_event_page(&store, "e2e-shot-2", 0, 16,
        &cross_boundary_b) == SQLITE_NOTFOUND);
    bool saw_delayed_a_sample = false;
    bool saw_delayed_a_marker = false;
    bool saw_a_loss_range = false;
    for (uint16_t i = 0; i < cross_boundary_a.count; ++i) {
        const coffee_shot_scale_event_t &event = cross_boundary_a.events[i].event;
        if (event.kind == COFFEE_SHOT_SCALE_SAMPLE &&
            event.received_us == 320 && event.scale_sequence == 88)
            saw_delayed_a_sample = true;
        if (event.kind == COFFEE_SHOT_SCALE_QUALITY &&
            event.reason == COFFEE_SHOT_SCALE_REASON_STALE_GENERATION &&
            event.received_us == 430)
            saw_delayed_a_marker = true;
        if (event.reason == COFFEE_SHOT_SCALE_REASON_INGRESS_LOSS &&
            event.loss_first_us == shot_one_end_us - 50 &&
            event.loss_last_us == shot_two_start_us + 140 &&
            event.received_us == shot_one_end_us - 50 && event.count == 3)
            saw_a_loss_range = true;
    }
    CHECK(!saw_delayed_a_sample && !saw_delayed_a_marker && !saw_a_loss_range);
    char cross_boundary_json[8192] = {};
    uint32_t cross_boundary_next = 0;
    uint8_t cross_boundary_eof = 0;
    const size_t cross_boundary_length =
        coffee_shot_json_scale_event_page_bounded(&cross_boundary_a, 0,
            cross_boundary_json, sizeof(cross_boundary_json),
            &cross_boundary_next, &cross_boundary_eof);
    char first_loss_json[80] = {};
    char last_loss_json[80] = {};
    snprintf(first_loss_json, sizeof(first_loss_json),
        "\"loss_first_received_us\":%llu",
        static_cast<unsigned long long>(shot_one_end_us - 50));
    snprintf(last_loss_json, sizeof(last_loss_json),
        "\"loss_last_received_us\":%llu",
        static_cast<unsigned long long>(shot_two_start_us + 140));
    CHECK(cross_boundary_length != 0 && cross_boundary_next == 9 &&
          cross_boundary_eof == 1 &&
          strstr(cross_boundary_json, first_loss_json) == nullptr &&
          strstr(cross_boundary_json, last_loss_json) == nullptr);
    coffee_shot_store_close(&store);
    CHECK(coffee_shot_store_open(&store, path) == SQLITE_OK);
    coffee_shot_record_t second = {};
    CHECK(coffee_shot_store_shot_detail(&store, "e2e-shot-2", &second) ==
        SQLITE_NOTFOUND);
    coffee_shot_scale_page_t second_scale = {};
    CHECK(coffee_shot_store_scale_event_page(&store, "e2e-shot-2", 0, 16,
        &second_scale) == SQLITE_NOTFOUND);
    coffee_shot_sample_page_t second_samples = {};
    CHECK(coffee_shot_store_sample_page(&store, "e2e-shot-2", 0, 16,
        &second_samples) == SQLITE_NOTFOUND);
    coffee_shot_pressure_page_t second_pressure = {};
    CHECK(coffee_shot_store_pressure_event_page(&store, "e2e-shot-2", 0, 16,
        &second_pressure) == SQLITE_NOTFOUND);

    coffee_shot_store_close(&store);
    char journal[272] = {};
    snprintf(journal, sizeof(journal), "%s-journal", path);
    unlink(path);
    unlink(journal);
    rmdir(directory);
    CHECK(test_native_owner_lifecycle_store() == 0);
    CHECK(test_stable_scale_policy_and_machine_end() == 0);
    puts("PASS automatic recorder to real SQLite: recipe revision, transformed heat, partial stop, reopen and paged reads");
    return 0;
}
