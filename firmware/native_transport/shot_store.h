#ifndef COFFEE_SHOT_STORE_H
#define COFFEE_SHOT_STORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "bookoo_scale.h"
#include "pressure_sensor.h"
#include "recipe_profile.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct coffee_pump_flow_debug_slot coffee_pump_flow_debug_slot_t;
typedef struct coffee_pump_flow_debug_page coffee_pump_flow_debug_page_t;

#define COFFEE_SHOT_ID_BYTES 33
#define COFFEE_SHOT_QUERY_BYTES 36744U
#define COFFEE_SHOT_STOP_REASON_BYTES 64
#define COFFEE_SHOT_REVIEW_NOTES_BYTES 385
typedef struct {
    uint32_t revision;
    /* Half-point counts in overall, sweetness, smoothness, acidity order.
     * -1 means unrated, so a zero-star score survives a round trip. */
    int8_t scores[4];
    char notes[COFFEE_SHOT_REVIEW_NOTES_BYTES];
    char modifier[sizeof("cappuccino")];
    bool preserve_modifier;  /* Legacy writers omit the field. */
} coffee_shot_review_t;

#define COFFEE_RECIPE_NAME_BYTES 65
#define COFFEE_RECIPE_KIND_BYTES 33
#define COFFEE_RECIPE_BEANS_BYTES 129
#define COFFEE_SHOT_RUNTIME_BYTES 65
#define COFFEE_SHOT_FIRMWARE_BYTES 129
#define COFFEE_SHOT_PROFILE_BYTES 65
#define COFFEE_SHOT_ERROR_BYTES 128
#define COFFEE_STOP_LEARNING_PROFILE_KEY_BYTES 192
#define COFFEE_RECIPE_PAGE_MAX 8
#define COFFEE_SHOT_PAGE_MAX 8
#define COFFEE_SHOT_STATISTICS_PAGE_MAX 8
#define COFFEE_SHOT_SAMPLE_PAGE_MAX 16
#define COFFEE_SHOT_SCALE_EVENT_PAGE_MAX 16
#define COFFEE_SHOT_RECORDING_PAGE_MAX 80
#define COFFEE_SHOT_RECORDING_COLUMNS_PAGE_MAX 256
#define COFFEE_SHOT_PRESSURE_EVENT_PAGE_MAX 16
#define COFFEE_SHOT_MINIMUM_DURATION_US 5000000ULL
#define COFFEE_THERMAL_MODEL_PROFILE_KEY "machine-thermal-v1"
#define COFFEE_THERMAL_MODEL_SEED_GAIN_MICRO_C_S 847400U
#define COFFEE_THERMAL_MODEL_SEED_DELAY_MS 17471U
/* Store-writer result: this identity's history was discarded without commit. */
#define COFFEE_SHOT_STORE_ADMISSION_DROPPED 0x10000

typedef enum {
    COFFEE_SHOT_EVENT_START = 1,
    COFFEE_SHOT_EVENT_SAMPLE = 2,
    COFFEE_SHOT_EVENT_QUALITY = 3,
    COFFEE_SHOT_EVENT_TERMINAL = 4,
    COFFEE_SHOT_EVENT_SCALE = 5,
    COFFEE_SHOT_EVENT_SCALE_UPDATE = 6,
    COFFEE_SHOT_EVENT_DISCARD = 7,
    COFFEE_SHOT_EVENT_PRESSURE = 8,
    COFFEE_SHOT_EVENT_THERMAL = 9,
    COFFEE_SHOT_EVENT_PROFILE = 10,
} coffee_shot_event_type_t;

typedef enum {
    COFFEE_SHOT_THERMAL_PRE_CONTEXT = 1,
    COFFEE_SHOT_THERMAL_LOADING = 2,
    COFFEE_SHOT_THERMAL_EXTRACTION = 3,
    COFFEE_SHOT_THERMAL_RECOVERY = 4,
    COFFEE_SHOT_THERMAL_CLOSE = 5,
} coffee_shot_thermal_phase_t;

typedef enum {
    COFFEE_SHOT_THERMAL_CLOSE_NONE = 0,
    COFFEE_SHOT_THERMAL_CLOSE_RECOVERY_COMPLETE = 1,
    COFFEE_SHOT_THERMAL_CLOSE_NEW_SHOT = 2,
    COFFEE_SHOT_THERMAL_CLOSE_STEAM = 3,
    COFFEE_SHOT_THERMAL_CLOSE_WATER = 4,
    COFFEE_SHOT_THERMAL_CLOSE_CLEANING = 5,
    COFFEE_SHOT_THERMAL_CLOSE_POWER_OR_TELEMETRY = 6,
    COFFEE_SHOT_THERMAL_CLOSE_OWNER_REVOKED = 7,
} coffee_shot_thermal_close_reason_t;

typedef enum {
    COFFEE_SHOT_WATER_LOAD_NONE = 0,
    COFFEE_SHOT_WATER_LOAD_INITIAL_1P3_G_S = 1,
    COFFEE_SHOT_WATER_LOAD_REPORTED_OUTPUT = 2,
} coffee_shot_water_load_source_t;

typedef enum {
    COFFEE_SHOT_FLOW_SOURCE_NONE = 0,
    COFFEE_SHOT_FLOW_SOURCE_SCALE_REPORTED = 1,
    COFFEE_SHOT_FLOW_SOURCE_PUMP_MODEL = 2,
} coffee_shot_flow_source_t;

typedef struct {
    uint64_t reported_output_flow_at_us;
    uint64_t pump_inlet_estimate_at_us;
    uint32_t lost_before;
    int32_t sensor_temperature_milli_c;
    int32_t display_offset_milli_c;
    int32_t heater_request_permille;
    int32_t heater_actual_permille;
    int32_t reported_output_flow_cg_s;
    int32_t pump_inlet_estimate_milli_g_s;
    int32_t water_load_milli_g_s;
    uint32_t heater_owner_id;
    uint32_t path_owner_id;
    uint8_t phase;
    uint8_t close_reason;
    uint8_t sensor_temperature_valid;
    uint8_t display_offset_valid;
    uint8_t heater_request_valid;
    uint8_t heater_actual_valid;
    uint8_t reported_output_flow_valid;
    uint8_t reported_output_flow_source;
    uint8_t pump_inlet_estimate_valid;
    uint8_t pump_inlet_estimate_source;
    uint8_t water_load_valid;
    uint8_t water_load_source;
    uint8_t pump_on;
    uint8_t valve_on;
} coffee_shot_thermal_sample_t;

typedef struct {
    uint64_t at_us;
    coffee_shot_thermal_sample_t sample;
} coffee_shot_thermal_observation_t;

typedef struct {
    uint32_t trace_index;
    uint64_t at_us;
    coffee_shot_thermal_sample_t sample;
} coffee_shot_thermal_record_t;

typedef enum {
    COFFEE_SHOT_SCALE_TAIL_NONE = 0,
    COFFEE_SHOT_SCALE_TAIL_NO_STREAM = 1,
    COFFEE_SHOT_SCALE_TAIL_OPEN = 2,
    COFFEE_SHOT_SCALE_TAIL_STABLE = 3,
    COFFEE_SHOT_SCALE_TAIL_TIMEOUT = 4,
    COFFEE_SHOT_SCALE_TAIL_NEW_BREW = 5,
    COFFEE_SHOT_SCALE_TAIL_MACHINE_INTERRUPTED = 6,
    COFFEE_SHOT_SCALE_TAIL_REBOOT = 7,
    COFFEE_SHOT_SCALE_TAIL_STORAGE_LOSS = 8,
} coffee_shot_scale_tail_reason_t;

typedef enum {
    COFFEE_SHOT_ACTIVE = 1,
    COFFEE_SHOT_COMPLETE = 2,
    COFFEE_SHOT_INCOMPLETE = 3,
    COFFEE_SHOT_INTERRUPTED = 4,
} coffee_shot_status_t;

typedef enum {
    COFFEE_SHOT_PREINFUSION_FAILURE_NONE = 0,
    COFFEE_SHOT_PREINFUSION_FAILURE_PRESSURE_UNAVAILABLE = 1,
    COFFEE_SHOT_PREINFUSION_FAILURE_PRESSURE_TIMEOUT = 2,
    COFFEE_SHOT_PREINFUSION_FAILURE_STOP_REQUEST = 3,
    COFFEE_SHOT_PREINFUSION_FAILURE_CONTROL_CONFLICT = 4,
} coffee_shot_preinfusion_failure_t;

enum {
    COFFEE_SHOT_QUALITY_NONE = 0,
    COFFEE_SHOT_QUALITY_TEMPERATURE_MISSING = 1U << 0,
    COFFEE_SHOT_QUALITY_HEAT_LOSS = 1U << 1,
    COFFEE_SHOT_QUALITY_TELEMETRY_GAP = 1U << 2,
    COFFEE_SHOT_QUALITY_STORAGE_LOSS = 1U << 3,
    COFFEE_SHOT_QUALITY_LATE_OBSERVATION = 1U << 4,
    COFFEE_SHOT_QUALITY_SEQUENCE_GAP = 1U << 5,
    COFFEE_SHOT_QUALITY_STALE_MACHINE = 1U << 6,
    COFFEE_SHOT_QUALITY_HEAT_UNKNOWN_ALL = 1U << 7,
};

typedef struct {
    char id[COFFEE_SHOT_ID_BYTES];
    uint32_t revision;
    char name[COFFEE_RECIPE_NAME_BYTES];
    char coffee_kind[COFFEE_RECIPE_KIND_BYTES];
    char coffee_beans[COFFEE_RECIPE_BEANS_BYTES];
    float coffee_weight_g;
    uint8_t grind_number;
    char grind_letter;
    float target_time_s;
    float target_output_g;
    float target_temperature_c;
    uint8_t pump_strength_percent;
    uint8_t preinfusion_enabled;
    uint8_t preinfusion_start_percent;
    uint16_t preinfusion_target_pressure_mbar;
    float bloom_duration_s;
    float pressurized_bloom_duration_s;
    uint8_t is_unspecified;
    uint8_t archived;
    uint8_t profile_kind;
    uint8_t stage_count;
} coffee_shot_recipe_t;

typedef struct {
    char id[COFFEE_SHOT_ID_BYTES];
    uint32_t expected_revision;
    char name[COFFEE_RECIPE_NAME_BYTES];
    char coffee_kind[COFFEE_RECIPE_KIND_BYTES];
    char coffee_beans[COFFEE_RECIPE_BEANS_BYTES];
    float coffee_weight_g;
    uint8_t grind_number;
    char grind_letter;
    float target_time_s;
    float target_output_g;
    float target_temperature_c;
    uint8_t pump_strength_percent;
    uint8_t preinfusion_enabled;
    uint8_t preinfusion_start_percent;
    uint16_t preinfusion_target_pressure_mbar;
    float bloom_duration_s;
    float pressurized_bloom_duration_s;
    const coffee_profile_write_t *profile;
} coffee_shot_recipe_input_t;

typedef struct {
    char id[COFFEE_SHOT_ID_BYTES];
    char recipe_id[COFFEE_SHOT_ID_BYTES];
    uint32_t recipe_revision;
    char runtime_id[COFFEE_SHOT_RUNTIME_BYTES];
    char firmware_revision[COFFEE_SHOT_FIRMWARE_BYTES];
    char profile_revision[COFFEE_SHOT_PROFILE_BYTES];
    uint8_t preinfusion_enabled;
    uint64_t requested_monotonic_us;
    uint64_t admission_monotonic_us;
    uint64_t start_monotonic_us;
    int64_t start_utc_us;
    uint32_t metric_definition_revision;
} coffee_shot_start_t;

typedef struct {
    uint8_t has_scale_policy_revision;
    uint8_t has_scale_baseline;
    uint8_t has_cup_onset;
    uint8_t has_scale_tail_end;
    uint8_t has_last_weight_delta;
    uint8_t has_final_yield;
    uint8_t has_cup_duration;
    uint8_t has_scale_tail_reason;
    uint16_t scale_policy_revision;
    uint8_t scale_tail_reason;
    uint8_t reserved;
    int32_t scale_baseline_weight_cg;
    uint64_t scale_baseline_start_us;
    uint64_t scale_baseline_end_us;
    uint64_t cup_onset_us;
    uint64_t scale_tail_end_us;
    int32_t last_weight_delta_cg;
    int32_t final_yield_cg;
    uint64_t cup_duration_us;
    uint32_t scale_quality_flags;
} coffee_shot_scale_metrics_t;

typedef struct {
    uint8_t has_bloom_start_us;
    uint8_t has_bloom_end_us;
    uint8_t has_normal_brew_start_us;
    uint8_t failure_reason;
    uint8_t stop_request_failed;
    uint64_t bloom_start_us;
    uint64_t bloom_end_us;
    uint64_t normal_brew_start_us;
} coffee_shot_preinfusion_t;

typedef struct {
    uint8_t type;
    uint8_t terminal_status;
    /* Sample-only requested DimmerLink target, snapshotted at sample emission. */
    uint8_t pump_strength_percent_valid;
    uint8_t pump_strength_percent;
    /* Queue-only stop provenance; not part of the durable shot schema. */
    uint8_t thermal_close_reason;
    uint64_t sequence;
    uint64_t event_at_us;
    coffee_shot_start_t start;
    uint32_t quality_flags;
    uint16_t sample_index;
    uint8_t cycle_count;
    uint8_t temperature_observations;
    uint8_t heater_observations;
    uint8_t temperature_valid;
    uint8_t heat_valid;
    float temperature_mean_c;
    float display_offset_mean_c;
    float heater_percent;
    uint64_t interval_start_us;
    uint64_t interval_end_us;
    uint64_t expected_sequence;
    union {
        coffee_shot_scale_event_t scale;
        coffee_shot_thermal_sample_t thermal;
        char stop_reason[COFFEE_SHOT_STOP_REASON_BYTES];  // Terminal only.
    };
    coffee_shot_scale_metrics_t scale_metrics;
    uint32_t scale_quality_flags;
    coffee_pressure_event_t pressure;
    union {
        coffee_shot_preinfusion_t preinfusion;
        coffee_profile_trace_entry_t profile;
    };
} coffee_shot_event_t;

typedef struct {
    coffee_shot_start_t start;
    uint64_t failed_sequence;
    uint64_t failed_at_us;
    uint32_t quality_flags;
    uint32_t generation;
    uint32_t revision;
    uint8_t has_secondary;
    /* Set only for a full machine sample or an observed normal stop >= 5s. */
    uint8_t minimum_duration_observed;
    uint8_t secondary_minimum_duration_observed;
    uint8_t reserved;
    coffee_shot_start_t secondary_start;
    uint64_t secondary_failed_sequence;
    uint64_t secondary_failed_at_us;
    uint32_t secondary_quality_flags;
} coffee_shot_loss_t;

typedef struct {
    uint16_t count;
    uint32_t next_offset;
    uint8_t eof;
    coffee_shot_recipe_t recipes[COFFEE_RECIPE_PAGE_MAX];
} coffee_shot_recipe_page_t;

typedef struct {
    uint8_t status;
    uint32_t quality_flags;
    uint64_t start_monotonic_us;
    uint64_t end_monotonic_us;
    int64_t start_utc_us;
    uint8_t has_end;
    uint8_t has_start_utc;
    uint32_t scale_quality_flags;
    uint8_t has_scale_policy_revision;
    uint8_t has_scale_baseline;
    uint8_t has_cup_onset;
    uint8_t has_scale_tail_end;
    uint8_t has_last_weight_delta;
    uint8_t has_final_yield;
    uint8_t has_cup_duration;
    uint8_t has_scale_tail_reason;
    uint16_t scale_policy_revision;
    uint8_t scale_tail_reason;
    uint8_t reserved;
    int32_t scale_baseline_weight_cg;
    uint64_t scale_baseline_start_us;
    uint64_t scale_baseline_end_us;
    uint64_t cup_onset_us;
    uint64_t scale_tail_end_us;
    int32_t last_weight_delta_cg;
    int32_t final_yield_cg;
    uint64_t cup_duration_us;
    coffee_shot_start_t identity;
    coffee_shot_recipe_t recipe;
    coffee_shot_preinfusion_t preinfusion;
    char stop_reason[COFFEE_SHOT_STOP_REASON_BYTES];
    uint8_t profile_trace_count;
    coffee_profile_trace_entry_t profile_trace[COFFEE_RECIPE_PROFILE_TRACE_ENTRIES];
} coffee_shot_record_t;

typedef enum {
    COFFEE_SHOT_LIVE_IDLE = 0,
    COFFEE_SHOT_LIVE_MACHINE = 1,
    COFFEE_SHOT_LIVE_TAIL = 2,
} coffee_shot_live_phase_t;

/* Summary of the same valid machine intervals exposed by shot_samples. */
typedef struct {
    float temperature_min_c, temperature_max_c;
    double heat_sum;
    uint32_t temperature_intervals, heater_observations;
} coffee_shot_review_stats_t;

typedef struct {
    uint8_t available;
    uint8_t terminal_status;
    uint8_t scale_tail_reason;
    uint8_t has_final_yield;
    uint32_t sequence;
    uint32_t quality_flags;
    uint32_t scale_quality_flags;
    uint32_t scale_generation;
    uint8_t scale_address_type;
    uint8_t scale_address[6];
    uint64_t machine_end_us;
    uint64_t tail_end_us;
    int32_t final_yield_cg;
    char shot_id[COFFEE_SHOT_ID_BYTES];
    uint64_t recipe_identity_hash;
    uint32_t recipe_revision;
    coffee_shot_preinfusion_t preinfusion;
    coffee_shot_review_stats_t review;
} coffee_shot_completed_summary_t;

typedef struct {
    uint8_t phase;
    uint8_t scale_eligible;
    uint8_t has_machine_end;
    uint8_t has_cup_onset;
    uint8_t has_last_weight_delta;
    uint8_t scale_tail_reason;
    uint16_t scale_policy_revision;
    uint32_t scale_quality_flags;
    uint32_t scale_flow_epoch;
    uint32_t shot_scale_epoch;
    uint32_t cup_onset_epoch;
    char shot_id[COFFEE_SHOT_ID_BYTES];
    uint64_t recipe_identity_hash;
    uint32_t recipe_revision;
    uint64_t start_monotonic_us;
    uint64_t machine_end_us;
    uint64_t cup_onset_us;
    uint64_t tail_deadline_us;
    int32_t last_weight_delta_cg;
    coffee_shot_preinfusion_t preinfusion;
    coffee_shot_review_stats_t review;
    coffee_shot_completed_summary_t completed;
} coffee_shot_live_summary_t;

typedef struct {
    uint16_t count;
    uint32_t next_offset;
    uint8_t eof;
    uint32_t total_count;
    coffee_shot_record_t shots[COFFEE_SHOT_PAGE_MAX];
} coffee_shot_page_t;

typedef struct {
    char id[COFFEE_SHOT_ID_BYTES];
    int64_t start_utc_us;
    char recipe_id[COFFEE_SHOT_ID_BYTES];
    uint32_t recipe_revision;
    char recipe_name[COFFEE_RECIPE_NAME_BYTES];
    uint8_t has_dry_dose;
    float dry_dose_g;
    uint8_t has_final_yield;
    int32_t final_yield_cg;
} coffee_shot_statistics_record_t;

typedef struct {
    uint16_t count;
    uint8_t has_more;
    int64_t snapshot_rowid;
    coffee_shot_statistics_record_t shots[COFFEE_SHOT_STATISTICS_PAGE_MAX];
} coffee_shot_statistics_page_t;

typedef struct {
    uint16_t index;
    uint8_t cycle_count;
    uint8_t temperature_observations;
    uint8_t heater_observations;
    uint8_t temperature_valid;
    uint8_t display_offset_valid;
    uint8_t heat_valid;
    float temperature_mean_c;
    float display_offset_c;
    float heater_percent;
    uint32_t quality_flags;
    uint64_t start_us;
    uint64_t end_us;
    /* Requested target at sample emission; invalid for legacy/unmatched data. */
    uint8_t pump_strength_percent_valid;
    uint8_t pump_strength_percent;
} coffee_shot_sample_t;

typedef struct {
    uint16_t count;
    uint16_t thermal_count;
    uint32_t next_offset;
    uint8_t eof;
    uint8_t thermal_eof;
    coffee_shot_sample_t samples[COFFEE_SHOT_RECORDING_COLUMNS_PAGE_MAX];
    coffee_shot_thermal_record_t thermal_samples[
        COFFEE_SHOT_RECORDING_COLUMNS_PAGE_MAX];
} coffee_shot_sample_page_t;

typedef struct {
    uint64_t event_sequence;
    coffee_shot_scale_event_t event;
} coffee_shot_scale_record_t;

typedef struct {
    uint16_t count;
    uint32_t next_offset;
    uint8_t eof;
    coffee_shot_scale_record_t events[COFFEE_SHOT_RECORDING_COLUMNS_PAGE_MAX];
} coffee_shot_scale_page_t;

typedef struct {
    uint64_t event_sequence;
    coffee_pressure_event_t event;
} coffee_shot_pressure_record_t;

typedef struct {
    uint16_t count;
    uint32_t next_offset;
    uint8_t eof;
    coffee_shot_pressure_record_t events[COFFEE_SHOT_RECORDING_COLUMNS_PAGE_MAX];
} coffee_shot_pressure_page_t;

typedef struct {
    char profile_key[COFFEE_STOP_LEARNING_PROFILE_KEY_BYTES];
    char shot_id[COFFEE_SHOT_ID_BYTES];
    int32_t target_cg;
    int32_t final_yield_cg;
} coffee_stop_learning_update_t;

typedef struct {
    uint8_t available;
    uint8_t schema_version;
    uint16_t reserved;
    uint32_t revision;
    int32_t correction_cg;
    char profile_key[COFFEE_STOP_LEARNING_PROFILE_KEY_BYTES];
    char last_trained_shot_id[COFFEE_SHOT_ID_BYTES];
} coffee_stop_learning_state_t;

typedef struct {
    char shot_id[COFFEE_SHOT_ID_BYTES];
    char recipe_id[COFFEE_SHOT_ID_BYTES];
    uint32_t recipe_revision;
    uint32_t heater_gain_micro_c_s;
    uint32_t heater_delay_ms;
    int32_t rmse_milli_c;
    uint32_t sample_count;
    uint16_t support_count;
    uint32_t delay_grid_index;
    uint8_t reason;
} coffee_temperature_model_fit_t;

typedef struct {
    uint8_t available;
    uint8_t schema_version;
    uint8_t update_reason;
    uint8_t reserved;
    uint32_t revision;
    uint32_t multiplier_ppm;
    int32_t last_target_milli_c;
    int32_t last_mean_error_milli_c;
    int32_t last_peak_temperature_milli_c;
    int32_t last_change_ppm;
    uint32_t last_sample_count;
    uint16_t last_saturation_permille;
    uint16_t reserved2;
    uint64_t last_duration_us;
    char profile_key[COFFEE_STOP_LEARNING_PROFILE_KEY_BYTES];
    char last_trained_shot_id[COFFEE_SHOT_ID_BYTES];
    uint8_t thermal_model_available;
    uint8_t thermal_fit_reason;
    uint16_t thermal_fit_support_count;
    uint32_t heater_gain_micro_c_s;
    uint32_t heater_delay_ms;
    int32_t thermal_fit_rmse_milli_c;
    uint32_t thermal_fit_sample_count;
    uint32_t thermal_fit_delay_grid_index;
    uint32_t thermal_fit_recipe_revision;
    char thermal_fit_shot_id[COFFEE_SHOT_ID_BYTES];
    char thermal_fit_recipe_id[COFFEE_SHOT_ID_BYTES];
} coffee_temperature_learning_state_t;

typedef enum {
    COFFEE_THERMAL_FIT_NONE = 0,
    COFFEE_THERMAL_FIT_ACCEPTED = 1,
    COFFEE_THERMAL_FIT_INSUFFICIENT = 2,
    COFFEE_THERMAL_FIT_MISSING_INPUT = 3,
    COFFEE_THERMAL_FIT_FLAT_INPUT = 4,
    COFFEE_THERMAL_FIT_DEGENERATE = 5,
    COFFEE_THERMAL_FIT_UNPHYSICAL = 6,
    COFFEE_THERMAL_FIT_MODE_PREEMPTED = 7,
    COFFEE_THERMAL_FIT_STORAGE_ERROR = 8,
    COFFEE_THERMAL_FIT_DELAY_UNIDENTIFIABLE = 9,
} coffee_thermal_fit_reason_t;

typedef struct coffee_shot_store_t {
#ifdef __cplusplus
    coffee_shot_store_t() = default;
    coffee_shot_store_t(const coffee_shot_store_t &) = delete;
    coffee_shot_store_t &operator=(const coffee_shot_store_t &) = delete;
#endif
    // The Rust task retains all SQLite state. Only status crosses this interface.
    uint8_t ready;
    char error[COFFEE_SHOT_ERROR_BYTES];
} coffee_shot_store_t;

int coffee_shot_store_extended_error(coffee_shot_store_t *store, int fallback);
#ifndef ESP_PLATFORM
void *coffee_shot_store_test_db(coffee_shot_store_t *store);
#endif

#ifdef COFFEE_SHOT_STORE_TESTING
typedef enum {
    COFFEE_SHOT_STORE_TEST_INSERT_SAMPLE = 1,
    COFFEE_SHOT_STORE_TEST_INSERT_SCALE = 2,
    COFFEE_SHOT_STORE_TEST_INSERT_PRESSURE = 3,
} coffee_shot_store_test_insert_kind_t;
typedef void (*coffee_shot_store_test_insert_timing_fn)(
    void *context, coffee_shot_store_test_insert_kind_t kind,
    uint64_t elapsed_ns);

void coffee_shot_store_test_set_insert_timing_hook(
    coffee_shot_store_t *store,
    coffee_shot_store_test_insert_timing_fn callback, void *context);

#endif

int coffee_shot_store_open(coffee_shot_store_t *store, const char *path);
void coffee_shot_store_close(coffee_shot_store_t *store);
/* Stage raw readings in TEMP SQLite tables and persist history when it closes. */
int coffee_shot_store_apply_event(coffee_shot_store_t *store,
                                  const coffee_shot_event_t *event);
int coffee_shot_store_apply_loss(coffee_shot_store_t *store,
                                 const coffee_shot_loss_t *loss);
/* Predicate shared by the producer's out-of-queue loss latch and the store. */
bool coffee_shot_event_has_minimum_duration(
    const coffee_shot_event_t *event);
int coffee_db_selection(coffee_shot_store_t *store,
    coffee_shot_recipe_t *recipe, coffee_profile_program_t *program);
bool coffee_db_fit_begin(coffee_shot_store_t *store, void *slot,
    size_t bytes, const coffee_shot_event_t *event);
bool coffee_db_fit_pending(coffee_shot_store_t *store);
int coffee_db_fit_next(coffee_shot_store_t *store, void *slot, bool reset_pending);
bool coffee_debug_store(coffee_shot_store_t *store);
int coffee_shot_store_stop_learning_load(coffee_shot_store_t *store,
    coffee_stop_learning_state_t *state);
int coffee_shot_store_temperature_learning_load(
    coffee_shot_store_t *store, coffee_temperature_learning_state_t *state);

#ifndef ESP_PLATFORM
// Individual operations are available to the differential host tests.
// The firmware submits typed requests to the storage owner.
int coffee_shot_store_recipe_program(coffee_shot_store_t *store,
    const coffee_shot_recipe_t *recipe, coffee_profile_program_t *program);
int coffee_shot_store_selected_recipe(coffee_shot_store_t *store,
                                      coffee_shot_recipe_t *result);
int coffee_shot_store_shot_detail(coffee_shot_store_t *store,
                                  const char *id,
                                  coffee_shot_record_t *record);
/* History pages by row offset. Sequential fitting seeks by trace index
 * instead, so skipped indices and long shots need no repeated scans. */
int coffee_shot_store_thermal_page(
    coffee_shot_store_t *store, const char *id, uint32_t first_index,
    uint32_t offset, uint16_t limit, bool history, coffee_shot_thermal_record_t *rows,
    uint16_t *count, uint8_t *eof);
int coffee_shot_store_temperature_model_fit_apply(
    coffee_shot_store_t *store, const coffee_temperature_model_fit_t *fit,
    coffee_temperature_learning_state_t *state);

int coffee_shot_store_recipe_create(coffee_shot_store_t *store,
                                    const coffee_shot_recipe_input_t *input,
                                    coffee_shot_recipe_t *result);
int coffee_shot_store_recipe_revise(coffee_shot_store_t *store,
                                    const coffee_shot_recipe_input_t *input,
                                    coffee_shot_recipe_t *result);
int coffee_shot_store_recipe_archive(coffee_shot_store_t *store,
                                     const char *id,
                                     uint32_t expected_revision);
int coffee_shot_store_recipe_select(coffee_shot_store_t *store,
                                    const char *id, uint32_t revision,
                                    coffee_shot_recipe_t *result);
int coffee_shot_store_recipe_select_program(coffee_shot_store_t *store,
    const char *id, uint32_t revision, coffee_shot_recipe_t *result,
    coffee_profile_program_t *program);
int coffee_shot_store_recipe_profile_text(coffee_shot_store_t *store,
    const coffee_shot_recipe_t *recipe, char *output, size_t capacity, size_t *length);
int coffee_shot_store_recipe_detail(coffee_shot_store_t *store,
                                    const char *id, uint32_t revision,
                                    coffee_shot_recipe_t *result);
int coffee_shot_store_recipe_page(coffee_shot_store_t *store,
                                  uint32_t offset, uint16_t limit,
                                  bool include_archived,
                                  coffee_shot_recipe_page_t *page);
int coffee_shot_store_recipe_library(coffee_shot_store_t *store,
    uint32_t offset, uint16_t limit, bool include_archived, bool include_drafts,
    coffee_shot_recipe_page_t *page);
int coffee_shot_store_shot_page(coffee_shot_store_t *store,
                                uint32_t offset, uint16_t limit,
                                coffee_shot_page_t *page);
int coffee_shot_store_shot_statistics_page(
    coffee_shot_store_t *store, int64_t from_utc_us, int64_t to_utc_us,
    bool has_snapshot, int64_t snapshot_rowid, bool has_cursor,
    int64_t cursor_start_utc_us, const char *cursor_id, uint16_t limit,
    coffee_shot_statistics_page_t *page);
int coffee_shot_store_review(coffee_shot_store_t *store, const char *id,
                            const coffee_shot_review_t *edit,
                            coffee_shot_review_t *result);
int coffee_shot_store_sample_page(coffee_shot_store_t *store,
                                  const char *id, uint32_t offset,
                                  uint16_t limit,
                                  coffee_shot_sample_page_t *page);
int coffee_shot_store_scale_event_page(coffee_shot_store_t *store,
                                       const char *id, uint32_t offset,
                                       uint16_t limit,
                                       coffee_shot_scale_page_t *page);
int coffee_shot_store_pressure_event_page(coffee_shot_store_t *store,
                                          const char *id, uint32_t offset,
                                          uint16_t limit,
                                          coffee_shot_pressure_page_t *page);
int coffee_shot_store_flow_debug_write(
    coffee_shot_store_t *store,
    const coffee_pump_flow_debug_slot_t *slot);
int coffee_shot_store_flow_debug_page(
    coffee_shot_store_t *store, const char *id, uint32_t offset,
    uint16_t limit, coffee_pump_flow_debug_page_t *page);
int coffee_shot_store_stop_learning_apply(coffee_shot_store_t *store,
    const coffee_stop_learning_update_t *update,
    coffee_stop_learning_state_t *state);
int coffee_shot_store_stop_learning_reset(coffee_shot_store_t *store,
    const char *profile_key, coffee_stop_learning_state_t *state);
int coffee_shot_store_temperature_learning_reset(
    coffee_shot_store_t *store, const char *profile_key,
    coffee_temperature_learning_state_t *state);
#endif

#ifdef __cplusplus
}
#endif

#endif
