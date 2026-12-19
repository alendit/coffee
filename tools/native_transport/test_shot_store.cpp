#include "shot_store.h"
#include "pump_flow_debug.h"
#include "coffee_sqlite_vfs.h"
#include "shot_json.h"
#include "temperature_learning.h"

#include <sqlite3.h>
#include <thread>

#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static bool s_fail_admission_allocation = false;

extern "C" bool coffee_shot_store_test_fail_admission_allocation() {
    if (!s_fail_admission_allocation) return false;
    s_fail_admission_allocation = false;
    return true;
}

#define CHECK(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #condition); \
        return 1; \
    } \
} while (0)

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

#define DROP_RECIPE_PROFILE_COLUMNS \
    "DROP TABLE shot_reviews;" \
    "ALTER TABLE shots DROP COLUMN stop_reason;" \
    "ALTER TABLE recipe_revisions DROP COLUMN pressurized_bloom_duration_s;" \
    "ALTER TABLE recipe_revisions DROP COLUMN profile_kind;" \
    "ALTER TABLE recipe_revisions DROP COLUMN stage_count;" \
    "ALTER TABLE recipe_revisions DROP COLUMN profile_program;" \
    "DROP TABLE recipe_profile_text_chunks;" \
    "ALTER TABLE shots DROP COLUMN stage_trace;" \
    "DROP INDEX shots_by_utc_id;"

typedef struct {
    uint32_t version, stage_count, finish_count;
    coffee_profile_exit_t finish[COFFEE_RECIPE_PROFILE_EXITS];
    coffee_profile_stage_t stages[COFFEE_RECIPE_PROFILE_STAGES];
} coffee_profile_program_v1_t;
static_assert(sizeof(coffee_profile_program_v1_t) == COFFEE_RECIPE_PROFILE_V1_SIZE,
              "fixture must use the exact prior v1 SQLite blob layout");

static bool replace_stored_program(sqlite3 *connection, const void *bytes, size_t length) {
    sqlite3_stmt *statement = nullptr;
    if (sqlite3_prepare_v2(connection,
            "UPDATE recipe_revisions SET profile_program=? WHERE recipe_id='staged' AND revision=1",
            -1, &statement, nullptr) != SQLITE_OK) return false;
    sqlite3_bind_blob(statement, 1, bytes, static_cast<int>(length), SQLITE_TRANSIENT);
    const int step = sqlite3_step(statement);
    const int finalized = sqlite3_finalize(statement);
    return step == SQLITE_DONE && finalized == SQLITE_OK;
}

static coffee_shot_event_t start_event(const char *id, const char *recipe_id,
                                       uint32_t revision, uint64_t at) {
    coffee_shot_event_t event = {};
    event.type = COFFEE_SHOT_EVENT_START;
    event.sequence = 1;
    event.event_at_us = at;
    snprintf(event.start.id, sizeof(event.start.id), "%s", id);
    snprintf(event.start.recipe_id, sizeof(event.start.recipe_id), "%s", recipe_id);
    event.start.recipe_revision = revision;
    snprintf(event.start.runtime_id, sizeof(event.start.runtime_id), "runtime-a");
    snprintf(event.start.firmware_revision, sizeof(event.start.firmware_revision),
             "firmware-a");
    snprintf(event.start.profile_revision, sizeof(event.start.profile_revision),
             "profile-a");
    event.start.start_monotonic_us = at;
    event.start.start_utc_us = 1760000000000000LL;
    event.start.metric_definition_revision = 1;
    return event;
}

static coffee_shot_event_t sample_event(const coffee_shot_start_t *start,
                                        uint64_t sequence, uint16_t index,
                                        uint64_t begin, uint64_t end,
                                        uint8_t cycles, float temperature,
                                        float heat) {
    coffee_shot_event_t event = {};
    event.type = COFFEE_SHOT_EVENT_SAMPLE;
    event.sequence = sequence;
    event.event_at_us = end;
    event.start = *start;
    event.sample_index = index;
    event.interval_start_us = begin;
    event.interval_end_us = end;
    event.cycle_count = cycles;
    event.temperature_valid = 1;
    event.temperature_observations = cycles;
    event.temperature_mean_c = temperature;
    event.heat_valid = 1;
    event.heater_observations = 4;
    event.heater_percent = heat;
    return event;
}

static coffee_shot_event_t terminal_event(const coffee_shot_start_t *start,
                                           uint64_t sequence, uint64_t end,
                                           uint8_t status) {
    coffee_shot_event_t event = {};
    event.type = COFFEE_SHOT_EVENT_TERMINAL;
    event.sequence = sequence;
    event.expected_sequence = sequence;
    event.event_at_us = end;
    event.start = *start;
    event.terminal_status = status;
    return event;
}

static int staged_revision_store(const char *path) {
    coffee_shot_store_t store = {};
    CHECK(coffee_shot_store_open(&store, path) == SQLITE_OK);
    coffee_shot_recipe_input_t recipe = {};
    strcpy(recipe.id, "legacy");
    strcpy(recipe.name, "Legacy");
    strcpy(recipe.coffee_kind, "espresso");
    strcpy(recipe.coffee_beans, "coffee");
    recipe.coffee_weight_g = 18.0f;
    recipe.grind_number = 9;
    recipe.grind_letter = 'E';
    recipe.target_time_s = 28.0f;
    recipe.target_output_g = 36.0f;
    coffee_shot_recipe_t selected = {};
    CHECK(coffee_shot_store_recipe_create(&store, &recipe, &selected) == SQLITE_OK);
    CHECK(coffee_shot_store_recipe_select(&store, "legacy", 1, &selected) == SQLITE_OK);
    CHECK(sqlite3_exec(static_cast<sqlite3 *>(coffee_shot_store_test_db(&store)),
        DROP_RECIPE_PROFILE_COLUMNS "PRAGMA user_version=18;",
        nullptr, nullptr, nullptr) == SQLITE_OK);
    coffee_shot_store_close(&store);
    CHECK(coffee_shot_store_open(&store, path) == SQLITE_OK);
    CHECK(coffee_shot_store_selected_recipe(&store, &selected) == SQLITE_OK &&
          strcmp(selected.id, "legacy") == 0 && selected.profile_kind == COFFEE_RECIPE_VICTORIA);

    recipe = {};
    strcpy(recipe.id, "staged");
    strcpy(recipe.name, "Staged");
    recipe.target_output_g = 36.0f;
    coffee_profile_write_t write = {};
    write.kind = COFFEE_RECIPE_STAGES;
    write.program.version = COFFEE_RECIPE_PROFILE_VERSION;
    write.program.stage_count = 1;
    write.program.stages[0].pump = COFFEE_PROFILE_PUMP_PRESSURE;
    write.program.stages[0].end = 6.0f;
    write.program.finish_count = 1;
    write.program.finish[0] = {COFFEE_PROFILE_CUP_WEIGHT, 0, COFFEE_PROFILE_FINISH, 0, 36.0f};
    char profile[11000] = {};
    memset(profile, ' ', sizeof(profile) - 1);
    const char prefix[] = "{\"origin\":\"manual\",\"original\":\"line 1\\nline 2\"";
    memcpy(profile, prefix, sizeof(prefix) - 1);
    profile[sizeof(profile) - 2] = '}';
    write.text = profile;
    write.text_length = strlen(profile);
    recipe.profile = &write;
    CHECK(coffee_shot_store_recipe_create(&store, &recipe, &selected) == SQLITE_OK);

    /* A pre-v2 SQLite row contains the exact 2756-byte v1 ABI prefix. The
       store owner must normalize it in memory without rewriting history. */
    coffee_profile_program_v1_t legacy_program = {};
    legacy_program.version = COFFEE_RECIPE_PROFILE_V1_VERSION;
    legacy_program.stage_count = 1;
    legacy_program.stages[0].pump = COFFEE_PROFILE_PUMP_PRESSURE;
    legacy_program.stages[0].end = 6.0f;
    legacy_program.finish_count = 1;
    legacy_program.finish[0] = {COFFEE_PROFILE_CUP_WEIGHT, 0,
        COFFEE_PROFILE_FINISH, 0, 36.0f};
    sqlite3 *connection = static_cast<sqlite3 *>(coffee_shot_store_test_db(&store));
    int setting = 0;
    CHECK(sqlite3_db_config(connection, SQLITE_DBCONFIG_DEFENSIVE, -1, &setting) == SQLITE_OK && setting);
    CHECK(sqlite3_db_config(connection, SQLITE_DBCONFIG_TRUSTED_SCHEMA, -1, &setting) == SQLITE_OK && !setting);
    CHECK(sqlite3_db_config(connection, SQLITE_DBCONFIG_ENABLE_QPSG, -1, &setting) == SQLITE_OK && setting);
    CHECK(sqlite3_limit(connection, SQLITE_LIMIT_COMPOUND_SELECT, -1) == 8);
    CHECK(sqlite3_limit(connection, SQLITE_LIMIT_VDBE_OP, -1) == 10000);
    CHECK(sqlite3_exec(connection, "DROP TRIGGER recipe_revisions_no_update;",
        nullptr, nullptr, nullptr) == SQLITE_OK);
    CHECK(replace_stored_program(connection, &legacy_program, sizeof(legacy_program)));
    coffee_profile_program_t normalized = {};
    CHECK(coffee_shot_store_recipe_program(&store, &selected, &normalized) == SQLITE_OK &&
        normalized.version == COFFEE_RECIPE_PROFILE_VERSION &&
        normalized.stage_count == 1 && normalized.stages[0].end == 6.0f &&
        normalized.count_time_from[0] == 0);
    coffee_profile_program_v1_t mismatched_v1 = legacy_program;
    mismatched_v1.version = COFFEE_RECIPE_PROFILE_VERSION;
    CHECK(replace_stored_program(connection, &mismatched_v1, sizeof(mismatched_v1)));
    CHECK(coffee_shot_store_recipe_program(&store, &selected, &normalized) == SQLITE_CORRUPT);
    coffee_profile_program_t mismatched_v2 = write.program;
    mismatched_v2.version = COFFEE_RECIPE_PROFILE_V1_VERSION;
    CHECK(replace_stored_program(connection, &mismatched_v2, sizeof(mismatched_v2)));
    CHECK(coffee_shot_store_recipe_program(&store, &selected, &normalized) == SQLITE_CORRUPT);
    CHECK(replace_stored_program(connection, &legacy_program, sizeof(legacy_program)));
    sqlite3_stmt *stored = nullptr;
    CHECK(sqlite3_prepare_v2(connection,
        "SELECT profile_program FROM recipe_revisions WHERE recipe_id='staged' AND revision=1",
        -1, &stored, nullptr) == SQLITE_OK);
    CHECK(sqlite3_step(stored) == SQLITE_ROW &&
        sqlite3_column_bytes(stored, 0) == static_cast<int>(sizeof(legacy_program)));
    coffee_profile_program_v1_t unchanged = {};
    memcpy(&unchanged, sqlite3_column_blob(stored, 0), sizeof(unchanged));
    CHECK(unchanged.version == COFFEE_RECIPE_PROFILE_V1_VERSION &&
        unchanged.stages[0].end == 6.0f);
    CHECK(sqlite3_finalize(stored) == SQLITE_OK);
    CHECK(sqlite3_exec(connection,
        "CREATE TRIGGER recipe_revisions_no_update BEFORE UPDATE ON recipe_revisions"
        " BEGIN SELECT RAISE(ABORT,'recipe revisions are immutable'); END;",
        nullptr, nullptr, nullptr) == SQLITE_OK);

    coffee_profile_program_t latched = {};
    CHECK(coffee_shot_store_recipe_select_program(&store, "staged", 1,
        &selected, &latched) == SQLITE_OK && latched.stages[0].end == 6.0f);
    CHECK(selected.stage_count == 1 && selected.target_time_s == 0.0f);

    coffee_shot_event_t start = start_event("staged-shot", "staged", 1, 1000000);
    CHECK(coffee_shot_store_apply_event(&store, &start) == SQLITE_OK);
    recipe.expected_revision = 1;
    write.program.stages[0].end = 4.0f;
    CHECK(coffee_shot_store_recipe_revise(&store, &recipe, &selected) == SQLITE_OK);
    CHECK(coffee_shot_store_recipe_revise(&store, &recipe, &selected) == SQLITE_CONSTRAINT);
    CHECK(coffee_shot_store_selected_recipe(&store, &selected) == SQLITE_OK &&
          selected.revision == 1);
    coffee_profile_program_t next = {};
    CHECK(coffee_shot_store_recipe_select_program(&store, "staged", 2,
        &selected, &next) == SQLITE_OK && next.stages[0].end == 4.0f);
    CHECK(latched.stages[0].end == 6.0f);

    coffee_shot_event_t stage = {};
    stage.type = COFFEE_SHOT_EVENT_PROFILE;
    stage.start = start.start;
    stage.event_at_us = 7000000;
    stage.profile = {6000, latched.stages[0].end, 22.0f, 0,
        COFFEE_PROFILE_PUMP_PRESSURE, COFFEE_PROFILE_TRACE_PREDICTIVE_YIELD, 0,
        COFFEE_PROFILE_FINISH};
    CHECK(coffee_shot_store_apply_event(&store, &stage) == SQLITE_OK);
    coffee_shot_event_t terminal = terminal_event(&start.start, 2, 7000000,
        COFFEE_SHOT_COMPLETE);
    CHECK(coffee_shot_store_apply_event(&store, &terminal) == SQLITE_OK);
    coffee_shot_store_close(&store);

    CHECK(coffee_shot_store_open(&store, path) == SQLITE_OK);
    CHECK(coffee_shot_store_selected_recipe(&store, &selected) == SQLITE_OK &&
          selected.revision == 2);
    CHECK(coffee_shot_store_recipe_program(&store, &selected, &next) == SQLITE_OK &&
          next.stages[0].end == 4.0f);
    coffee_shot_record_t recorded = {};
    CHECK(coffee_shot_store_shot_detail(&store, "staged-shot", &recorded) == SQLITE_OK &&
          recorded.recipe.revision == 1 && recorded.profile_trace_count == 1 &&
          recorded.profile_trace[0].target == 6.0f);
    char staged_json[4096] = {};
    CHECK(coffee_shot_json_shot_detail(&recorded, staged_json,
        sizeof(staged_json)) != 0 &&
        strstr(staged_json, "\"pump\":\"pressure\"") != nullptr &&
        strstr(staged_json, "\"target_unit\":\"bar\"") != nullptr);
    recorded.profile_trace[0].pump = COFFEE_PROFILE_PUMP_WATER_FLOW;
    CHECK(coffee_shot_json_shot_detail(&recorded, staged_json,
        sizeof(staged_json)) != 0 &&
        strstr(staged_json, "\"pump\":\"water_flow\"") != nullptr &&
        strstr(staged_json, "\"target_unit\":\"estimated_inlet_mL/s\"") != nullptr);
    recorded.profile_trace[0].pump = COFFEE_PROFILE_PUMP_TIME;
    CHECK(coffee_shot_json_shot_detail(&recorded, staged_json,
        sizeof(staged_json)) != 0 &&
        strstr(staged_json, "\"pump\":\"time\"") != nullptr &&
        strstr(staged_json, "\"target_unit\":\"cup_g/s\"") != nullptr);
    char restored[sizeof(profile)] = {};
    size_t restored_length = 0;
    CHECK(coffee_shot_store_recipe_profile_text(&store, &recorded.recipe,
        restored, sizeof(restored), &restored_length) == SQLITE_OK &&
        restored_length == write.text_length && strcmp(restored, profile) == 0);
    strcpy(recipe.id, "draft");
    recipe.expected_revision = 0;
    write.kind = COFFEE_RECIPE_DRAFT;
    write.program = {};
    CHECK(coffee_shot_store_recipe_create(&store, &recipe, &selected) == SQLITE_OK);
    CHECK(coffee_shot_store_recipe_select(&store, "draft", 1, &selected) == SQLITE_CONSTRAINT);
    coffee_shot_recipe_page_t page = {};
    CHECK(coffee_shot_store_recipe_library(&store, 0, 8, false, false, &page) == SQLITE_OK);
    for (unsigned i = 0; i < page.count; ++i)
        CHECK(page.recipes[i].profile_kind != COFFEE_RECIPE_DRAFT);
    CHECK(coffee_shot_store_recipe_library(&store, 0, 8, false, true, &page) == SQLITE_OK &&
          page.recipes[0].profile_kind == COFFEE_RECIPE_DRAFT);
    coffee_shot_store_close(&store);
    return 0;
}

static int read_file(const char *path, unsigned char *buffer, size_t capacity,
                     size_t *length) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) return errno;
    ssize_t count = read(fd, buffer, capacity);
    int saved = errno;
    close(fd);
    if (count < 0) return saved;
    *length = static_cast<size_t>(count);
    return 0;
}

static int read_sql_integer(sqlite3 *connection, const char *sql, int *value) {
    sqlite3_stmt *statement = nullptr;
    int rc = sqlite3_prepare_v2(connection, sql, -1, &statement, nullptr);
    if (rc != SQLITE_OK) return rc;
    rc = sqlite3_step(statement);
    if (rc == SQLITE_ROW) {
        *value = sqlite3_column_int(statement, 0);
        rc = SQLITE_OK;
    }
    const int finalize_rc = sqlite3_finalize(statement);
    return rc == SQLITE_OK ? finalize_rc : rc;
}

static coffee_shot_event_t admission_scale_sample(
    const coffee_shot_start_t *start, uint64_t sequence, uint64_t at_us,
    uint32_t scale_sequence) {
    coffee_shot_event_t event = {};
    event.type = COFFEE_SHOT_EVENT_SCALE;
    event.sequence = sequence;
    event.event_at_us = at_us;
    event.start = *start;
    event.scale.kind = COFFEE_SHOT_SCALE_SAMPLE;
    event.scale.address_type = 1;
    const uint8_t address[6] = {1, 2, 3, 4, 5, 6};
    memcpy(event.scale.address, address, sizeof(address));
    event.scale.generation = 1;
    event.scale.scale_sequence = scale_sequence;
    event.scale.received_us = at_us;
    event.scale.weight_cg = 1234;
    event.scale.filtered_weight_cg = 1200;
    event.scale.reported_flow_cg_s = 12;
    event.scale.scale_timer_ms = static_cast<uint32_t>(at_us / 1000U);
    event.scale.display_unit_code = 1;
    event.scale.battery_percent = 75;
    event.scale.smoothing = 1;
    event.scale.raw_byte_18 = 0x42;
    return event;
}

static coffee_shot_event_t admission_thermal_sample(
    const coffee_shot_start_t *start, uint64_t trace_index, uint64_t at_us,
    uint8_t phase) {
    coffee_shot_event_t event = {};
    event.type = COFFEE_SHOT_EVENT_THERMAL;
    event.sequence = trace_index;
    event.event_at_us = at_us;
    event.start = *start;
    event.thermal.phase = phase;
    event.thermal.sensor_temperature_valid = 1U;
    event.thermal.sensor_temperature_milli_c = 93000;
    event.thermal.display_offset_valid = 1U;
    event.thermal.display_offset_milli_c = 10000;
    return event;
}

struct AdmissionTransactionTrace {
    uint32_t begins;
    uint32_t commits;
    uint32_t rollbacks;
    uint32_t reading_appends;
    uint32_t other_statements;
    uint32_t fail_on_commit;
    uint8_t arm_read_close_sequence;
    uint8_t read_close_sequence_armed;
};

static int trace_admission_transactions(unsigned event, void *context,
                                        void *, void *detail) {
    if (event != SQLITE_TRACE_STMT || context == nullptr || detail == nullptr)
        return 0;
    AdmissionTransactionTrace *trace =
        static_cast<AdmissionTransactionTrace *>(context);
    const char *sql = static_cast<const char *>(detail);
    if (strncmp(sql, "BEGIN", 5) == 0) ++trace->begins;
    else if (strncmp(sql, "ROLLBACK", 8) == 0) ++trace->rollbacks;
    else if (strncmp(sql, "INSERT INTO temp.", 17) == 0) ++trace->reading_appends;
    else if (strncmp(sql, "COMMIT", 6) != 0) ++trace->other_statements;
    if (trace->arm_read_close_sequence && !trace->read_close_sequence_armed &&
        trace->begins != 0 &&
        strstr(sql, "INSERT INTO main.shot_samples") != nullptr) {
        coffee_sqlite_vfs_fail_sequence(COFFEE_SQLITE_VFS_FAIL_READ,
                                        COFFEE_SQLITE_VFS_FAIL_CLOSE);
        trace->read_close_sequence_armed = 1;
    }
    if (strncmp(sql, "COMMIT", 6) == 0) {
        ++trace->commits;
        if (trace->fail_on_commit == trace->commits)
            coffee_sqlite_vfs_fail_next(COFFEE_SQLITE_VFS_FAIL_SYNC);
    }
    return 0;
}

static uint64_t monotonic_microseconds() {
    struct timespec now = {};
    if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) return 0;
    return static_cast<uint64_t>(now.tv_sec) * 1000000ULL +
        static_cast<uint64_t>(now.tv_nsec) / 1000ULL;
}

static int apply_profile_recording(coffee_shot_store_t *store,
                                   const coffee_shot_event_t &start,
                                   uint64_t *last_append_call_us) {
    int rc = coffee_shot_store_apply_event(store, &start);
    if (rc != SQLITE_OK) return rc;
    uint64_t sequence = 2;
    for (uint32_t tick = 1; tick <= 50; ++tick) {
        const uint64_t at_us = start.start.start_monotonic_us +
            static_cast<uint64_t>(tick) * 100000ULL;
        coffee_shot_event_t scale = admission_scale_sample(&start.start,
            sequence++, at_us, tick);
        scale.scale.weight_cg = 1000 + 2 * tick;
        scale.scale.filtered_weight_cg = 900 + 2 * tick;
        scale.scale.reported_flow_cg_s = static_cast<int32_t>(2 * tick) - 60;
        rc = coffee_shot_store_apply_event(store, &scale);
        if (rc != SQLITE_OK) return rc;
        if (tick % 10 != 0) continue;
        const uint32_t cycle = tick / 10;
        coffee_shot_event_t sample = sample_event(&start.start, sequence++,
            static_cast<uint16_t>(cycle - 1),
            start.start.start_monotonic_us +
                static_cast<uint64_t>(cycle - 1) * 1000000ULL,
            at_us, 5, 93.0f, 45.0f);
        if (tick == 50) {
            const uint64_t before_us = monotonic_microseconds();
            rc = coffee_shot_store_apply_event(store, &sample);
            const uint64_t after_us = monotonic_microseconds();
            if (last_append_call_us != nullptr && before_us != 0 &&
                after_us >= before_us)
                *last_append_call_us = after_us - before_us;
            return rc;
        }
        rc = coffee_shot_store_apply_event(store, &sample);
        if (rc != SQLITE_OK) return rc;
    }
    return SQLITE_MISUSE;
}

static int shot_admission_transaction_profile() {
    char directory[] = "/tmp/coffee-shot-admission-profile-XXXXXX";
    CHECK(mkdtemp(directory) != nullptr);
    char path[256] = {};
    snprintf(path, sizeof(path), "%s/db.sqlite3", directory);
    coffee_shot_store_t store = {};
    CHECK(coffee_shot_store_open(&store, path) == SQLITE_OK);
    int synchronous = -1;
    CHECK(read_sql_integer(static_cast<sqlite3 *>(coffee_shot_store_test_db(&store)),
        "PRAGMA synchronous", &synchronous) == SQLITE_OK &&
        synchronous == 1);
    sqlite3_stmt *journal_mode = nullptr;
    CHECK(sqlite3_prepare_v2(static_cast<sqlite3 *>(coffee_shot_store_test_db(&store)),
        "PRAGMA journal_mode", -1, &journal_mode, nullptr) == SQLITE_OK);
    CHECK(sqlite3_step(journal_mode) == SQLITE_ROW &&
        strcmp(reinterpret_cast<const char *>(
            sqlite3_column_text(journal_mode, 0)), "persist") == 0);
    CHECK(sqlite3_finalize(journal_mode) == SQLITE_OK);

    coffee_shot_recipe_input_t recipe = {};
    snprintf(recipe.id, sizeof(recipe.id), "profile-recipe");
    snprintf(recipe.name, sizeof(recipe.name), "Profile recipe");
    snprintf(recipe.coffee_kind, sizeof(recipe.coffee_kind), "espresso");
    snprintf(recipe.coffee_beans, sizeof(recipe.coffee_beans), "Test beans");
    recipe.coffee_weight_g = 18.0f;
    recipe.grind_number = 9;
    recipe.grind_letter = 'E';
    recipe.target_time_s = 28.0f;
    recipe.target_output_g = 36.0f;
    recipe.target_temperature_c = 94.0f;
    recipe.pump_strength_percent = 100;
    coffee_shot_recipe_t saved = {};
    CHECK(coffee_shot_store_recipe_create(&store, &recipe, &saved) == SQLITE_OK);

    AdmissionTransactionTrace trace = {};
    CHECK(sqlite3_trace_v2(static_cast<sqlite3 *>(coffee_shot_store_test_db(&store)),
        SQLITE_TRACE_STMT, trace_admission_transactions, &trace) == SQLITE_OK);
    constexpr uint64_t start_us = 100000000ULL;
    coffee_shot_event_t start = start_event("profile-admission",
        recipe.id, 1, start_us);
    const coffee_shot_event_t pre_context = admission_thermal_sample(
        &start.start, 0U, start_us - 2000000ULL,
        COFFEE_SHOT_THERMAL_PRE_CONTEXT);
    const coffee_shot_event_t loading = admission_thermal_sample(
        &start.start, 1U, start_us - 1000000ULL,
        COFFEE_SHOT_THERMAL_LOADING);
    const coffee_shot_event_t extraction = admission_thermal_sample(
        &start.start, 2U, start_us + 1500000ULL,
        COFFEE_SHOT_THERMAL_EXTRACTION);
    uint64_t last_append_call_us = 0;
    coffee_sqlite_vfs_test_reset_io_stats();
    CHECK(coffee_shot_store_apply_event(&store, &pre_context) == SQLITE_OK);
    CHECK(coffee_shot_store_apply_event(&store, &loading) == SQLITE_OK);
    CHECK(apply_profile_recording(&store, start, &last_append_call_us) ==
        SQLITE_OK);
    CHECK(coffee_shot_store_apply_event(&store, &extraction) == SQLITE_OK);
    CHECK(trace.reading_appends == 58 && trace.other_statements == 0);
    coffee_sqlite_vfs_test_io_stats_t raw_io = {};
    coffee_sqlite_vfs_test_get_io_stats(&raw_io);
    CHECK(raw_io.read_calls == 0 && raw_io.write_calls == 0 &&
        raw_io.sync_calls == 0 &&
        raw_io.directory_sync_calls == 0);
    coffee_shot_record_t record = {};
    int pending_scale = -1, pending_samples = -1, main_shots = -1;
    int pending_thermal = -1, main_thermal = -1, main_scale = -1;
    CHECK(read_sql_integer(static_cast<sqlite3 *>(coffee_shot_store_test_db(&store)),
        "SELECT count(*) FROM temp.coffee_pending_scale_events "
        "WHERE shot_id='profile-admission'", &pending_scale) == SQLITE_OK);
    CHECK(read_sql_integer(static_cast<sqlite3 *>(coffee_shot_store_test_db(&store)),
        "SELECT count(*) FROM temp.coffee_pending_samples "
        "WHERE shot_id='profile-admission'", &pending_samples) == SQLITE_OK);
    CHECK(read_sql_integer(static_cast<sqlite3 *>(coffee_shot_store_test_db(&store)),
        "SELECT count(*) FROM main.shots WHERE id='profile-admission'",
        &main_shots) == SQLITE_OK);
    CHECK(read_sql_integer(static_cast<sqlite3 *>(coffee_shot_store_test_db(&store)),
        "SELECT count(*) FROM main.shot_scale_events "
        "WHERE shot_id='profile-admission'", &main_scale) == SQLITE_OK);
    CHECK(read_sql_integer(static_cast<sqlite3 *>(coffee_shot_store_test_db(&store)),
        "SELECT count(*) FROM temp.coffee_pending_thermal_samples "
        "WHERE shot_id='profile-admission'", &pending_thermal) == SQLITE_OK);
    CHECK(read_sql_integer(static_cast<sqlite3 *>(coffee_shot_store_test_db(&store)),
        "SELECT count(*) FROM main.shot_thermal_samples "
        "WHERE shot_id='profile-admission'", &main_thermal) == SQLITE_OK);
    char legacy_artifact_path[288] = {};
    snprintf(legacy_artifact_path, sizeof(legacy_artifact_path),
             "%s.shot-spool", path);
    struct stat legacy_artifact_info = {};
    CHECK(pending_scale == 50 && pending_samples == 5 &&
        pending_thermal == 3 && main_shots == 0 && main_scale == 0 &&
        main_thermal == 0 &&
        stat(legacy_artifact_path, &legacy_artifact_info) != 0 &&
        errno == ENOENT &&
        trace.begins == 1 && trace.commits == 0 &&
        coffee_shot_store_shot_detail(&store, "profile-admission", &record) ==
            SQLITE_NOTFOUND);
    coffee_shot_event_t terminal = terminal_event(&start.start, 57,
        start_us + COFFEE_SHOT_MINIMUM_DURATION_US, COFFEE_SHOT_COMPLETE);
    const uint64_t finalize_before_us = monotonic_microseconds();
    coffee_sqlite_vfs_test_reset_io_stats();
    const int finalize_rc = coffee_shot_store_apply_event(&store, &terminal);
    const uint64_t finalize_after_us = monotonic_microseconds();
    coffee_sqlite_vfs_test_io_stats_t final_io = {};
    coffee_sqlite_vfs_test_get_io_stats(&final_io);
    const uint64_t finalize_call_us = finalize_after_us >= finalize_before_us ?
        finalize_after_us - finalize_before_us : 0;
    CHECK(finalize_rc == SQLITE_OK);
    CHECK(sqlite3_trace_v2(static_cast<sqlite3 *>(coffee_shot_store_test_db(&store)), 0,
        nullptr, nullptr) == SQLITE_OK);
    fprintf(stderr,
        "PROFILE TEMP-ingest events=59 scale=50 summaries=5 thermal=3 "
        "transactions=%u/%u raw_vfs_read_write_sync=%llu/%llu/%llu "
        "final_vfs_read_write_sync=%llu/%llu/%llu final_write_bytes=%llu "
        "last_insert_call_us=%llu finalize_call_us=%llu host-only\n",
        trace.begins, trace.commits,
        static_cast<unsigned long long>(raw_io.read_calls),
        static_cast<unsigned long long>(raw_io.write_calls),
        static_cast<unsigned long long>(raw_io.sync_calls),
        static_cast<unsigned long long>(final_io.read_calls),
        static_cast<unsigned long long>(final_io.write_calls),
        static_cast<unsigned long long>(final_io.sync_calls),
        static_cast<unsigned long long>(final_io.write_bytes),
        static_cast<unsigned long long>(last_append_call_us),
        static_cast<unsigned long long>(finalize_call_us));
    CHECK(trace.begins == 2 && trace.commits == 2);
    CHECK(final_io.write_calls > 0 && final_io.sync_calls > 0);
    CHECK(read_sql_integer(static_cast<sqlite3 *>(coffee_shot_store_test_db(&store)),
        "SELECT count(*) FROM temp.coffee_pending_scale_events "
        "WHERE shot_id='profile-admission'", &pending_scale) == SQLITE_OK &&
        pending_scale == 0);
    CHECK(read_sql_integer(static_cast<sqlite3 *>(coffee_shot_store_test_db(&store)),
        "SELECT count(*) FROM main.shot_scale_events "
        "WHERE shot_id='profile-admission'", &main_scale) == SQLITE_OK &&
        main_scale == 5);
    CHECK(read_sql_integer(static_cast<sqlite3 *>(coffee_shot_store_test_db(&store)),
        "SELECT count(*) FROM main.shot_thermal_samples "
        "WHERE shot_id='profile-admission'", &main_thermal) == SQLITE_OK &&
        main_thermal == 3);
    CHECK(read_sql_integer(static_cast<sqlite3 *>(coffee_shot_store_test_db(&store)),
        "SELECT count(*) FROM temp.coffee_pending_thermal_samples "
        "WHERE shot_id='profile-admission'", &pending_thermal) == SQLITE_OK &&
        pending_thermal == 0);

    CHECK(coffee_shot_store_shot_detail(&store, "profile-admission",
        &record) == SQLITE_OK && record.status == COFFEE_SHOT_COMPLETE &&
        strcmp(record.recipe.id, recipe.id) == 0 &&
        record.recipe.target_output_g == 36.0f);
    coffee_shot_sample_page_t samples = {};
    CHECK(coffee_shot_store_sample_page(&store, "profile-admission", 0, 16,
        &samples) == SQLITE_OK && samples.count == 5 && samples.eof);
    coffee_shot_scale_page_t scales = {};
    CHECK(coffee_shot_store_scale_event_page(&store, "profile-admission", 0,
        16, &scales) == SQLITE_OK && scales.count == samples.count && scales.eof);
    for (uint16_t i = 0; i < scales.count; ++i) {
        const coffee_shot_scale_event_t &event = scales.events[i].event;
        CHECK(event.scale_sequence == (i + 1) * 10U &&
              event.received_us == samples.samples[i].end_us &&
              event.weight_cg == 1011 + 20 * i &&
              event.filtered_weight_cg == 911 + 20 * i &&
              event.reported_flow_cg_s == -49 + 20 * i);
    }

    AdmissionTransactionTrace failed_trace = {};
    failed_trace.fail_on_commit = 1;
    CHECK(sqlite3_trace_v2(static_cast<sqlite3 *>(coffee_shot_store_test_db(&store)),
        SQLITE_TRACE_STMT, trace_admission_transactions,
        &failed_trace) == SQLITE_OK);
    coffee_shot_event_t failed_start = start_event("profile-failed",
        recipe.id, 1, start_us + 20000000ULL);
    uint64_t failed_last_append_us = 0;
    CHECK(apply_profile_recording(&store, failed_start,
        &failed_last_append_us) == SQLITE_OK);
    CHECK(failed_trace.begins == 1 && failed_trace.commits == 0);
    coffee_shot_event_t failed_terminal = terminal_event(&failed_start.start,
        57, failed_start.start.start_monotonic_us +
            COFFEE_SHOT_MINIMUM_DURATION_US, COFFEE_SHOT_COMPLETE);
    const uint64_t failed_before_us = monotonic_microseconds();
    const int failed_rc = coffee_shot_store_apply_event(&store,
        &failed_terminal);
    const uint64_t failed_after_us = monotonic_microseconds();
    const uint64_t failed_finalize_us = failed_after_us >= failed_before_us ?
        failed_after_us - failed_before_us : 0;
    fprintf(stderr,
        "PROFILE final-commit-failure transactions=%u/%u/%u rc=%d "
        "store_ready=%u append_us=%llu finalize_call_us=%llu host-only\n",
        failed_trace.begins, failed_trace.commits, failed_trace.rollbacks,
        failed_rc,
        store.ready, static_cast<unsigned long long>(failed_last_append_us),
        static_cast<unsigned long long>(failed_finalize_us));
    CHECK((failed_rc & 0xff) == SQLITE_IOERR && !store.ready &&
        failed_trace.begins == 2 && failed_trace.commits == 2 &&
        failed_trace.rollbacks == 1);

    coffee_shot_store_close(&store);
    CHECK(coffee_shot_store_open(&store, path) == SQLITE_OK);
    CHECK(coffee_shot_store_shot_detail(&store, "profile-failed", &record) ==
        SQLITE_NOTFOUND);
    const int preserved_rc = coffee_shot_store_shot_detail(&store,
        "profile-admission", &record);
    fprintf(stderr, "PROFILE preserved-shot rc=%d status=%u\n", preserved_rc,
        record.status);
    CHECK(preserved_rc == SQLITE_OK &&
        record.status == COFFEE_SHOT_COMPLETE);
    CHECK(coffee_shot_store_sample_page(&store, "profile-admission", 0, 16,
        &samples) == SQLITE_OK && samples.count == 5);
    coffee_shot_store_close(&store);
    char journal[272] = {};
    snprintf(journal, sizeof(journal), "%s-journal", path);
    unlink(path);
    unlink(journal);
    rmdir(directory);
    return 0;
}

static coffee_shot_event_t quality_event(
    const coffee_shot_start_t *start, uint64_t sequence, uint64_t at_us,
    uint32_t flags) {
    coffee_shot_event_t event = {};
    event.type = COFFEE_SHOT_EVENT_QUALITY;
    event.sequence = sequence;
    event.event_at_us = at_us;
    event.start = *start;
    event.quality_flags = flags;
    return event;
}

static int shot_admission_contract() {
    char directory[] = "/tmp/coffee-shot-admission-XXXXXX";
    CHECK(mkdtemp(directory) != nullptr);
    char path[256] = {};
    snprintf(path, sizeof(path), "%s/db.sqlite3", directory);
    coffee_shot_store_t store = {};
    CHECK(coffee_shot_store_open(&store, path) == SQLITE_OK);

    AdmissionTransactionTrace trace = {};
    CHECK(sqlite3_trace_v2(static_cast<sqlite3 *>(coffee_shot_store_test_db(&store)),
        SQLITE_TRACE_STMT, trace_admission_transactions, &trace) == SQLITE_OK);
    coffee_shot_record_t detail = {};
    coffee_shot_event_t short_start = start_event(
        "short-machine", "unspecified", 1, 1000000);
    coffee_shot_event_t short_context = admission_thermal_sample(
        &short_start.start, 0U, 500000U, COFFEE_SHOT_THERMAL_PRE_CONTEXT);
    CHECK(coffee_shot_store_apply_event(&store, &short_context) == SQLITE_OK);
    CHECK(coffee_shot_store_apply_event(&store, &short_start) == SQLITE_OK);
    coffee_shot_event_t short_sample = sample_event(&short_start.start, 2, 0,
        1000000, 5800000, 5, 93.0f, 50.0f);
    CHECK(coffee_shot_store_apply_event(&store, &short_sample) == SQLITE_OK);
    coffee_shot_event_t short_terminal = terminal_event(&short_start.start, 3,
        5999999, COFFEE_SHOT_COMPLETE);
    CHECK(coffee_shot_store_apply_event(&store, &short_terminal) == SQLITE_OK);
    coffee_shot_event_t late_tail = admission_scale_sample(
        &short_start.start, 4, 7200000, 1);
    CHECK(coffee_shot_store_apply_event(&store, &late_tail) == SQLITE_OK);
    CHECK(trace.begins == 1 && trace.commits == 1 &&
        coffee_shot_store_shot_detail(&store, "short-machine", &detail) ==
            SQLITE_NOTFOUND);
    int short_rows = -1;
    CHECK(read_sql_integer(static_cast<sqlite3 *>(coffee_shot_store_test_db(&store)),
        "SELECT count(*) FROM temp.coffee_pending_thermal_samples "
        "WHERE shot_id='short-machine'", &short_rows) == SQLITE_OK &&
        short_rows == 0);
    CHECK(read_sql_integer(static_cast<sqlite3 *>(coffee_shot_store_test_db(&store)),
        "SELECT count(*) FROM main.shot_thermal_samples "
        "WHERE shot_id='short-machine'", &short_rows) == SQLITE_OK &&
        short_rows == 0);
    trace = {};

    coffee_shot_event_t cleaning_start = start_event(
        "cleaning-provisional", "unspecified", 1, 10000000);
    coffee_shot_event_t cleaning_context = admission_thermal_sample(
        &cleaning_start.start, 0U, 9000000U,
        COFFEE_SHOT_THERMAL_PRE_CONTEXT);
    CHECK(coffee_shot_store_apply_event(&store, &cleaning_context) == SQLITE_OK);
    CHECK(coffee_shot_store_apply_event(&store, &cleaning_start) == SQLITE_OK);
    coffee_shot_event_t cleaning_sample = sample_event(
        &cleaning_start.start, 2, 0, 10000000, 10100000, 2, 93.0f, 50.0f);
    CHECK(coffee_shot_store_apply_event(&store, &cleaning_sample) == SQLITE_OK);
    coffee_shot_event_t cleaning_discard = {};
    cleaning_discard.type = COFFEE_SHOT_EVENT_DISCARD;
    cleaning_discard.sequence = 3;
    cleaning_discard.event_at_us = 10200000;
    cleaning_discard.start = cleaning_start.start;
    CHECK(coffee_shot_store_apply_event(&store, &cleaning_discard) == SQLITE_OK);
    coffee_shot_sample_page_t cleaning_samples = {};
    int pending_cleaning_rows = -1;
    CHECK(read_sql_integer(static_cast<sqlite3 *>(coffee_shot_store_test_db(&store)),
        "SELECT (SELECT count(*) FROM temp.coffee_pending_samples "
        "WHERE shot_id='cleaning-provisional') + "
        "(SELECT count(*) FROM temp.coffee_pending_scale_events "
        "WHERE shot_id='cleaning-provisional') + "
        "(SELECT count(*) FROM temp.coffee_pending_pressure_events "
        "WHERE shot_id='cleaning-provisional') + "
        "(SELECT count(*) FROM temp.coffee_pending_thermal_samples "
        "WHERE shot_id='cleaning-provisional')", &pending_cleaning_rows) ==
            SQLITE_OK && pending_cleaning_rows == 0);
    CHECK(trace.begins == 1 && trace.commits == 1 &&
        coffee_shot_store_shot_detail(&store, "cleaning-provisional",
            &detail) == SQLITE_NOTFOUND &&
        coffee_shot_store_sample_page(&store, "cleaning-provisional", 0, 8,
            &cleaning_samples) == SQLITE_NOTFOUND);
    coffee_shot_event_t cleaning_late_terminal = terminal_event(
        &cleaning_start.start, 4, 20000000, COFFEE_SHOT_COMPLETE);
    CHECK(coffee_shot_store_apply_event(&store,
        &cleaning_late_terminal) == SQLITE_OK);
    CHECK(coffee_shot_store_shot_detail(&store, "cleaning-provisional",
        &detail) == SQLITE_NOTFOUND);

    trace = {};
    coffee_shot_event_t exact_start = start_event(
        "exact-five", "unspecified", 1, 20000000);
    CHECK(coffee_shot_store_apply_event(&store, &exact_start) == SQLITE_OK);
    coffee_shot_event_t exact_scale = admission_scale_sample(
        &exact_start.start, 2, 22000000, 1);
    CHECK(coffee_shot_store_apply_event(&store, &exact_scale) == SQLITE_OK);
    coffee_shot_event_t exact_sample = sample_event(&exact_start.start, 3, 0,
        20000000, 25000000, 5, 94.0f, 50.0f);
    CHECK(coffee_shot_event_has_minimum_duration(&exact_sample));
    CHECK(coffee_shot_store_apply_event(&store, &exact_sample) == SQLITE_OK);
    CHECK(trace.begins == 1 && trace.commits == 0 &&
        coffee_shot_store_shot_detail(&store, "exact-five", &detail) ==
            SQLITE_NOTFOUND);
    coffee_shot_event_t exact_terminal = terminal_event(&exact_start.start, 4,
        25000000, COFFEE_SHOT_COMPLETE);
    strcpy(exact_terminal.stop_reason, "manual_stop");
    CHECK(coffee_shot_store_apply_event(&store, &exact_terminal) == SQLITE_OK);
    CHECK(trace.begins == 2 && trace.commits == 2 && trace.rollbacks == 0);
    CHECK(coffee_shot_store_shot_detail(&store, "exact-five", &detail) ==
        SQLITE_OK && detail.status == COFFEE_SHOT_COMPLETE && detail.has_end &&
        detail.end_monotonic_us == 25000000 &&
        strcmp(detail.stop_reason, "manual_stop") == 0 &&
        detail.recipe.target_temperature_c == 0.0f);
    coffee_shot_sample_page_t samples = {};
    CHECK(coffee_shot_store_sample_page(&store, "exact-five", 0, 8,
        &samples) == SQLITE_OK && samples.count == 1 &&
        samples.samples[0].temperature_mean_c == 94.0f);
    coffee_shot_scale_page_t scales = {};
    CHECK(coffee_shot_store_scale_event_page(&store, "exact-five", 0, 8,
        &scales) == SQLITE_OK && scales.count == 1 &&
        scales.events[0].event.filtered_weight_cg == 1200);

    trace = {};
    coffee_shot_event_t tail_start = start_event(
        "stable-tail", "unspecified", 1, 30000000);
    CHECK(coffee_shot_store_apply_event(&store, &tail_start) == SQLITE_OK);
    coffee_shot_event_t machine_terminal = terminal_event(&tail_start.start, 2,
        35000000, COFFEE_SHOT_COMPLETE);
    machine_terminal.scale_metrics.has_scale_tail_reason = 1;
    machine_terminal.scale_metrics.scale_tail_reason = COFFEE_SHOT_SCALE_TAIL_OPEN;
    CHECK(coffee_shot_store_apply_event(&store, &machine_terminal) == SQLITE_OK);
    CHECK(trace.begins == 1 && trace.commits == 0 &&
        coffee_shot_store_shot_detail(&store, "stable-tail", &detail) ==
            SQLITE_NOTFOUND);
    coffee_shot_event_t tail_close = {};
    tail_close.type = COFFEE_SHOT_EVENT_SCALE_UPDATE;
    tail_close.sequence = 3;
    tail_close.event_at_us = 36000000;
    tail_close.start = tail_start.start;
    tail_close.scale_metrics.has_scale_tail_reason = 1;
    tail_close.scale_metrics.scale_tail_reason = COFFEE_SHOT_SCALE_TAIL_STABLE;
    tail_close.scale_metrics.has_scale_tail_end = 1;
    tail_close.scale_metrics.scale_tail_end_us = 36000000;
    CHECK(coffee_shot_store_apply_event(&store, &tail_close) == SQLITE_OK);
    CHECK(trace.begins == 2 && trace.commits == 2 &&
        coffee_shot_store_shot_detail(&store, "stable-tail", &detail) ==
            SQLITE_OK && detail.status == COFFEE_SHOT_COMPLETE &&
        detail.has_scale_tail_end &&
        detail.scale_tail_end_us == 36000000);

    trace = {};
    coffee_shot_event_t unfinished_start = start_event(
        "superseded", "unspecified", 1, 40000000);
    CHECK(coffee_shot_store_apply_event(&store, &unfinished_start) == SQLITE_OK);
    coffee_shot_event_t unfinished_sample = sample_event(
        &unfinished_start.start, 2, 0, 40000000, 45000000, 5, 92.0f, 40.0f);
    CHECK(coffee_shot_store_apply_event(&store, &unfinished_sample) == SQLITE_OK);
    coffee_shot_event_t next_start = start_event(
        "after-supersede", "unspecified", 1, 50000000);
    CHECK(coffee_shot_store_apply_event(&store, &next_start) ==
        COFFEE_SHOT_STORE_ADMISSION_DROPPED);
    coffee_shot_event_t ignored_old_terminal = terminal_event(
        &unfinished_start.start, 3, 46000000, COFFEE_SHOT_COMPLETE);
    CHECK(coffee_shot_store_apply_event(&store, &ignored_old_terminal) ==
        SQLITE_OK);
    coffee_shot_event_t next_terminal = terminal_event(&next_start.start, 2,
        55000000, COFFEE_SHOT_COMPLETE);
    CHECK(coffee_shot_store_apply_event(&store, &next_terminal) == SQLITE_OK);
    CHECK(coffee_shot_store_shot_detail(&store, "superseded", &detail) ==
        SQLITE_NOTFOUND);
    CHECK(coffee_shot_store_shot_detail(&store, "after-supersede", &detail) ==
        SQLITE_OK && detail.status == COFFEE_SHOT_COMPLETE);

    trace = {};
    coffee_shot_event_t lost_start = start_event(
        "queue-loss", "unspecified", 1, 60000000);
    CHECK(coffee_shot_store_apply_event(&store, &lost_start) == SQLITE_OK);
    coffee_shot_event_t lost_quality = quality_event(&lost_start.start, 2,
        64000000, COFFEE_SHOT_QUALITY_STORAGE_LOSS);
    CHECK(coffee_shot_store_apply_event(&store, &lost_quality) == SQLITE_OK);
    coffee_shot_loss_t loss = {};
    loss.start = lost_start.start;
    loss.failed_sequence = 2;
    loss.failed_at_us = 64000000;
    loss.quality_flags = COFFEE_SHOT_QUALITY_STORAGE_LOSS;
    loss.generation = 1;
    loss.minimum_duration_observed = 1;
    CHECK(coffee_shot_store_apply_loss(&store, &loss) ==
        COFFEE_SHOT_STORE_ADMISSION_DROPPED);
    coffee_shot_event_t lost_terminal = terminal_event(&lost_start.start, 3,
        65000000, COFFEE_SHOT_COMPLETE);
    CHECK(coffee_shot_store_apply_event(&store, &lost_terminal) == SQLITE_OK);
    CHECK(trace.begins == 1 && trace.commits == 1 && trace.rollbacks == 0 &&
        coffee_shot_store_shot_detail(&store, "queue-loss", &detail) ==
            SQLITE_NOTFOUND);

    coffee_shot_store_close(&store);
    CHECK(coffee_shot_store_open(&store, path) == SQLITE_OK);
    CHECK(coffee_shot_store_shot_detail(&store, "short-machine", &detail) ==
        SQLITE_NOTFOUND);
    CHECK(coffee_shot_store_shot_detail(&store, "superseded", &detail) ==
        SQLITE_NOTFOUND);
    CHECK(coffee_shot_store_shot_detail(&store, "queue-loss", &detail) ==
        SQLITE_NOTFOUND);
    AdmissionTransactionTrace duplicate_trace = {};
    CHECK(sqlite3_trace_v2(static_cast<sqlite3 *>(coffee_shot_store_test_db(&store)),
        SQLITE_TRACE_STMT, trace_admission_transactions,
        &duplicate_trace) == SQLITE_OK);
    coffee_shot_event_t duplicate_start = start_event(
        "exact-five", "unspecified", 1, 30000000);
    CHECK(coffee_shot_store_apply_event(&store, &duplicate_start) == SQLITE_OK);
    coffee_shot_event_t duplicate_terminal = terminal_event(
        &duplicate_start.start, 2, 35000000, COFFEE_SHOT_COMPLETE);
    CHECK(coffee_shot_store_apply_event(&store, &duplicate_terminal) ==
        SQLITE_CONSTRAINT);
    CHECK(duplicate_trace.begins == 1 && duplicate_trace.commits == 1 &&
        duplicate_trace.rollbacks == 0 &&
        coffee_shot_store_shot_detail(&store, "exact-five", &detail) ==
            SQLITE_OK && detail.end_monotonic_us == 25000000);
    CHECK(sqlite3_trace_v2(static_cast<sqlite3 *>(coffee_shot_store_test_db(&store)), 0,
        nullptr, nullptr) == SQLITE_OK);
    coffee_shot_store_close(&store);
    char journal[288] = {};
    snprintf(journal, sizeof(journal), "%s-journal", path);
    unlink(path);
    unlink(journal);
    rmdir(directory);
    return 0;
}

static int shot_store_state_allocation_failure_contract() {
    char directory[] = "/tmp/coffee-shot-allocation-XXXXXX";
    CHECK(mkdtemp(directory) != nullptr);
    char path[256] = {};
    snprintf(path, sizeof(path), "%s/db.sqlite3", directory);
    coffee_shot_store_t store = {};
    s_fail_admission_allocation = true;
    CHECK(coffee_shot_store_open(&store, path) == SQLITE_OK && store.ready &&
        coffee_shot_store_test_db(&store) != nullptr);

    coffee_shot_recipe_t selected = {};
    CHECK(coffee_shot_store_selected_recipe(&store, &selected) == SQLITE_OK &&
        strcmp(selected.id, "unspecified") == 0);
    coffee_shot_recipe_input_t recipe = {};
    snprintf(recipe.id, sizeof(recipe.id), "alloc-recipe");
    snprintf(recipe.name, sizeof(recipe.name), "SQLite survives allocation failure");
    snprintf(recipe.coffee_kind, sizeof(recipe.coffee_kind), "espresso");
    snprintf(recipe.coffee_beans, sizeof(recipe.coffee_beans), "Recovery beans");
    recipe.coffee_weight_g = 18.0f;
    recipe.grind_number = 8;
    recipe.grind_letter = 'D';
    recipe.target_time_s = 28.0f;
    recipe.target_output_g = 40.0f;
    recipe.pump_strength_percent = 100;
    CHECK(coffee_shot_store_recipe_create(&store, &recipe, &selected) ==
        SQLITE_OK && selected.revision == 1);
    recipe.expected_revision = 1;
    snprintf(recipe.name, sizeof(recipe.name), "Second recipe revision");
    CHECK(coffee_shot_store_recipe_revise(&store, &recipe, &selected) ==
        SQLITE_OK && selected.revision == 2);
    CHECK(coffee_shot_store_recipe_select(&store, recipe.id, 2, &selected) ==
        SQLITE_OK && strcmp(selected.name, "Second recipe revision") == 0);

    AdmissionTransactionTrace trace = {};
    CHECK(sqlite3_trace_v2(static_cast<sqlite3 *>(coffee_shot_store_test_db(&store)),
        SQLITE_TRACE_STMT, trace_admission_transactions, &trace) == SQLITE_OK);
    coffee_shot_event_t start = start_event(
        "allocation-dropped", "alloc-recipe", 2, 1000000);
    CHECK(coffee_shot_store_apply_event(&store, &start) ==
        COFFEE_SHOT_STORE_ADMISSION_DROPPED);
    coffee_shot_event_t quality = quality_event(&start.start, 2, 2000000,
        COFFEE_SHOT_QUALITY_TEMPERATURE_MISSING);
    CHECK(coffee_shot_store_apply_event(&store, &quality) ==
        COFFEE_SHOT_STORE_ADMISSION_DROPPED);
    coffee_shot_event_t terminal = terminal_event(&start.start, 3, 6000000,
        COFFEE_SHOT_COMPLETE);
    CHECK(coffee_shot_store_apply_event(&store, &terminal) ==
        COFFEE_SHOT_STORE_ADMISSION_DROPPED);
    coffee_shot_loss_t loss = {};
    loss.start = start.start;
    loss.failed_sequence = 2;
    loss.failed_at_us = 2000000;
    loss.quality_flags = COFFEE_SHOT_QUALITY_STORAGE_LOSS;
    CHECK(coffee_shot_store_apply_loss(&store, &loss) ==
        COFFEE_SHOT_STORE_ADMISSION_DROPPED);
    coffee_shot_record_t record = {};
    coffee_shot_page_t page = {};
    CHECK(trace.begins == 0 && trace.commits == 0 && trace.rollbacks == 0 &&
        store.ready && coffee_shot_store_test_db(&store) != nullptr &&
        coffee_shot_store_shot_detail(&store, "allocation-dropped", &record) ==
            SQLITE_NOTFOUND &&
        coffee_shot_store_shot_page(&store, 0, 8, &page) == SQLITE_OK &&
        page.count == 0 &&
        coffee_shot_store_recipe_select(&store, recipe.id, 2, &selected) ==
            SQLITE_OK);
    CHECK(sqlite3_trace_v2(static_cast<sqlite3 *>(coffee_shot_store_test_db(&store)), 0,
        nullptr, nullptr) == SQLITE_OK);
    coffee_shot_store_close(&store);

    CHECK(coffee_shot_store_open(&store, path) == SQLITE_OK && store.ready &&
        coffee_shot_store_test_db(&store) != nullptr);
    trace = {};
    CHECK(sqlite3_trace_v2(static_cast<sqlite3 *>(coffee_shot_store_test_db(&store)),
        SQLITE_TRACE_STMT, trace_admission_transactions, &trace) == SQLITE_OK);
    coffee_shot_event_t recovered = start_event(
        "allocation-recovered", "alloc-recipe", 2, 10000000);
    CHECK(coffee_shot_store_apply_event(&store, &recovered) == SQLITE_OK);
    coffee_shot_event_t recovered_terminal = terminal_event(
        &recovered.start, 2, 15000000, COFFEE_SHOT_COMPLETE);
    CHECK(coffee_shot_store_apply_event(&store, &recovered_terminal) == SQLITE_OK);
    CHECK(trace.begins == 2 && trace.commits == 2 && trace.rollbacks == 0 &&
        coffee_shot_store_shot_detail(&store, "allocation-recovered", &record) ==
            SQLITE_OK && record.status == COFFEE_SHOT_COMPLETE);
    CHECK(sqlite3_trace_v2(static_cast<sqlite3 *>(coffee_shot_store_test_db(&store)), 0,
        nullptr, nullptr) == SQLITE_OK);
    coffee_shot_store_close(&store);
    char journal[288] = {};
    snprintf(journal, sizeof(journal), "%s-journal", path);
    unlink(path);
    unlink(journal);
    rmdir(directory);
    return 0;
}

static int shot_vfs_first_error_scope_contract() {
    char directory[] = "/tmp/coffee-shot-vfs-scope-XXXXXX";
    CHECK(mkdtemp(directory) != nullptr);
    char path[256] = {};
    char journal[288] = {};
    snprintf(path, sizeof(path), "%s/db.sqlite3", directory);
    snprintf(journal, sizeof(journal), "%s-journal", path);

    coffee_shot_store_t store = {};
    CHECK(coffee_shot_store_open(&store, path) == SQLITE_OK);
    AdmissionTransactionTrace failed_trace = {};
    failed_trace.arm_read_close_sequence = 1;
    CHECK(sqlite3_trace_v2(static_cast<sqlite3 *>(coffee_shot_store_test_db(&store)),
        SQLITE_TRACE_STMT, trace_admission_transactions,
        &failed_trace) == SQLITE_OK);

    coffee_shot_event_t failed_start = start_event(
        "vfs-primary-read", "unspecified", 1, 100000000);
    CHECK(coffee_shot_store_apply_event(&store, &failed_start) == SQLITE_OK);
    coffee_shot_event_t failed_sample = sample_event(&failed_start.start, 2,
        0, 100000000, 105000000, 5, 94.0f, 50.0f);
    CHECK(coffee_shot_store_apply_event(&store, &failed_sample) == SQLITE_OK);
    CHECK(failed_trace.begins == 1 && failed_trace.commits == 0);
    CHECK(sqlite3_db_release_memory(static_cast<sqlite3 *>(coffee_shot_store_test_db(&store))) ==
        SQLITE_OK);

    coffee_shot_event_t failed_terminal = terminal_event(
        &failed_start.start, 3, 105000000, COFFEE_SHOT_COMPLETE);
    const int failed_rc = coffee_shot_store_apply_event(
        &store, &failed_terminal);
    CHECK(failed_rc == SQLITE_IOERR_READ);
    CHECK(failed_trace.read_close_sequence_armed);
    CHECK(failed_trace.begins == 2 && failed_trace.commits == 1 &&
          failed_trace.rollbacks == 0);
    CHECK(coffee_sqlite_vfs_test_failures_consumed() == 2);
    CHECK(!store.ready && coffee_shot_store_test_db(&store) == nullptr);

    char failure_text[48] = {};  // Matches the fixed diagnostics vfs_error field.
    const int failure_text_length = coffee_sqlite_vfs_copy_last_error(
        failure_text, sizeof(failure_text));
    CHECK(failure_text_length > 0 &&
          static_cast<size_t>(failure_text_length) < sizeof(failure_text));
    CHECK(strncmp(failure_text, "injected-read fd", 16) == 0);
    CHECK(strstr(failure_text, "rM off") != nullptr);
    CHECK(strstr(failure_text, " n") != nullptr);
    CHECK(strstr(failure_text, " e5") != nullptr);
    CHECK(strstr(failure_text, "injected-close") == nullptr);

    CHECK(coffee_shot_store_open(&store, path) == SQLITE_OK);
    coffee_shot_record_t record = {};
    CHECK(coffee_shot_store_shot_detail(&store, "vfs-primary-read", &record) ==
        SQLITE_NOTFOUND);

    AdmissionTransactionTrace recovery_trace = {};
    CHECK(sqlite3_trace_v2(static_cast<sqlite3 *>(coffee_shot_store_test_db(&store)),
        SQLITE_TRACE_STMT, trace_admission_transactions,
        &recovery_trace) == SQLITE_OK);
    coffee_shot_event_t recovered_start = start_event(
        "vfs-scope-recovered", "unspecified", 1, 200000000);
    CHECK(coffee_shot_store_apply_event(&store, &recovered_start) == SQLITE_OK);
    coffee_shot_event_t recovered_sample = sample_event(&recovered_start.start,
        2, 0, 200000000, 205000000, 5, 94.0f, 50.0f);
    CHECK(coffee_shot_store_apply_event(&store, &recovered_sample) == SQLITE_OK);
    CHECK(sqlite3_db_release_memory(static_cast<sqlite3 *>(coffee_shot_store_test_db(&store))) ==
        SQLITE_OK);
    coffee_shot_event_t recovered_terminal = terminal_event(
        &recovered_start.start, 3, 205000000, COFFEE_SHOT_COMPLETE);
    CHECK(coffee_shot_store_apply_event(&store, &recovered_terminal) ==
        SQLITE_OK);
    CHECK(recovery_trace.begins == 2 && recovery_trace.commits == 2 &&
          recovery_trace.rollbacks == 0);
    CHECK(coffee_sqlite_vfs_copy_last_error(
        failure_text, sizeof(failure_text)) == 0);
    CHECK(coffee_shot_store_shot_detail(&store, "vfs-scope-recovered", &record) ==
        SQLITE_OK && record.status == COFFEE_SHOT_COMPLETE);

    CHECK(sqlite3_db_release_memory(static_cast<sqlite3 *>(coffee_shot_store_test_db(&store))) ==
        SQLITE_OK);
    coffee_sqlite_vfs_fail_next(COFFEE_SQLITE_VFS_FAIL_READ);
    const int unrelated_read_rc = sqlite3_exec(
        static_cast<sqlite3 *>(coffee_shot_store_test_db(&store)),
        "SELECT * FROM shot_samples", nullptr, nullptr, nullptr);
    CHECK(unrelated_read_rc == SQLITE_IOERR_READ);
    CHECK(coffee_sqlite_vfs_test_failures_consumed() == 1);
    CHECK(coffee_sqlite_vfs_copy_last_error(
        failure_text, sizeof(failure_text)) > 0);
    CHECK(strncmp(failure_text, "injected-read fd", 16) == 0);

    CHECK(sqlite3_trace_v2(static_cast<sqlite3 *>(coffee_shot_store_test_db(&store)), 0,
        nullptr, nullptr) == SQLITE_OK);
    coffee_shot_store_close(&store);
    unlink(path);
    unlink(journal);
    rmdir(directory);
    puts("PASS VFS primary error scope and cleanup fault");
    return 0;
}

static int pressure_sequence_flags_contract() {
    char directory[] = "/tmp/coffee-pressure-flags-XXXXXX";
    CHECK(mkdtemp(directory) != nullptr);
    char path[256] = {};
    snprintf(path, sizeof(path), "%s/db.sqlite3", directory);
    coffee_shot_store_t store = {};
    CHECK(coffee_shot_store_open(&store, path) == SQLITE_OK);
    // Cover both TEMP ingestion and a row arriving after finalization. Missing
    // event sequences add ingress loss without mutating the caller's event.
    for (unsigned phase = 0; phase < 2; ++phase) {
        const bool late = phase != 0;
        const char *id = late ? "pressure-gap-late" : "pressure-gap-staged";
        coffee_shot_event_t start = start_event(id, "unspecified", 1, 1000000);
        CHECK(coffee_shot_store_apply_event(&store, &start) == SQLITE_OK);
        coffee_shot_event_t sample = sample_event(&start.start, 2, 0,
            1000000, 5800000, 5, 93.0f, 50.0f);
        CHECK(coffee_shot_store_apply_event(&store, &sample) == SQLITE_OK);
        coffee_shot_event_t stop = terminal_event(&start.start,
            late ? 3 : 5, 6000000, COFFEE_SHOT_COMPLETE);
        if (late)
            CHECK(coffee_shot_store_apply_event(&store, &stop) == SQLITE_OK);
        coffee_shot_event_t pressure = {};
        pressure.start = start.start;
        pressure.type = COFFEE_SHOT_EVENT_PRESSURE;
        pressure.sequence = late ? 5 : 4;
        pressure.event_at_us = 1700000;
        pressure.pressure.received_us = pressure.event_at_us;
        pressure.pressure.kind = COFFEE_PRESSURE_EVENT_SAMPLE;
        pressure.pressure.sequence = 1;
        pressure.pressure.generation = 1;
        pressure.pressure.has_sample = 1;
        pressure.pressure.pressure_valid = 1;
        pressure.pressure.has_filtered_pressure = 1;
        pressure.pressure.calibration_version = 1;
        pressure.pressure.quality_flags = COFFEE_PRESSURE_QUALITY_I2C_ERROR;
        CHECK(coffee_shot_store_apply_event(&store, &pressure) == SQLITE_OK);
        CHECK(pressure.pressure.quality_flags == COFFEE_PRESSURE_QUALITY_I2C_ERROR);
        if (!late)
            CHECK(coffee_shot_store_apply_event(&store, &stop) == SQLITE_OK);
        coffee_shot_pressure_page_t page = {};
        CHECK(coffee_shot_store_pressure_event_page(&store, id, 0, 16,
            &page) == SQLITE_OK && page.count == 1 && page.eof &&
            page.events[0].event_sequence == pressure.sequence &&
            page.events[0].event.quality_flags ==
                (COFFEE_PRESSURE_QUALITY_I2C_ERROR |
                 COFFEE_PRESSURE_QUALITY_INGRESS_LOSS));
    }
    coffee_shot_store_close(&store);
    char journal[288] = {};
    snprintf(journal, sizeof(journal), "%s-journal", path);
    unlink(path);
    unlink(journal);
    rmdir(directory);
    return 0;
}

static int complete_statistics_test_shot(
    coffee_shot_store_t *store, const char *id, const char *recipe_id,
    uint32_t revision, uint64_t monotonic_start, int64_t utc_start,
    uint8_t status = COFFEE_SHOT_COMPLETE) {
    coffee_shot_event_t start = start_event(
        id, recipe_id, revision, monotonic_start);
    start.start.start_utc_us = utc_start;
    CHECK(coffee_shot_store_apply_event(store, &start) == SQLITE_OK);
    const coffee_shot_event_t terminal = terminal_event(&start.start, 2,
        monotonic_start + 6000000U, status);
    CHECK(coffee_shot_store_apply_event(store, &terminal) == SQLITE_OK);
    return 0;
}

struct StatisticsSqlTrace {
    char statement[2048];
    char same_time_statement[2048];
    uint32_t vm_steps;
    uint32_t profile_calls;
};

static int capture_statistics_query(unsigned event, void *context,
                                    void *statement, void *) {
    if (statement == nullptr) return 0;
    const char *sql = sqlite3_sql(static_cast<sqlite3_stmt *>(statement));
    if (sql == nullptr ||
        strstr(sql, "SELECT s.id,s.start_utc_us,s.recipe_id") == nullptr)
        return 0;
    StatisticsSqlTrace *trace = static_cast<StatisticsSqlTrace *>(context);
    if (event == SQLITE_TRACE_STMT) {
        snprintf(trace->statement, sizeof(trace->statement), "%s", sql);
        if (strstr(sql, "s.id<?") != nullptr)
            snprintf(trace->same_time_statement,
                     sizeof(trace->same_time_statement), "%s", sql);
    } else if (event == SQLITE_TRACE_PROFILE) {
        trace->vm_steps += static_cast<uint32_t>(sqlite3_stmt_status(
            static_cast<sqlite3_stmt *>(statement),
            SQLITE_STMTSTATUS_VM_STEP, 0));
        ++trace->profile_calls;
    }
    return 0;
}

static int shot_statistics_page_contract(const char *path) {
    coffee_shot_store_t store = {};
    CHECK(coffee_shot_store_open(&store, path) == SQLITE_OK);
    CHECK(sizeof(coffee_shot_statistics_page_t) <= 2048);

    coffee_shot_recipe_input_t recipe = {};
    strcpy(recipe.id, "stats-recipe");
    strcpy(recipe.name, "Saved recipe name");
    strcpy(recipe.coffee_kind, "espresso");
    strcpy(recipe.coffee_beans, "House blend");
    recipe.coffee_weight_g = 18.0f;
    recipe.grind_number = 9;
    recipe.grind_letter = 'E';
    recipe.target_time_s = 28.0f;
    recipe.target_output_g = 36.0f;
    recipe.pump_strength_percent = 100;
    recipe.preinfusion_start_percent = 30;
    recipe.preinfusion_target_pressure_mbar = 3000;
    recipe.bloom_duration_s = 5.0f;
    recipe.pressurized_bloom_duration_s = 2.5f;
    coffee_shot_recipe_t saved = {};
    CHECK(coffee_shot_store_recipe_create(&store, &recipe, &saved) == SQLITE_OK);
    CHECK(saved.pressurized_bloom_duration_s == 2.5f);

    coffee_shot_event_t first = start_event(
        "stats-first", recipe.id, 1, 1000000U);
    first.start.start_utc_us = 3000;
    CHECK(coffee_shot_store_apply_event(&store, &first) == SQLITE_OK);
    recipe.expected_revision = 1;
    strcpy(recipe.name, "Revised recipe name");
    recipe.coffee_weight_g = 20.0f;
    recipe.pressurized_bloom_duration_s = 1.5f;
    CHECK(coffee_shot_store_recipe_revise(&store, &recipe, &saved) == SQLITE_OK &&
          saved.revision == 2 && saved.pressurized_bloom_duration_s == 1.5f);
    const coffee_shot_event_t first_terminal = terminal_event(&first.start, 2,
        7000000U, COFFEE_SHOT_COMPLETE);
    CHECK(coffee_shot_store_apply_event(&store, &first_terminal) == SQLITE_OK);
    coffee_shot_record_t first_record = {};
    CHECK(coffee_shot_store_shot_detail(&store, "stats-first",
        &first_record) == SQLITE_OK &&
        first_record.recipe.pressurized_bloom_duration_s == 2.5f);

    coffee_profile_write_t draft_profile = {};
    draft_profile.kind = COFFEE_RECIPE_DRAFT;
    draft_profile.text = "{}";
    draft_profile.text_length = 2;
    recipe = {};
    strcpy(recipe.id, "stats-draft");
    strcpy(recipe.name, "Zero dose");
    recipe.preinfusion_start_percent = 30;
    recipe.preinfusion_target_pressure_mbar = 3000;
    recipe.bloom_duration_s = 5.0f;
    recipe.profile = &draft_profile;
    CHECK(coffee_shot_store_recipe_create(&store, &recipe, &saved) == SQLITE_OK);

    CHECK(complete_statistics_test_shot(&store, "stats-draft", "stats-draft",
        1, 20000000U, 2500) == 0);
    CHECK(complete_statistics_test_shot(&store, "stats-tie-a", "stats-recipe",
        2, 30000000U, 2000) == 0);
    CHECK(complete_statistics_test_shot(&store, "stats-tie-b", "stats-recipe",
        2, 40000000U, 2000) == 0);
    CHECK(complete_statistics_test_shot(&store, "stats-null-dose", "unspecified",
        1, 50000000U, 1800) == 0);
    CHECK(complete_statistics_test_shot(&store, "stats-lower", "stats-recipe",
        1, 60000000U, 1000) == 0);
    CHECK(complete_statistics_test_shot(&store, "stats-upper", "stats-recipe",
        1, 70000000U, 4000) == 0);
    CHECK(complete_statistics_test_shot(&store, "stats-old", "stats-recipe",
        1, 80000000U, 999) == 0);
    CHECK(complete_statistics_test_shot(&store, "stats-undated", "stats-recipe",
        1, 90000000U, 0) == 0);
    CHECK(complete_statistics_test_shot(&store, "stats-interrupted", "stats-recipe",
        1, 100000000U, 2700, COFFEE_SHOT_INTERRUPTED) == 0);

    // A durable shot that ended normally counts even if an event was missing.
    coffee_shot_event_t gapped = start_event(
        "stats-gap", "stats-recipe", 2, 120000000U);
    gapped.start.start_utc_us = 4200;
    CHECK(coffee_shot_store_apply_event(&store, &gapped) == SQLITE_OK);
    auto gapped_close = terminal_event(&gapped.start, 3, 155000000U,
                                       COFFEE_SHOT_COMPLETE);
    gapped_close.scale_metrics.has_final_yield = 1;
    gapped_close.scale_metrics.final_yield_cg = 3950;
    CHECK(coffee_shot_store_apply_event(&store, &gapped_close) == SQLITE_OK);
    coffee_shot_record_t gapped_record = {};
    CHECK(coffee_shot_store_shot_detail(&store, "stats-gap", &gapped_record) == SQLITE_OK);
    CHECK(gapped_record.status == COFFEE_SHOT_INCOMPLETE && gapped_record.has_end &&
          (gapped_record.quality_flags & COFFEE_SHOT_QUALITY_SEQUENCE_GAP) != 0);
    CHECK(complete_statistics_test_shot(&store, "stats-ended", "stats-recipe",
        2, 160000000U, 4200, COFFEE_SHOT_INCOMPLETE) == 0);
    coffee_shot_event_t interrupted = start_event(
        "stats-stopped", "stats-recipe", 2, 170000000U);
    interrupted.start.start_utc_us = 4250;
    CHECK(coffee_shot_store_apply_event(&store, &interrupted) == SQLITE_OK);
    const auto observed = sample_event(&interrupted.start, 2, 0, 175000000U,
                                       176000000U, 5, 93.0f, 40.0f);
    CHECK(coffee_shot_store_apply_event(&store, &observed) == SQLITE_OK);
    const auto interrupted_close = terminal_event(&interrupted.start, 3, 177000000U,
                                                  COFFEE_SHOT_INTERRUPTED);
    CHECK(coffee_shot_store_apply_event(&store, &interrupted_close) == SQLITE_OK);
    CHECK(coffee_shot_store_shot_detail(&store, "stats-stopped", &gapped_record) == SQLITE_OK);
    CHECK(gapped_record.status == COFFEE_SHOT_INTERRUPTED && gapped_record.has_end);

    CHECK(coffee_shot_store_recipe_archive(&store, "stats-recipe", 2) == SQLITE_OK);
    CHECK(sqlite3_exec(static_cast<sqlite3 *>(coffee_shot_store_test_db(&store)),
        "UPDATE shots SET final_yield_cg=0 WHERE id='stats-first'",
        nullptr, nullptr, nullptr) == SQLITE_OK);

    sqlite3 *connection = static_cast<sqlite3 *>(coffee_shot_store_test_db(&store));
    CHECK(sqlite3_exec(connection, "BEGIN", nullptr, nullptr, nullptr) == SQLITE_OK);
    sqlite3_stmt *bulk = nullptr;
    CHECK(sqlite3_prepare_v2(connection,
        "INSERT INTO shots(id,recipe_id,recipe_revision,runtime_id,"
        "firmware_revision,profile_revision,start_monotonic_us,start_utc_us,"
        "end_monotonic_us,status,metric_definition_revision) "
        "VALUES(?,'unspecified',1,'runtime-a','firmware-a','profile-a',?,?,"
        "?,2,1)", -1, &bulk, nullptr) == SQLITE_OK);
    for (uint32_t i = 0; i < 10000; ++i) {
        char id[40] = {};
        snprintf(id, sizeof(id), "stats-index-%04u", i);
        const int64_t monotonic = static_cast<int64_t>(i) * 10000000;
        sqlite3_bind_text(bulk, 1, id, -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(bulk, 2, monotonic);
        sqlite3_bind_int64(bulk, 3, 5000000000000000LL + i);
        sqlite3_bind_int64(bulk, 4, monotonic + 6000000);
        CHECK(sqlite3_step(bulk) == SQLITE_DONE);
        CHECK(sqlite3_reset(bulk) == SQLITE_OK);
        CHECK(sqlite3_clear_bindings(bulk) == SQLITE_OK);
    }
    sqlite3_finalize(bulk);
    CHECK(sqlite3_exec(connection, "COMMIT; ANALYZE", nullptr, nullptr,
                       nullptr) == SQLITE_OK);
    coffee_shot_event_t in_flight = start_event(
        "stats-in-flight", "stats-recipe", 1, 110000000U);
    in_flight.start.start_utc_us = 2400;
    CHECK(coffee_shot_store_apply_event(&store, &in_flight) == SQLITE_OK);

    StatisticsSqlTrace sql_trace = {};
    CHECK(sqlite3_trace_v2(connection,
        SQLITE_TRACE_STMT | SQLITE_TRACE_PROFILE,
        capture_statistics_query, &sql_trace) == SQLITE_OK);
    coffee_shot_statistics_page_t first_page = {};
    CHECK(coffee_shot_store_shot_statistics_page(&store, 1000, 4000,
        false, 0, false, 0, nullptr, 2, &first_page) == SQLITE_OK);
    CHECK(sqlite3_trace_v2(connection, 0, nullptr, nullptr) == SQLITE_OK);
    CHECK(sql_trace.vm_steps > 0 && sql_trace.profile_calls == 1);
    CHECK(first_page.count == 2 && first_page.has_more &&
          first_page.snapshot_rowid > 0);
    CHECK(strcmp(first_page.shots[0].id, "stats-first") == 0 &&
          first_page.shots[0].start_utc_us == 3000 &&
          first_page.shots[0].recipe_revision == 1 &&
          strcmp(first_page.shots[0].recipe_name, "Saved recipe name") == 0 &&
          first_page.shots[0].has_dry_dose &&
          first_page.shots[0].dry_dose_g == 18.0f &&
          first_page.shots[0].has_final_yield &&
          first_page.shots[0].final_yield_cg == 0);
    CHECK(strcmp(first_page.shots[1].id, "stats-draft") == 0 &&
          !first_page.shots[1].has_dry_dose &&
          !first_page.shots[1].has_final_yield);
    char first_json[2048] = {};
    CHECK(coffee_shot_json_shot_statistics_page(&first_page, first_json,
        sizeof(first_json)) != 0);
    CHECK(strstr(first_json, "\"dry_dose_g\":18") != nullptr &&
          strstr(first_json, "\"final_yield_cg\":0") != nullptr &&
          strstr(first_json, "\"next_cursor\":{\"start_utc_us\":2500,"
                             "\"id\":\"stats-draft\"}") != nullptr);

    CHECK(sql_trace.statement[0] != '\0');
    char explain_sql[2300] = {};
    snprintf(explain_sql, sizeof(explain_sql), "EXPLAIN QUERY PLAN %s",
             sql_trace.statement);
    sqlite3_stmt *plan = nullptr;
    CHECK(sqlite3_prepare_v2(connection, explain_sql, -1, &plan, nullptr) == SQLITE_OK);
    bool uses_utc_index = false;
    while (sqlite3_step(plan) == SQLITE_ROW) {
        const unsigned char *detail = sqlite3_column_text(plan, 3);
        if (detail != nullptr && strstr(reinterpret_cast<const char *>(detail),
                                        "shots_by_utc_id") != nullptr)
            uses_utc_index = true;
    }
    sqlite3_finalize(plan);
    CHECK(uses_utc_index);

    StatisticsSqlTrace index_first_trace = {};
    CHECK(sqlite3_trace_v2(connection,
        SQLITE_TRACE_STMT | SQLITE_TRACE_PROFILE,
        capture_statistics_query, &index_first_trace) == SQLITE_OK);
    coffee_shot_statistics_page_t index_first_page = {};
    CHECK(coffee_shot_store_shot_statistics_page(&store,
        5000000000000000LL, 5000000000010000LL,
        false, 0, false, 0, nullptr, 8, &index_first_page) == SQLITE_OK);
    CHECK(sqlite3_trace_v2(connection, 0, nullptr, nullptr) == SQLITE_OK);
    CHECK(index_first_page.count == 8 && index_first_page.has_more &&
          index_first_trace.vm_steps > 0 &&
          index_first_trace.profile_calls == 1);

    StatisticsSqlTrace deep_trace = {};
    CHECK(sqlite3_trace_v2(connection,
        SQLITE_TRACE_STMT | SQLITE_TRACE_PROFILE,
        capture_statistics_query, &deep_trace) == SQLITE_OK);
    coffee_shot_statistics_page_t deep_page = {};
    CHECK(coffee_shot_store_shot_statistics_page(&store,
        5000000000000000LL, 5000000000010000LL,
        true, index_first_page.snapshot_rowid, true,
        5000000000000010LL, "stats-index-0010", 8,
        &deep_page) == SQLITE_OK);
    CHECK(sqlite3_trace_v2(connection, 0, nullptr, nullptr) == SQLITE_OK);
    CHECK(deep_page.count == 8 && deep_page.has_more &&
          strcmp(deep_page.shots[0].id, "stats-index-0009") == 0 &&
          deep_trace.vm_steps > 0 && deep_trace.profile_calls == 2);
    char deep_explain_sql[2300] = {};
    snprintf(deep_explain_sql, sizeof(deep_explain_sql),
             "EXPLAIN QUERY PLAN %s", deep_trace.statement);
    sqlite3_stmt *deep_plan = nullptr;
    CHECK(sqlite3_prepare_v2(connection, deep_explain_sql, -1,
        &deep_plan, nullptr) == SQLITE_OK);
    bool deep_uses_utc_index = false;
    while (sqlite3_step(deep_plan) == SQLITE_ROW) {
        const unsigned char *detail = sqlite3_column_text(deep_plan, 3);
        if (detail != nullptr) {
            printf("STATISTICS_DEEP_PLAN:%s\n",
                   reinterpret_cast<const char *>(detail));
            if (strstr(reinterpret_cast<const char *>(detail),
                       "shots_by_utc_id") != nullptr)
                deep_uses_utc_index = true;
        }
    }
    sqlite3_finalize(deep_plan);
    CHECK(deep_uses_utc_index);
    printf("STATISTICS_VM_STEPS:%u %u\n",
           index_first_trace.vm_steps, deep_trace.vm_steps);
    CHECK(deep_trace.vm_steps <= index_first_trace.vm_steps * 2U + 100U);

    StatisticsSqlTrace tie_trace = {};
    CHECK(sqlite3_trace_v2(connection,
        SQLITE_TRACE_STMT | SQLITE_TRACE_PROFILE,
        capture_statistics_query, &tie_trace) == SQLITE_OK);
    coffee_shot_statistics_page_t tie_cursor_page = {};
    CHECK(coffee_shot_store_shot_statistics_page(&store, 1000, 4000,
        true, first_page.snapshot_rowid, true, 2000, "stats-tie-b", 2,
        &tie_cursor_page) == SQLITE_OK);
    CHECK(sqlite3_trace_v2(connection, 0, nullptr, nullptr) == SQLITE_OK);
    CHECK(tie_cursor_page.count == 2 && tie_cursor_page.has_more &&
          strcmp(tie_cursor_page.shots[0].id, "stats-tie-a") == 0 &&
          strcmp(tie_cursor_page.shots[1].id, "stats-null-dose") == 0 &&
          tie_trace.same_time_statement[0] != '\0');
    char tie_explain_sql[2300] = {};
    snprintf(tie_explain_sql, sizeof(tie_explain_sql),
             "EXPLAIN QUERY PLAN %s", tie_trace.same_time_statement);
    sqlite3_stmt *tie_plan = nullptr;
    CHECK(sqlite3_prepare_v2(connection, tie_explain_sql, -1,
        &tie_plan, nullptr) == SQLITE_OK);
    bool tie_uses_id_seek = false;
    while (sqlite3_step(tie_plan) == SQLITE_ROW) {
        const unsigned char *detail = sqlite3_column_text(tie_plan, 3);
        if (detail != nullptr && strstr(
                reinterpret_cast<const char *>(detail),
                "shots_by_utc_id") != nullptr &&
            strstr(reinterpret_cast<const char *>(detail), "id<?") != nullptr)
            tie_uses_id_seek = true;
    }
    sqlite3_finalize(tie_plan);
    CHECK(tie_uses_id_seek);

    const coffee_shot_event_t in_flight_terminal = terminal_event(
        &in_flight.start, 2, 116000000U, COFFEE_SHOT_COMPLETE);
    CHECK(coffee_shot_store_apply_event(&store, &in_flight_terminal) == SQLITE_OK);
    coffee_shot_statistics_page_t second_page = {};
    CHECK(coffee_shot_store_shot_statistics_page(&store, 1000, 4000,
        true, first_page.snapshot_rowid, true,
        first_page.shots[1].start_utc_us, first_page.shots[1].id,
        2, &second_page) == SQLITE_OK);
    CHECK(second_page.count == 2 && second_page.has_more &&
          second_page.snapshot_rowid == first_page.snapshot_rowid &&
          strcmp(second_page.shots[0].id, "stats-tie-b") == 0 &&
          strcmp(second_page.shots[1].id, "stats-tie-a") == 0 &&
          second_page.shots[0].recipe_revision == 2 &&
          strcmp(second_page.shots[0].recipe_name, "Revised recipe name") == 0 &&
          second_page.shots[0].has_dry_dose &&
          second_page.shots[0].dry_dose_g == 20.0f);

    coffee_shot_statistics_page_t third_page = {};
    CHECK(coffee_shot_store_shot_statistics_page(&store, 1000, 4000,
        true, first_page.snapshot_rowid, true,
        second_page.shots[1].start_utc_us, second_page.shots[1].id,
        2, &third_page) == SQLITE_OK);
    CHECK(third_page.count == 2 && !third_page.has_more &&
          strcmp(third_page.shots[0].id, "stats-null-dose") == 0 &&
          !third_page.shots[0].has_dry_dose &&
          !third_page.shots[0].has_final_yield &&
          strcmp(third_page.shots[1].id, "stats-lower") == 0 &&
          third_page.shots[1].start_utc_us == 1000);
    char third_json[2048] = {};
    CHECK(coffee_shot_json_shot_statistics_page(&third_page, third_json,
        sizeof(third_json)) != 0 &&
        strstr(third_json, "\"dry_dose_g\":null") != nullptr &&
        strstr(third_json, "\"final_yield_cg\":null") != nullptr &&
        strstr(third_json, "\"next_cursor\":null") != nullptr);

    coffee_shot_statistics_page_t upper_boundary = {};
    CHECK(coffee_shot_store_shot_statistics_page(&store, 4000, 4001,
        false, 0, false, 0, nullptr, 2, &upper_boundary) == SQLITE_OK &&
        upper_boundary.count == 1 &&
        strcmp(upper_boundary.shots[0].id, "stats-upper") == 0);
    coffee_shot_statistics_page_t finished = {};
    CHECK(coffee_shot_store_shot_statistics_page(&store, 4001, 4300,
        false, 0, false, 0, nullptr, 1, &finished) == SQLITE_OK);
    CHECK(finished.count == 1 && finished.has_more &&
          strcmp(finished.shots[0].id, "stats-gap") == 0 &&
          finished.shots[0].dry_dose_g == 20.0f &&
          finished.shots[0].has_final_yield && finished.shots[0].final_yield_cg == 3950);
    coffee_shot_statistics_page_t finished_next = {};
    CHECK(coffee_shot_store_shot_statistics_page(&store, 4001, 4300,
        true, finished.snapshot_rowid, true, 4200, "stats-gap",
        1, &finished_next) == SQLITE_OK);
    CHECK(finished_next.count == 1 && !finished_next.has_more &&
          strcmp(finished_next.shots[0].id, "stats-ended") == 0 &&
          finished_next.shots[0].dry_dose_g == 20.0f &&
          !finished_next.shots[0].has_final_yield);
    coffee_shot_statistics_page_t invalid = {};
    CHECK(coffee_shot_store_shot_statistics_page(&store, 4000, 4000,
        false, 0, false, 0, nullptr, 2, &invalid) == SQLITE_RANGE);
    CHECK(coffee_shot_store_shot_statistics_page(&store, 1000, 4000,
        true, first_page.snapshot_rowid, true, 2000, nullptr, 2,
        &invalid) == SQLITE_RANGE);

    sqlite3_stmt *count_statement = nullptr;
    CHECK(sqlite3_prepare_v2(connection, "SELECT count(*) FROM shots", -1,
        &count_statement, nullptr) == SQLITE_OK &&
        sqlite3_step(count_statement) == SQLITE_ROW);
    const int64_t rows_before_migration =
        sqlite3_column_int64(count_statement, 0);
    sqlite3_finalize(count_statement);
    CHECK(sqlite3_exec(connection,
        "DROP TABLE shot_reviews; DROP INDEX shots_by_utc_id;"
        "ALTER TABLE shots DROP COLUMN stop_reason;"
        "ALTER TABLE recipe_revisions DROP COLUMN pressurized_bloom_duration_s;"
        "PRAGMA user_version=19;",
        nullptr, nullptr, nullptr) == SQLITE_OK);
    coffee_shot_store_close(&store);

    const int migration_rc = coffee_shot_store_open(&store, path);
    if (migration_rc != SQLITE_OK)
        fprintf(stderr, "statistics v19 migration returned %d: %s\n",
                migration_rc, store.error);
    CHECK(migration_rc == SQLITE_OK);
    connection = static_cast<sqlite3 *>(coffee_shot_store_test_db(&store));
    CHECK(sqlite3_prepare_v2(connection, "PRAGMA user_version", -1,
        &count_statement, nullptr) == SQLITE_OK &&
        sqlite3_step(count_statement) == SQLITE_ROW &&
        sqlite3_column_int(count_statement, 0) == 24);
    sqlite3_finalize(count_statement);
    CHECK(sqlite3_prepare_v2(connection, "SELECT count(*) FROM shots", -1,
        &count_statement, nullptr) == SQLITE_OK &&
        sqlite3_step(count_statement) == SQLITE_ROW &&
        sqlite3_column_int64(count_statement, 0) == rows_before_migration);
    sqlite3_finalize(count_statement);
    coffee_shot_review_t read = {}, edit = {};
    CHECK(coffee_shot_store_review(&store, "stats-upper", nullptr, &edit) == SQLITE_OK);
    CHECK(edit.revision == 0 && edit.scores[0] == -1 && edit.notes[0] == 0);
    edit.scores[0] = 9;
    edit.scores[1] = 0;
    edit.scores[3] = 10;
    strcpy(edit.notes, "Peach\n\"crème\"");
    CHECK(coffee_shot_store_review(&store, "stats-upper", &edit, &read) == SQLITE_OK);
    CHECK(coffee_shot_store_review(&store, "stats-upper", &edit, &read) == SQLITE_CONSTRAINT);
    CHECK(coffee_shot_store_review(&store, "unknown-shot", &edit, &read) == SQLITE_NOTFOUND);
    // Reopen an installed v21 database containing a real scored review.
    CHECK(sqlite3_exec(connection, "ALTER TABLE shot_reviews DROP COLUMN modifier;"
        "ALTER TABLE shots DROP COLUMN stop_reason;"
        "ALTER TABLE recipe_revisions DROP COLUMN pressurized_bloom_duration_s;"
        "PRAGMA user_version=21;", nullptr, nullptr, nullptr) == SQLITE_OK);
    coffee_shot_store_close(&store);
    CHECK(coffee_shot_store_open(&store, path) == SQLITE_OK);
    CHECK(coffee_shot_store_review(&store, "stats-upper", nullptr, &read) == SQLITE_OK);
    char review_json[512];
    CHECK(coffee_shot_json_review(&read, review_json, sizeof(review_json)) > 0);
    CHECK(strcmp(review_json, "{\"revision\":1,\"overall\":4.5,\"sweetness\":0,"
        "\"smoothness\":null,\"acidity\":5,\"notes\":\"Peach\\u000a\\\"crème\\\"\",\"modifier\":null}") == 0);
    read.scores[0] = 0;
    read.notes[0] = 0;
    strcpy(read.modifier, "cappuccino");
    CHECK(coffee_shot_store_review(&store, "stats-upper", &read, &edit) == SQLITE_OK);
    CHECK(edit.revision == 2 && edit.scores[0] == 0 && !edit.notes[0]);
    edit.preserve_modifier = true;
    edit.modifier[0] = 0;
    CHECK(coffee_shot_store_review(&store, "stats-upper", &edit, &read) == SQLITE_OK);
    CHECK(read.revision == 3 && strcmp(read.modifier, "cappuccino") == 0);
    strcpy(read.modifier, "milk");
    CHECK(coffee_shot_store_review(&store, "stats-upper", &read, &edit) == SQLITE_OK);
    CHECK(coffee_shot_store_review(&store, "stats-upper", nullptr, &read) == SQLITE_OK);
    CHECK(strcmp(read.modifier, "milk") == 0);
    read.modifier[0] = 0;
    CHECK(coffee_shot_store_review(&store, "stats-upper", &read, &edit) == SQLITE_OK);
    CHECK(coffee_shot_store_review(&store, "stats-upper", nullptr, &read) == SQLITE_OK);
    CHECK(!read.modifier[0] && read.revision == 5);
    CHECK(coffee_shot_store_review(&store, "stats-ended", nullptr, &read) == SQLITE_OK);
    CHECK(read.revision == 0 && read.scores[0] == -1);
    coffee_shot_store_close(&store);
    return 0;
}

int main() {
    CHECK(pressure_sequence_flags_contract() == 0);
    CHECK(shot_admission_transaction_profile() == 0);
    CHECK(shot_admission_contract() == 0);
    CHECK(shot_store_state_allocation_failure_contract() == 0);
    CHECK(shot_vfs_first_error_scope_contract() == 0);
    char directory[] = "/tmp/coffee-shot-store-XXXXXX";
    CHECK(mkdtemp(directory) != nullptr);
    char path[256] = {};
    char other_path[256] = {};
    snprintf(path, sizeof(path), "%s/coffee.sqlite3", directory);
    snprintf(other_path, sizeof(other_path), "%s/second.sqlite3", directory);
    char staged_path[256] = {};
    snprintf(staged_path, sizeof(staged_path), "%s/staged.sqlite3", directory);
    CHECK(staged_revision_store(staged_path) == 0);
    CHECK(unlink(staged_path) == 0);
    char statistics_path[256] = {};
    snprintf(statistics_path, sizeof(statistics_path),
             "%s/statistics.sqlite3", directory);
    CHECK(shot_statistics_page_contract(statistics_path) == 0);
    CHECK(unlink(statistics_path) == 0);

    coffee_shot_store_t store = {};
    int open_rc = coffee_shot_store_open(&store, path);
    if (open_rc != SQLITE_OK)
        fprintf(stderr, "database open returned %d: %s\n", open_rc, store.error);
    CHECK(open_rc == SQLITE_OK);
    sqlite3_stmt *initial_version_statement = nullptr;
    CHECK(sqlite3_prepare_v2(static_cast<sqlite3 *>(coffee_shot_store_test_db(&store)),
        "PRAGMA user_version", -1, &initial_version_statement, nullptr) == SQLITE_OK);
    CHECK(sqlite3_step(initial_version_statement) == SQLITE_ROW &&
          sqlite3_column_int(initial_version_statement, 0) == 24);
    sqlite3_finalize(initial_version_statement);
    sqlite3_stmt *cache_size_statement = nullptr;
    CHECK(sqlite3_prepare_v2(static_cast<sqlite3 *>(coffee_shot_store_test_db(&store)),
        "PRAGMA cache_size", -1, &cache_size_statement, nullptr) == SQLITE_OK);
    CHECK(sqlite3_step(cache_size_statement) == SQLITE_ROW &&
          sqlite3_column_int(cache_size_statement, 0) == 64);
    sqlite3_finalize(cache_size_statement);
    coffee_shot_recipe_t selected = {};
    CHECK(coffee_shot_store_selected_recipe(&store, &selected) == SQLITE_OK);
    CHECK(strcmp(selected.id, "unspecified") == 0);
    CHECK(selected.is_unspecified == 1 && selected.coffee_weight_g == 0.0f);
    CHECK(selected.pump_strength_percent == 100);
    char selected_json[768] = {};
    size_t selected_json_length = coffee_shot_json_recipe(
        &selected, selected_json, sizeof(selected_json));
    CHECK(selected_json_length != 0);
    CHECK(strstr(selected_json, "\"coffee_kind\":null") != nullptr);
    CHECK(strstr(selected_json, "\"coffee_weight_g\":null") != nullptr);
    CHECK(strstr(selected_json, "\"target_temperature_c\":null") != nullptr);
    CHECK(strstr(selected_json, "\"pump_strength_percent\":100") != nullptr);

    // No other worker can query or close the storage task's connection.
    int foreign_result = SQLITE_OK;
    std::thread foreign([&] {
        coffee_shot_recipe_t recipe = {};
        foreign_result = coffee_shot_store_selected_recipe(&store, &recipe);
        coffee_shot_store_close(&store);
    });
    foreign.join();
    CHECK(foreign_result == SQLITE_MISUSE);
    CHECK(coffee_shot_store_selected_recipe(&store, &selected) == SQLITE_OK);
    // A callback on the owning thread is still inside the live SQLite
    // operation. A nested close must not revoke the statement under step.
    struct Nested {
        coffee_shot_store_t *store;
        bool attempted, rejected;
        const coffee_shot_event_t *event;
    } nested{&store, false, false, nullptr};
    auto *active = static_cast<sqlite3 *>(coffee_shot_store_test_db(&store));
    auto check_loan = [](void *context) -> int {
        auto *probe = static_cast<Nested *>(context);
        if (!probe->attempted) {
            probe->attempted = true;
            probe->rejected = coffee_shot_store_test_db(probe->store) == nullptr;
            if (probe->rejected && probe->event != nullptr) {
                probe->rejected = coffee_shot_store_apply_event(probe->store,
                    probe->event) == SQLITE_MISUSE;
            }
            if (probe->rejected) coffee_shot_store_close(probe->store);
        }
        return 0;
    };
    sqlite3_progress_handler(active, 1, check_loan, &nested);
    CHECK(coffee_shot_store_selected_recipe(&store, &selected) == SQLITE_OK);
    sqlite3_progress_handler(active, 0, nullptr, nullptr);
    CHECK(nested.attempted && nested.rejected && store.ready);
    // A statement held by a SQLite extension prevents close. The VFS
    // and allocator must remain reserved until SQLite accepts the retry.
    sqlite3_stmt *blocker = nullptr;
    CHECK(sqlite3_prepare_v2(static_cast<sqlite3 *>(coffee_shot_store_test_db(&store)),
        "SELECT 1", -1, &blocker, nullptr) == SQLITE_OK);
    // A close notification runs before SQLite reports the busy handle.
    // Previously a callback could enter close again on the same connection.
    struct Closing {
        coffee_shot_store_t *store;
        int visits;
    } closing{&store, 0};
    CHECK(sqlite3_trace_v2(active, SQLITE_TRACE_CLOSE,
        [](unsigned, void *context, void *, void *) -> int {
            auto *probe = static_cast<Closing *>(context);
            if (++probe->visits == 1) coffee_shot_store_close(probe->store);
            return 0;
        }, &closing) == SQLITE_OK);
    coffee_shot_store_close(&store);
    CHECK(closing.visits == 1);
    CHECK(!store.ready && coffee_shot_store_test_db(&store) == nullptr);
    coffee_shot_store_t contender = {};
    CHECK(coffee_shot_store_open(&contender, other_path) == SQLITE_BUSY);
    CHECK(sqlite3_step(blocker) == SQLITE_ROW && sqlite3_column_int(blocker, 0) == 1);
    CHECK(sqlite3_finalize(blocker) == SQLITE_OK);
    coffee_shot_store_close(&store);
    CHECK(closing.visits == 2);
    CHECK(coffee_shot_store_open(&store, path) == SQLITE_OK);
    // A rejected second open on the same handle used to zero the active
    // connection and its close authority. Both kinds of rejection must
    // leave the live connection usable by the original owner.
    CHECK(coffee_shot_store_open(&store, other_path) == SQLITE_BUSY);
    coffee_shot_store_t second_store = {};
    CHECK(coffee_shot_store_open(&second_store, other_path) == SQLITE_BUSY);
    coffee_shot_store_close(&second_store);
    CHECK(coffee_shot_store_selected_recipe(&store, &selected) == SQLITE_OK);
    sqlite3 *second_connection = nullptr;
    int rc = sqlite3_open_v2(other_path, &second_connection,
        SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, "coffee");
    CHECK((rc & 0xff) == SQLITE_CANTOPEN);
    if (second_connection != nullptr) sqlite3_close(second_connection);
    struct stat other_info = {};
    CHECK(stat(other_path, &other_info) != 0 && errno == ENOENT);

    sqlite3_vfs *vfs = sqlite3_vfs_find("coffee");
    CHECK(vfs != nullptr);
    struct timespec sleep_before = {};
    struct timespec sleep_after = {};
    CHECK(clock_gettime(CLOCK_MONOTONIC, &sleep_before) == 0);
    int reported_sleep_us = vfs->xSleep(vfs, 5000);
    CHECK(reported_sleep_us == 5000);
    CHECK(clock_gettime(CLOCK_MONOTONIC, &sleep_after) == 0);
    int64_t actual_sleep_us =
        static_cast<int64_t>(sleep_after.tv_sec - sleep_before.tv_sec) * 1000000 +
        (sleep_after.tv_nsec - sleep_before.tv_nsec) / 1000;
    CHECK(actual_sleep_us >= 5000);
    sqlite3_file *journal = static_cast<sqlite3_file *>(calloc(1,
        static_cast<size_t>(vfs->szOsFile)));
    CHECK(journal != nullptr);
    char journal_path[272] = {};
    snprintf(journal_path, sizeof(journal_path), "%s-journal", path);
    int out_flags = 0;
    rc = vfs->xOpen(vfs, journal_path, journal,
        SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_MAIN_JOURNAL,
        &out_flags);
    CHECK(rc == SQLITE_OK && journal->pMethods != nullptr);
    const unsigned char journal_bytes[] = "journal-data";
    CHECK(journal->pMethods->xWrite(journal, journal_bytes,
        sizeof(journal_bytes), 0) == SQLITE_OK);
    CHECK(journal->pMethods->xTruncate(journal, 4) == SQLITE_OK);
    sqlite3_int64 journal_size = 0;
    CHECK(journal->pMethods->xFileSize(journal, &journal_size) == SQLITE_OK &&
          journal_size == 4);
    coffee_sqlite_vfs_fail_next(COFFEE_SQLITE_VFS_FAIL_TRUNCATE);
    CHECK(journal->pMethods->xTruncate(journal, 2) == SQLITE_IOERR_TRUNCATE);
    CHECK(journal->pMethods->xFileSize(journal, &journal_size) == SQLITE_OK &&
          journal_size == 4);
    unsigned char short_read[8];
    memset(short_read, 0xaa, sizeof(short_read));
    CHECK(journal->pMethods->xRead(journal, short_read, sizeof(short_read), 0) ==
          SQLITE_IOERR_SHORT_READ);
    CHECK(short_read[0] == 'j' && short_read[3] == 'r' &&
          short_read[4] == 0 && short_read[7] == 0);
    coffee_sqlite_vfs_fail_next(COFFEE_SQLITE_VFS_FAIL_SYNC);
    CHECK(journal->pMethods->xSync(journal, SQLITE_SYNC_FULL) == SQLITE_IOERR_FSYNC);
    CHECK(journal->pMethods->xTruncate(journal, 0) == SQLITE_OK);
    CHECK(journal->pMethods->xSync(journal, SQLITE_SYNC_FULL) == SQLITE_OK);
    CHECK(journal->pMethods->xClose(journal) == SQLITE_OK);
    free(journal);
    CHECK(vfs->xDelete(vfs, journal_path, 1) == SQLITE_OK);

    coffee_shot_recipe_input_t recipe = {};
    snprintf(recipe.id, sizeof(recipe.id), "espresso-a");
    snprintf(recipe.name, sizeof(recipe.name), "Morning Espresso");
    snprintf(recipe.coffee_kind, sizeof(recipe.coffee_kind), "espresso");
    snprintf(recipe.coffee_beans, sizeof(recipe.coffee_beans), "House blend");
    recipe.coffee_weight_g = 18.0f;
    recipe.grind_number = 9;
    recipe.grind_letter = 'E';
    recipe.target_time_s = 28.0f;
    recipe.target_output_g = 36.0f;
    recipe.target_temperature_c = 94.0f;
    recipe.pump_strength_percent = 47;
    coffee_shot_recipe_t invalid_strength = {};
    recipe.pump_strength_percent = 101;
    CHECK(coffee_shot_store_recipe_create(&store, &recipe,
        &invalid_strength) == SQLITE_MISUSE);
    recipe.pump_strength_percent = 47;
    // COMMIT used to run outside the statement loan. A commit hook
    // could recover the live connection while SQLite was still writing.
    active = static_cast<sqlite3 *>(coffee_shot_store_test_db(&store));
    nested.attempted = nested.rejected = false;
    sqlite3_commit_hook(active, check_loan, &nested);
    coffee_shot_recipe_t revision_one = {};
    CHECK(coffee_shot_store_recipe_create(&store, &recipe, &revision_one) == SQLITE_OK);
    sqlite3_commit_hook(active, nullptr, nullptr);
    CHECK(nested.attempted && nested.rejected && store.ready);
    CHECK(revision_one.revision == 1 && revision_one.grind_number == 9 &&
          revision_one.grind_letter == 'E' &&
          revision_one.target_temperature_c == 94.0f &&
          revision_one.pump_strength_percent == 47);
    CHECK(coffee_shot_store_recipe_select(&store, recipe.id, 1, &selected) == SQLITE_OK);
    CHECK(selected.target_temperature_c == 94.0f &&
          selected.pump_strength_percent == 47);

    coffee_shot_event_t start_one = start_event("shot-one", recipe.id, 1, 1000000);
    CHECK(coffee_shot_store_apply_event(&store, &start_one) == SQLITE_OK);
    coffee_shot_event_t sample_one = sample_event(&start_one.start, 2, 0,
        1000000, 1540000, 5, 93.25f, 50.0f);
    // A reentrant START used to look like lost staging memory. It must
    // be rejected without reporting a dropped recording or modifying
    // the in-flight shot. The sample and subsequent close must succeed.
    nested = {&store, false, false, &start_one};
    sqlite3_progress_handler(active, 1, check_loan, &nested);
    CHECK(coffee_shot_store_apply_event(&store, &sample_one) == SQLITE_OK);
    sqlite3_progress_handler(active, 0, nullptr, nullptr);
    CHECK(nested.attempted && nested.rejected && store.ready);
    coffee_shot_event_t scale_one = {};
    scale_one.type = COFFEE_SHOT_EVENT_SCALE;
    scale_one.sequence = 3;
    scale_one.event_at_us = 1200000;
    scale_one.start = start_one.start;
    scale_one.scale.kind = COFFEE_SHOT_SCALE_SAMPLE;
    scale_one.scale.address_type = 1;
    const uint8_t scale_address[6] = { 1, 2, 3, 4, 5, 6 };
    memcpy(scale_one.scale.address, scale_address, sizeof(scale_address));
    scale_one.scale.generation = 7;
    scale_one.scale.scale_sequence = 11;
    scale_one.scale.received_us = scale_one.event_at_us;
    scale_one.scale.weight_cg = -230;
    scale_one.scale.filtered_weight_cg = -200;
    scale_one.scale.reported_flow_cg_s = 18;
    scale_one.scale.scale_timer_ms = 12345;
    scale_one.scale.display_unit_code = 1;
    scale_one.scale.battery_percent = 69;
    scale_one.scale.smoothing = 1;
    scale_one.scale.raw_byte_18 = 0xA5;
    CHECK(coffee_shot_store_apply_event(&store, &scale_one) == SQLITE_OK);
    coffee_shot_event_t scale_gap = {};
    scale_gap.type = COFFEE_SHOT_EVENT_SCALE;
    scale_gap.sequence = 4;
    scale_gap.event_at_us = 1300000;
    scale_gap.start = start_one.start;
    scale_gap.scale.kind = COFFEE_SHOT_SCALE_QUALITY;
    scale_gap.scale.reason = COFFEE_SHOT_SCALE_REASON_DISCONNECT;
    scale_gap.scale.address_type = 1;
    memcpy(scale_gap.scale.address, scale_address, sizeof(scale_address));
    scale_gap.scale.generation = 7;
    scale_gap.scale.received_us = scale_gap.event_at_us;
    scale_gap.scale.count = 1;
    scale_gap.scale.quality_flags = COFFEE_SHOT_SCALE_QUALITY_DISCONNECT;
    CHECK(coffee_shot_store_apply_event(&store, &scale_gap) == SQLITE_OK);
    coffee_shot_event_t pressure_staged = {};
    pressure_staged.type = COFFEE_SHOT_EVENT_PRESSURE;
    pressure_staged.sequence = 5;
    pressure_staged.event_at_us = 2500000;
    pressure_staged.start = start_one.start;
    pressure_staged.pressure.kind = COFFEE_PRESSURE_EVENT_SAMPLE;
    pressure_staged.pressure.sequence = 1;
    pressure_staged.pressure.generation = 1;
    pressure_staged.pressure.received_us = pressure_staged.event_at_us;
    pressure_staged.pressure.has_sample = 1;
    pressure_staged.pressure.pressure_valid = 1;
    pressure_staged.pressure.adc_code = 4000;
    pressure_staged.pressure.sensor_voltage_uv = 1525000;
    pressure_staged.pressure.raw_pressure_millibar = 4100;
    pressure_staged.pressure.filtered_pressure_millibar = 4100;
    pressure_staged.pressure.has_filtered_pressure = 1;
    pressure_staged.pressure.calibration_version = 1;
    CHECK(coffee_shot_store_apply_event(&store, &pressure_staged) == SQLITE_OK);
    coffee_shot_event_t stop_one = terminal_event(&start_one.start, 6,
        6000000, COFFEE_SHOT_COMPLETE);
    CHECK(coffee_shot_store_apply_event(&store, &stop_one) == SQLITE_OK);
    coffee_shot_event_t pressure_one = {};
    pressure_one.type = COFFEE_SHOT_EVENT_PRESSURE;
    pressure_one.sequence = 7;
    pressure_one.event_at_us = 1700000;
    pressure_one.start = start_one.start;
    pressure_one.pressure.kind = COFFEE_PRESSURE_EVENT_SAMPLE;
    pressure_one.pressure.sequence = 1;
    pressure_one.pressure.generation = 1;
    pressure_one.pressure.received_us = pressure_one.event_at_us;
    pressure_one.pressure.has_sample = 1;
    pressure_one.pressure.pressure_valid = 1;
    pressure_one.pressure.adc_code = 6000;
    pressure_one.pressure.sensor_voltage_uv = 2287500;
    pressure_one.pressure.raw_pressure_millibar = 7150;
    pressure_one.pressure.filtered_pressure_millibar = 7150;
    pressure_one.pressure.has_filtered_pressure = 1;
    pressure_one.pressure.calibration_version = 1;
    CHECK(coffee_shot_store_apply_event(&store, &pressure_one) == SQLITE_OK);
    coffee_shot_event_t pressure_gap = {};
    pressure_gap.type = COFFEE_SHOT_EVENT_PRESSURE;
    pressure_gap.sequence = 8;
    pressure_gap.event_at_us = 2000000;
    pressure_gap.start = start_one.start;
    pressure_gap.pressure.kind = COFFEE_PRESSURE_EVENT_QUALITY;
    pressure_gap.pressure.reason = COFFEE_PRESSURE_REASON_I2C_ERROR;
    pressure_gap.pressure.i2c_operation = COFFEE_PRESSURE_I2C_START;
    pressure_gap.pressure.i2c_error_code = -1;
    pressure_gap.pressure.sequence = 2;
    pressure_gap.pressure.generation = 1;
    pressure_gap.pressure.received_us = pressure_gap.event_at_us;
    pressure_gap.pressure.quality_flags = COFFEE_PRESSURE_QUALITY_I2C_ERROR;
    pressure_gap.pressure.count = 1;
    pressure_gap.pressure.loss_first_us = pressure_gap.event_at_us;
    pressure_gap.pressure.loss_last_us = pressure_gap.event_at_us;
    pressure_gap.pressure.calibration_version = 1;
    CHECK(coffee_shot_store_apply_event(&store, &pressure_gap) == SQLITE_OK);
    coffee_shot_event_t pressure_after_end = pressure_one;
    pressure_after_end.sequence = 9;
    pressure_after_end.event_at_us = 6000001;
    pressure_after_end.pressure.sequence = 3;
    pressure_after_end.pressure.received_us = pressure_after_end.event_at_us;
    CHECK(coffee_shot_store_apply_event(&store, &pressure_after_end) ==
          SQLITE_CONSTRAINT);
    coffee_shot_event_t wide_start = start_event(
        "shot-wide", recipe.id, 1, 1000000);
    CHECK(coffee_shot_store_apply_event(&store, &wide_start) == SQLITE_OK);
    for (uint32_t sequence = 2; sequence <= 82; ++sequence) {
        coffee_shot_event_t wide_scale = scale_one;
        wide_scale.sequence = sequence;
        wide_scale.start = wide_start.start;
        wide_scale.event_at_us = 1100000ULL + sequence * 1000ULL;
        wide_scale.scale.received_us = wide_scale.event_at_us;
        wide_scale.scale.scale_sequence = sequence;
        CHECK(coffee_shot_store_apply_event(&store, &wide_scale) == SQLITE_OK);
    }
    coffee_shot_event_t wide_stop = terminal_event(&wide_start.start, 83,
        6000000, COFFEE_SHOT_COMPLETE);
    CHECK(coffee_shot_store_apply_event(&store, &wide_stop) == SQLITE_OK);
    coffee_shot_record_t scale_owner = {};
    CHECK(coffee_shot_store_shot_detail(&store, "shot-one", &scale_owner) ==
        SQLITE_OK && scale_owner.status == COFFEE_SHOT_COMPLETE &&
        scale_owner.quality_flags == 0 && scale_owner.has_end &&
        scale_owner.end_monotonic_us == 6000000 &&
        scale_owner.scale_quality_flags == COFFEE_SHOT_SCALE_QUALITY_DISCONNECT);
    coffee_shot_scale_page_t scale_page = {};
    CHECK(coffee_shot_store_scale_event_page(&store, "shot-one", 0, 1,
        &scale_page) == SQLITE_OK && scale_page.count == 1 &&
        scale_page.next_offset == 1 && !scale_page.eof &&
        scale_page.events[0].event_sequence == 3 &&
        scale_page.events[0].event.weight_cg == -230 &&
        scale_page.events[0].event.filtered_weight_cg == -200 &&
        scale_page.events[0].event.received_us == 1200000 &&
        scale_page.events[0].event.address[5] == 6);
    CHECK(coffee_shot_store_scale_event_page(&store, "shot-one", 1, 16,
        &scale_page) == SQLITE_OK && scale_page.count == 1 && scale_page.eof &&
        scale_page.events[0].event.kind == COFFEE_SHOT_SCALE_QUALITY &&
        scale_page.events[0].event.reason == COFFEE_SHOT_SCALE_REASON_DISCONNECT);
    CHECK(coffee_shot_store_scale_event_page(&store, "shot-one", 0, 16,
        &scale_page) == SQLITE_OK);
    char scale_json[4096] = {};
    uint32_t scale_next = 0;
    uint8_t scale_eof = 0;
    CHECK(coffee_shot_json_scale_event_page_bounded(&scale_page, 0,
        scale_json, sizeof(scale_json), &scale_next, &scale_eof) != 0 &&
        scale_next == 2 && scale_eof == 1 &&
        strstr(scale_json, "\"weight_cg\":-230") != nullptr &&
        strstr(scale_json, "\"reported_flow_cg_s\":18") != nullptr &&
        strstr(scale_json, "\"address\":\"06:05:04:03:02:01\"") != nullptr &&
        strstr(scale_json, "\"reason\":\"disconnect\"") != nullptr);
    coffee_shot_event_t outside_scale = scale_one;
    outside_scale.sequence = 9;
    outside_scale.event_at_us = 6000001;
    outside_scale.scale.received_us = outside_scale.event_at_us;
    CHECK(coffee_shot_store_apply_event(&store, &outside_scale) == SQLITE_OK);
    CHECK(coffee_shot_store_scale_event_page(&store, "shot-one", 0, 16,
        &scale_page) == SQLITE_OK && scale_page.count == 2 && scale_page.eof);
    coffee_shot_pressure_page_t pressure_page = {};
    CHECK(coffee_shot_store_pressure_event_page(&store, "shot-one", 0, 1,
        &pressure_page) == SQLITE_OK && pressure_page.count == 1 &&
        pressure_page.next_offset == 1 && !pressure_page.eof &&
        pressure_page.events[0].event_sequence == 7 &&
        pressure_page.events[0].event.kind == COFFEE_PRESSURE_EVENT_SAMPLE &&
        pressure_page.events[0].event.adc_code == 6000 &&
        pressure_page.events[0].event.sensor_voltage_uv == 2287500 &&
        pressure_page.events[0].event.raw_pressure_millibar == 7150 &&
        pressure_page.events[0].event.filtered_pressure_millibar == 7150);
    CHECK(coffee_shot_store_pressure_event_page(&store, "shot-one", 1, 1,
        &pressure_page) == SQLITE_OK && pressure_page.count == 1 &&
        pressure_page.next_offset == 2 && !pressure_page.eof &&
        pressure_page.events[0].event.kind == COFFEE_PRESSURE_EVENT_QUALITY &&
        pressure_page.events[0].event.reason == COFFEE_PRESSURE_REASON_I2C_ERROR &&
        pressure_page.events[0].event.loss_first_us == 2000000);
    char pressure_json[4096] = {};
    uint32_t pressure_next = 0;
    uint8_t pressure_eof = 0;
    CHECK(coffee_shot_json_pressure_event_page_bounded(&pressure_page, 1,
        pressure_json, sizeof(pressure_json), &pressure_next, &pressure_eof) != 0 &&
        pressure_next == 2 && pressure_eof == 0 &&
        strstr(pressure_json, "\"reason\":\"i2c_error\"") != nullptr &&
        strstr(pressure_json, "\"i2c_operation\":\"start_conversion\"") != nullptr &&
        strstr(pressure_json, "\"i2c_error_code\":-1") != nullptr);
    CHECK(coffee_shot_json_pressure_event_page_columns_bounded(&pressure_page, 1,
        pressure_json, sizeof(pressure_json), &pressure_next, &pressure_eof) != 0);
    printf("COLUMNS_PRESSURE_PAGE_JSON:%s\n", pressure_json);
    CHECK(coffee_shot_store_pressure_event_page(&store, "shot-one", 2, 1,
        &pressure_page) == SQLITE_OK && pressure_page.count == 1 &&
        pressure_page.next_offset == 3 && pressure_page.eof &&
        pressure_page.events[0].event_sequence == 5 &&
        pressure_page.events[0].event.received_us == 2500000 &&
        pressure_page.events[0].event.raw_pressure_millibar == 4100);
    coffee_shot_pressure_page_t legacy_pressure_page = {};
    CHECK(coffee_shot_store_pressure_event_page(&store, "shot-wide", 0, 16,
        &legacy_pressure_page) == SQLITE_OK &&
        legacy_pressure_page.count == 0 && legacy_pressure_page.eof);
    CHECK(coffee_shot_store_scale_event_page(&store, "shot-wide", 0,
        COFFEE_SHOT_RECORDING_PAGE_MAX, &scale_page) == SQLITE_OK &&
        scale_page.count == COFFEE_SHOT_RECORDING_PAGE_MAX &&
        scale_page.next_offset == COFFEE_SHOT_RECORDING_PAGE_MAX &&
        !scale_page.eof && scale_page.events[63].event_sequence == 65);
    coffee_shot_scale_page_t legacy_scale_page = {};
    CHECK(coffee_shot_store_scale_event_page(&store, "shot-wide", 0, 16,
        &legacy_scale_page) == SQLITE_OK && legacy_scale_page.count == 16 &&
        !legacy_scale_page.eof);
    char legacy_scale_json[4096] = {};
    uint32_t legacy_scale_next = 0;
    uint8_t legacy_scale_eof = 0;
    const size_t legacy_scale_length =
        coffee_shot_json_scale_event_page_bounded(&legacy_scale_page, 0,
            legacy_scale_json, sizeof(legacy_scale_json),
            &legacy_scale_next, &legacy_scale_eof);
    CHECK(legacy_scale_length != 0 && legacy_scale_next > 0 &&
        legacy_scale_next < 16 && !legacy_scale_eof);
    printf("SMALL_SCALE_PAGE_JSON:%s\n", legacy_scale_json);
    char large_scale_json[32U * 1024U] = {};
    scale_next = 0;
    scale_eof = 0;
    const size_t large_scale_length =
        coffee_shot_json_scale_event_page_bounded(&scale_page, 0,
            large_scale_json, sizeof(large_scale_json), &scale_next,
            &scale_eof);
    CHECK(large_scale_length > sizeof(scale_json) &&
        scale_next == COFFEE_SHOT_RECORDING_PAGE_MAX && !scale_eof &&
        strstr(large_scale_json, "\"event_sequence\":65") != nullptr);
    coffee_shot_scale_page_t columns_scale_page = {};
    columns_scale_page.count = 2;
    columns_scale_page.next_offset = 12;
    columns_scale_page.eof = 1;
    columns_scale_page.events[0].event_sequence = 3;
    columns_scale_page.events[0].event = scale_one.scale;
    columns_scale_page.events[1].event_sequence = 4;
    columns_scale_page.events[1].event = scale_gap.scale;
    char columns_scale_json[2048] = {};
    scale_next = 0;
    scale_eof = 0;
    const size_t columns_scale_length =
        coffee_shot_json_scale_event_page_columns_bounded(
            &columns_scale_page, 10, columns_scale_json,
            sizeof(columns_scale_json), &scale_next, &scale_eof);
    CHECK(columns_scale_length != 0 && scale_next == 12 && scale_eof);
    CHECK(strstr(columns_scale_json, "[\"sample\",3,") != nullptr &&
        strstr(columns_scale_json, "[\"quality\",4,") != nullptr &&
        strstr(columns_scale_json, "null,null,-230,-200,18") != nullptr &&
        strstr(columns_scale_json, ",\"disconnect\",1,0,0]") != nullptr);
    printf("COLUMNS_SCALE_PAGE_JSON:%s\n", columns_scale_json);

    coffee_shot_scale_page_t widest_columns_page = {};
    widest_columns_page.count = COFFEE_SHOT_RECORDING_COLUMNS_PAGE_MAX;
    widest_columns_page.eof = 1;
    const uint8_t maximum_address[6] = { 255, 255, 255, 255, 255, 255 };
    for (uint16_t index = 0; index < widest_columns_page.count; ++index) {
        coffee_shot_scale_record_t &record = widest_columns_page.events[index];
        coffee_shot_scale_event_t &event = record.event;
        record.event_sequence = UINT64_MAX - index;
        event.kind = COFFEE_SHOT_SCALE_SAMPLE;
        event.received_us = UINT64_MAX;
        event.generation = UINT32_MAX;
        event.scale_sequence = UINT32_MAX;
        event.address_type = UINT8_MAX;
        memcpy(event.address, maximum_address, sizeof(maximum_address));
        event.quality_flags = UINT32_MAX;
        event.loss_first_us = UINT64_MAX;
        event.loss_last_us = UINT64_MAX;
        event.weight_cg = INT32_MIN;
        event.filtered_weight_cg = INT32_MAX;
        event.reported_flow_cg_s = INT32_MIN;
        event.scale_timer_ms = UINT32_MAX;
        event.display_unit_code = UINT8_MAX;
        event.battery_percent = UINT8_MAX;
        event.smoothing = UINT8_MAX;
        event.raw_byte_18 = UINT8_MAX;
    }
    char widest_columns_json[32U * 1024U] = {};
    uint32_t widest_columns_next = 0;
    uint8_t widest_columns_eof = 0;
    const size_t widest_columns_length =
        coffee_shot_json_scale_event_page_columns_bounded(
            &widest_columns_page, 0, widest_columns_json,
            sizeof(widest_columns_json), &widest_columns_next,
            &widest_columns_eof);
    CHECK(widest_columns_length != 0 &&
        widest_columns_length < sizeof(widest_columns_json) &&
        widest_columns_next > 0 &&
        widest_columns_next <= COFFEE_SHOT_RECORDING_COLUMNS_PAGE_MAX &&
        widest_columns_eof == (widest_columns_next ==
            COFFEE_SHOT_RECORDING_COLUMNS_PAGE_MAX ? 1 : 0));
    CHECK(strstr(widest_columns_json, "18446744073709551615") != nullptr &&
          strstr(widest_columns_json, "-2147483648") != nullptr);
    char constrained_columns_json[512] = {};
    uint32_t constrained_columns_next = 0;
    uint8_t constrained_columns_eof = 0;
    const size_t constrained_columns_length =
        coffee_shot_json_scale_event_page_columns_bounded(
            &widest_columns_page, 7, constrained_columns_json,
            sizeof(constrained_columns_json), &constrained_columns_next,
            &constrained_columns_eof);
    CHECK(constrained_columns_length != 0 &&
        constrained_columns_next > 7 &&
        constrained_columns_next < 7 + widest_columns_page.count &&
        !constrained_columns_eof &&
        strstr(constrained_columns_json, "]}") != nullptr);
    printf("COLUMNS_LIMITED_PAGE_JSON:%s\n", constrained_columns_json);
    // At offset 7 the two-row prefix ends at 9. Its shorter header can
    // recover a row that looked too large with the full page's header.
    CHECK(constrained_columns_next == 9);
    for (unsigned spare = 0; spare <= 1; ++spare) {
        char exact[512] = {};
        uint32_t next = 0;
        uint8_t eof = 1;
        const size_t length = coffee_shot_json_scale_event_page_columns_bounded(
            &widest_columns_page, 7, exact, constrained_columns_length + spare,
            &next, &eof);
        CHECK(length > 0 && !eof && next == 8 + spare);
        if (spare) CHECK(strcmp(exact, constrained_columns_json) == 0);
    }

    coffee_shot_sample_page_t recording_samples = {};
    CHECK(coffee_shot_store_sample_page(&store, "shot-one", 0,
        COFFEE_SHOT_RECORDING_PAGE_MAX, &recording_samples) == SQLITE_OK &&
        recording_samples.count == 1 && recording_samples.eof);
    char columns_sample_json[1024] = {};
    uint32_t columns_sample_next = 0;
    uint8_t columns_sample_eof = 0;
    const size_t columns_sample_length =
        coffee_shot_json_sample_page_columns_bounded(&recording_samples, 0,
            columns_sample_json, sizeof(columns_sample_json),
            &columns_sample_next, &columns_sample_eof);
    printf("COLUMNS_SAMPLE_PAGE_JSON:%s\n", columns_sample_json);
    CHECK(columns_sample_length != 0 && columns_sample_next == 1 &&
        columns_sample_eof &&
        strstr(columns_sample_json,
            "[0,1000000,1540000,5,93.25,0,5,50,4,null,0]") != nullptr);
    recording_samples.thermal_count = 1;
    recording_samples.thermal_eof = 1;
    recording_samples.thermal_samples[0].trace_index = 42;
    recording_samples.thermal_samples[0].at_us = 500000;
    const size_t thermal_length =
        coffee_shot_json_thermal_page_columns_bounded(&recording_samples, 0,
            columns_sample_json, sizeof(columns_sample_json),
            &columns_sample_next, &columns_sample_eof);
    CHECK(thermal_length != 0 && columns_sample_next == 1 && columns_sample_eof &&
        strstr(columns_sample_json, "\"items\":[[42,500000,") != nullptr &&
        columns_sample_json[thermal_length - 2] == ']');

    constexpr uint32_t kLargeRecordingRows = 16384;
    sqlite3 *store_db = static_cast<sqlite3 *>(coffee_shot_store_test_db(&store));
    CHECK(sqlite3_exec(store_db, "BEGIN IMMEDIATE", nullptr, nullptr,
                       nullptr) == SQLITE_OK);
    sqlite3_stmt *insert_scale = nullptr;
    const char *large_scale_insert =
        "INSERT INTO shot_scale_events(shot_id,event_sequence,"
        "received_monotonic_us,kind,reason,address_type,address,"
        "connection_generation,scale_sequence,weight_cg,filtered_weight_cg,"
        "reported_flow_cg_s,scale_timer_ms,display_unit_code,battery_percent,"
        "smoothing,raw_byte_18,count,request_id,detail_status,quality_flags)"
        " VALUES('shot-wide',?,?,1,0,1,x'010203040506',1,?,1,1,1,0,1,"
        "75,1,1,0,0,0,0)";
    CHECK(sqlite3_prepare_v2(store_db, large_scale_insert, -1,
        &insert_scale, nullptr) == SQLITE_OK);
    for (uint32_t index = 0; index < kLargeRecordingRows; ++index) {
        CHECK(sqlite3_bind_int64(insert_scale, 1, 1000 + index) == SQLITE_OK);
        CHECK(sqlite3_bind_int64(insert_scale, 2,
            1200000ULL + index) == SQLITE_OK);
        CHECK(sqlite3_bind_int64(insert_scale, 3, index + 1) == SQLITE_OK);
        CHECK(sqlite3_step(insert_scale) == SQLITE_DONE);
        CHECK(sqlite3_reset(insert_scale) == SQLITE_OK);
        CHECK(sqlite3_clear_bindings(insert_scale) == SQLITE_OK);
    }
    CHECK(sqlite3_finalize(insert_scale) == SQLITE_OK);
    CHECK(sqlite3_exec(store_db, "COMMIT", nullptr, nullptr,
                       nullptr) == SQLITE_OK);
    CHECK(sqlite3_db_cacheflush(store_db) == SQLITE_OK);
    struct stat large_database_info = {};
    CHECK(stat(path, &large_database_info) == 0 &&
          large_database_info.st_size > 1024 * 1024);
    const uint32_t large_page_offset = 81 + kLargeRecordingRows -
        COFFEE_SHOT_RECORDING_PAGE_MAX;
    coffee_shot_scale_page_t large_page = {};
    CHECK(coffee_shot_store_scale_event_page(&store, "shot-wide",
        large_page_offset, COFFEE_SHOT_RECORDING_PAGE_MAX, &large_page) ==
        SQLITE_OK && large_page.count == COFFEE_SHOT_RECORDING_PAGE_MAX &&
        large_page.eof && large_page.next_offset ==
            81 + kLargeRecordingRows &&
        large_page.events[COFFEE_SHOT_RECORDING_PAGE_MAX - 1]
            .event_sequence == 1000 + kLargeRecordingRows - 1);
    coffee_shot_scale_page_t columns_store_page = {};
    CHECK(coffee_shot_store_scale_event_page(&store, "shot-wide", 0,
        COFFEE_SHOT_RECORDING_COLUMNS_PAGE_MAX, &columns_store_page) ==
        SQLITE_OK && columns_store_page.count ==
            COFFEE_SHOT_RECORDING_COLUMNS_PAGE_MAX &&
        !columns_store_page.eof);

    void *sqlite_heap_fill[2048] = {};
    size_t sqlite_heap_fill_count = 0;
    while (sqlite_heap_fill_count < sizeof(sqlite_heap_fill) /
            sizeof(sqlite_heap_fill[0])) {
        void *block = sqlite3_malloc(1024);
        if (block == nullptr) break;
        sqlite_heap_fill[sqlite_heap_fill_count++] = block;
    }
    CHECK(sqlite_heap_fill_count != 0);
    coffee_shot_scale_page_t oom_page = {};
    const int oom_page_result = coffee_shot_store_scale_event_page(
        &store, "shot-wide", 0, COFFEE_SHOT_RECORDING_PAGE_MAX, &oom_page);
    CHECK((oom_page_result & 0xff) == SQLITE_NOMEM);
    for (size_t index = 0; index < sqlite_heap_fill_count; ++index)
        sqlite3_free(sqlite_heap_fill[index]);
    CHECK(coffee_shot_store_scale_event_page(&store, "shot-wide",
        large_page_offset, COFFEE_SHOT_RECORDING_PAGE_MAX, &large_page) ==
        SQLITE_OK && large_page.count == COFFEE_SHOT_RECORDING_PAGE_MAX);
    puts("PASS 2 MiB SQLite heap, 64-page cache, large recording and OOM recovery");

    // Restoring the selected recipe must not read the historical time series.
    coffee_shot_store_close(&store);
    (void)coffee_sqlite_vfs_test_take_read_bytes();
    CHECK(coffee_shot_store_open(&store, path) == SQLITE_OK);
    CHECK(coffee_shot_store_selected_recipe(&store, &selected) == SQLITE_OK);
    const size_t startup_read_bytes = coffee_sqlite_vfs_test_take_read_bytes();
    printf("STARTUP_RECIPE_READ_BYTES:%zu\n", startup_read_bytes);
    CHECK(startup_read_bytes < 256U * 1024U);
    CHECK(coffee_shot_store_scale_event_page(&store, "shot-wide",
        large_page_offset, COFFEE_SHOT_RECORDING_PAGE_MAX, &large_page) ==
        SQLITE_OK && large_page.count == COFFEE_SHOT_RECORDING_PAGE_MAX);

    recipe.expected_revision = 1;
    snprintf(recipe.name, sizeof(recipe.name), "Morning Espresso Revised");
    recipe.target_output_g = 38.0f;
    recipe.target_temperature_c = 92.5f;
    recipe.pump_strength_percent = 62;
    coffee_shot_recipe_t revision_two = {};
    CHECK(coffee_shot_store_recipe_revise(&store, &recipe, &revision_two) == SQLITE_OK);
    CHECK(revision_two.revision == 2 &&
          revision_two.target_temperature_c == 92.5f &&
          revision_two.pump_strength_percent == 62);
    CHECK(coffee_shot_store_recipe_select(&store, recipe.id, 2, &selected) == SQLITE_OK);
    char *sql_error = nullptr;
    rc = sqlite3_exec(static_cast<sqlite3 *>(coffee_shot_store_test_db(&store)),
        "UPDATE recipe_revisions SET name='rewritten' "
        "WHERE recipe_id='espresso-a' AND revision=1",
        nullptr, nullptr, &sql_error);
    CHECK((rc & 0xff) == SQLITE_CONSTRAINT);
    sqlite3_free(sql_error);

    coffee_shot_event_t invalid_revision = start_event(
        "shot-invalid", recipe.id, 99, 1900000);
    rc = coffee_shot_store_apply_event(&store, &invalid_revision);
    CHECK(rc == SQLITE_OK);
    coffee_shot_event_t invalid_terminal = terminal_event(
        &invalid_revision.start, 2, 6900000, COFFEE_SHOT_COMPLETE);
    rc = coffee_shot_store_apply_event(&store, &invalid_terminal);
    CHECK((rc & 0xff) == SQLITE_CONSTRAINT);
    coffee_shot_record_t record = {};
    CHECK(coffee_shot_store_shot_detail(&store, "shot-invalid", &record) ==
          SQLITE_NOTFOUND);

    coffee_shot_event_t start_two = start_event("shot-two", recipe.id, 2, 2000000);
    CHECK(coffee_shot_store_apply_event(&store, &start_two) == SQLITE_OK);
    coffee_shot_event_t sample_two = sample_event(&start_two.start, 2, 0,
        2000000, 2324000, 3, 92.75f, 25.0f);
    CHECK(coffee_shot_store_apply_event(&store, &sample_two) == SQLITE_OK);
    coffee_shot_event_t stop_two = terminal_event(&start_two.start, 3,
        7000000, COFFEE_SHOT_COMPLETE);
    CHECK(coffee_shot_store_apply_event(&store, &stop_two) == SQLITE_OK);

    coffee_shot_event_t start_late = start_event("shot-late", recipe.id, 2, 3000000);
    CHECK(coffee_shot_store_apply_event(&store, &start_late) == SQLITE_OK);
    coffee_shot_event_t sample_late = sample_event(&start_late.start, 2, 0,
        3000000, 3540000, 5, 91.5f, 80.0f);
    CHECK(coffee_shot_store_apply_event(&store, &sample_late) == SQLITE_OK);
    coffee_shot_event_t late_quality = {};
    late_quality.type = COFFEE_SHOT_EVENT_QUALITY;
    late_quality.sequence = 3;
    late_quality.event_at_us = 3300000;
    late_quality.start = start_late.start;
    late_quality.quality_flags = COFFEE_SHOT_QUALITY_HEAT_LOSS |
                                 COFFEE_SHOT_QUALITY_LATE_OBSERVATION;
    CHECK(coffee_shot_store_apply_event(&store, &late_quality) == SQLITE_OK);
    coffee_shot_event_t stop_late = terminal_event(&start_late.start, 4,
        8000000, COFFEE_SHOT_COMPLETE);
    CHECK(coffee_shot_store_apply_event(&store, &stop_late) == SQLITE_OK);

    coffee_shot_event_t start_gap = start_event("shot-gap", recipe.id, 2, 4000000);
    CHECK(coffee_shot_store_apply_event(&store, &start_gap) == SQLITE_OK);
    coffee_shot_event_t gap_sample = sample_event(&start_gap.start, 3, 0,
        4000000, 4540000, 5, 90.0f, 40.0f);
    CHECK(coffee_shot_store_apply_event(&store, &gap_sample) == SQLITE_OK);
    coffee_shot_event_t gap_stop = terminal_event(&start_gap.start, 4,
        9000000, COFFEE_SHOT_COMPLETE);
    CHECK(coffee_shot_store_apply_event(&store, &gap_stop) == SQLITE_OK);

    coffee_shot_event_t start_lost = start_event("shot-lost", recipe.id, 2, 5000000);
    coffee_shot_loss_t loss = {};
    loss.start = start_lost.start;
    loss.failed_sequence = 1;
    loss.failed_at_us = 10054000;
    loss.quality_flags = COFFEE_SHOT_QUALITY_STORAGE_LOSS;
    loss.generation = 1;
    loss.minimum_duration_observed = 1;
    CHECK(coffee_shot_store_apply_loss(&store, &loss) ==
        COFFEE_SHOT_STORE_ADMISSION_DROPPED);

    CHECK(coffee_shot_store_shot_detail(&store, "shot-one", &record) == SQLITE_OK);
    CHECK(record.status == COFFEE_SHOT_COMPLETE);
    CHECK(record.identity.recipe_revision == 1);
    CHECK(record.recipe.revision == 1);
    CHECK(record.recipe.target_temperature_c == 94.0f &&
          record.recipe.pump_strength_percent == 47);
    CHECK(strcmp(record.recipe.name, "Morning Espresso") == 0);
    char detail_json[4096] = {};
    size_t detail_json_length = coffee_shot_json_shot_detail(
        &record, detail_json, sizeof(detail_json));
    CHECK(detail_json_length != 0);
    CHECK(strstr(detail_json, "\"recipe_revision\":1") != nullptr);
    CHECK(strstr(detail_json, "\"name\":\"Morning Espresso\"") != nullptr);
    CHECK(strstr(detail_json, "\"target_temperature_c\":94") != nullptr);
    CHECK(strstr(detail_json, "\"pump_strength_percent\":47") != nullptr);
    CHECK(coffee_shot_store_shot_detail(&store, "shot-two", &record) == SQLITE_OK);
    CHECK(record.status == COFFEE_SHOT_COMPLETE && record.identity.recipe_revision == 2);
    CHECK(record.recipe.target_temperature_c == 92.5f &&
          record.recipe.pump_strength_percent == 62);
    CHECK(strcmp(record.recipe.name, "Morning Espresso Revised") == 0);
    CHECK(coffee_shot_store_shot_detail(&store, "shot-late", &record) == SQLITE_OK);
    CHECK(record.status == COFFEE_SHOT_INCOMPLETE);
    CHECK((record.quality_flags & COFFEE_SHOT_QUALITY_LATE_OBSERVATION) != 0);

    coffee_shot_sample_page_t samples = {};
    CHECK(coffee_shot_store_sample_page(&store, "shot-late", 0, 4, &samples) == SQLITE_OK);
    CHECK(samples.count == 1 && samples.eof == 1);
    CHECK(samples.samples[0].temperature_valid && samples.samples[0].heat_valid == 0);
    CHECK(samples.samples[0].temperature_mean_c == 91.5f);
    CHECK(coffee_shot_store_sample_page(&store, "missing-shot", 0, 4,
        &samples) == SQLITE_NOTFOUND);
    CHECK(coffee_shot_store_shot_detail(&store, "shot-gap", &record) == SQLITE_OK);
    CHECK(record.status == COFFEE_SHOT_INCOMPLETE);
    CHECK((record.quality_flags & COFFEE_SHOT_QUALITY_SEQUENCE_GAP) != 0);
    CHECK(coffee_shot_store_shot_detail(&store, "shot-lost", &record) ==
        SQLITE_NOTFOUND);

    coffee_shot_event_t start_all_unknown = start_event(
        "shot-all-unknown", recipe.id, 2, 5500000);
    CHECK(coffee_shot_store_apply_event(&store, &start_all_unknown) == SQLITE_OK);
    coffee_shot_event_t all_unknown_sample = sample_event(&start_all_unknown.start,
        2, 0, 5500000, 6040000, 5, 90.0f, 75.0f);
    CHECK(coffee_shot_store_apply_event(&store, &all_unknown_sample) == SQLITE_OK);
    all_unknown_sample.sequence = 3;
    all_unknown_sample.sample_index = 1;
    all_unknown_sample.interval_start_us = 6040000;
    all_unknown_sample.interval_end_us = 6580000;
    all_unknown_sample.event_at_us = 6580000;
    CHECK(coffee_shot_store_apply_event(&store, &all_unknown_sample) == SQLITE_OK);
    coffee_shot_event_t all_unknown_quality = {};
    all_unknown_quality.type = COFFEE_SHOT_EVENT_QUALITY;
    all_unknown_quality.sequence = 4;
    all_unknown_quality.event_at_us = 6000000;
    all_unknown_quality.start = start_all_unknown.start;
    all_unknown_quality.quality_flags = COFFEE_SHOT_QUALITY_HEAT_LOSS |
        COFFEE_SHOT_QUALITY_HEAT_UNKNOWN_ALL;
    CHECK(coffee_shot_store_apply_event(&store, &all_unknown_quality) == SQLITE_OK);
    const coffee_shot_event_t after_correction = sample_event(
        &start_all_unknown.start, 5, 2, 6580000, 7120000, 5, 90.0f, 65.0f);
    CHECK(coffee_shot_store_apply_event(&store, &after_correction) == SQLITE_OK);
    coffee_shot_event_t all_unknown_stop = terminal_event(
        &start_all_unknown.start, 6, 10500000, COFFEE_SHOT_COMPLETE);
    CHECK(coffee_shot_store_apply_event(&store, &all_unknown_stop) == SQLITE_OK);
    CHECK(coffee_shot_store_sample_page(&store, "shot-all-unknown", 0, 4,
        &samples) == SQLITE_OK);
    CHECK(samples.count == 3 && !samples.samples[0].heat_valid &&
          !samples.samples[1].heat_valid && samples.samples[2].heat_valid &&
          samples.samples[2].heater_percent == 65.0f);

    coffee_shot_recipe_page_t recipes = {};
    CHECK(coffee_shot_store_recipe_page(&store, 0, 1, false, &recipes) == SQLITE_OK);
    CHECK(recipes.count == 1 && recipes.eof == 0 && recipes.next_offset == 1);
    CHECK(strcmp(recipes.recipes[0].id, "espresso-a") == 0 &&
          recipes.recipes[0].target_temperature_c == 92.5f &&
          recipes.recipes[0].pump_strength_percent == 62);
    CHECK(coffee_shot_store_recipe_page(&store, 0,
        COFFEE_RECIPE_PAGE_MAX + 1, false, &recipes) == SQLITE_RANGE);
    coffee_shot_page_t shots = {};
    CHECK(coffee_shot_store_shot_page(&store, 0, 2, &shots) == SQLITE_OK);
    CHECK(shots.count == 2 && shots.eof == 0);
    const uint32_t shot_count = shots.total_count;
    CHECK(shot_count > shots.count);
    CHECK(coffee_shot_store_shot_page(&store, shot_count, 2, &shots) == SQLITE_OK);
    CHECK(shots.count == 0 && shots.eof && shots.total_count == shot_count);

    coffee_shot_page_t summary_page = {};
    summary_page.count = 2;
    summary_page.total_count = 18;
    summary_page.next_offset = 2;
    summary_page.eof = 1;
    snprintf(summary_page.shots[0].identity.id,
             sizeof(summary_page.shots[0].identity.id), "dated-summary");
    summary_page.shots[0].identity.recipe_revision = 1;
    summary_page.shots[0].start_monotonic_us = 100;
    summary_page.shots[0].has_start_utc = 1;
    summary_page.shots[0].start_utc_us = 1760000000000000LL;
    summary_page.shots[0].status = COFFEE_SHOT_COMPLETE;
    snprintf(summary_page.shots[1].identity.id,
             sizeof(summary_page.shots[1].identity.id), "undated-summary");
    summary_page.shots[1].identity.recipe_revision = 1;
    summary_page.shots[1].start_monotonic_us = 200;
    summary_page.shots[1].status = COFFEE_SHOT_INCOMPLETE;
    char summary_json[1024] = {};
    const size_t summary_json_length = coffee_shot_json_shot_page(
        &summary_page, 0, summary_json, sizeof(summary_json));
    CHECK(summary_json_length != 0);
    CHECK(strstr(summary_json, "\"total_count\":18") != nullptr);
    const char *dated_summary = strstr(summary_json,
                                       "\"id\":\"dated-summary\"");
    const char *undated_summary = strstr(summary_json,
                                         "\"id\":\"undated-summary\"");
    CHECK(dated_summary != nullptr && undated_summary != nullptr &&
          dated_summary < undated_summary);
    const char *dated_utc = strstr(dated_summary,
                                   "\"start_utc_us\":1760000000000000");
    CHECK(dated_utc != nullptr && dated_utc < undated_summary);
    CHECK(strstr(undated_summary, "\"start_utc_us\":null") != nullptr);

    CHECK(coffee_shot_store_sample_page(&store, "shot-one", 0,
        COFFEE_SHOT_RECORDING_COLUMNS_PAGE_MAX + 1,
        &samples) == SQLITE_RANGE);

    CHECK(coffee_shot_store_recipe_archive(&store, recipe.id, 1) ==
          SQLITE_CONSTRAINT);
    CHECK(coffee_shot_store_recipe_archive(&store, recipe.id, 2) == SQLITE_OK);
    CHECK(coffee_shot_store_selected_recipe(&store, &selected) == SQLITE_OK);
    CHECK(strcmp(selected.id, "unspecified") == 0);
    CHECK(coffee_shot_store_shot_detail(&store, "shot-two", &record) == SQLITE_OK);
    CHECK(record.identity.recipe_revision == 2 && record.recipe.archived == 1);

    coffee_shot_event_t start_active = start_event("shot-active", "unspecified", 1, 6000000);
    CHECK(coffee_shot_store_apply_event(&store, &start_active) == SQLITE_OK);
    coffee_shot_event_t sample_active = sample_event(&start_active.start, 2, 0,
        6000000, 11400000, 5, 94.0f, 75.0f);
    CHECK(coffee_shot_store_apply_event(&store, &sample_active) == SQLITE_OK);
    coffee_shot_event_t failed_active_sample = sample_event(
        &start_active.start, 3, 1, 11400000, 11940000, 5, 94.1f, 70.0f);
    rc = coffee_shot_store_apply_event(&store, &failed_active_sample);
    CHECK(rc == SQLITE_OK);
    coffee_sqlite_vfs_fail_next(COFFEE_SQLITE_VFS_FAIL_SYNC);
    coffee_shot_event_t active_terminal = terminal_event(&start_active.start,
        4, 12000000, COFFEE_SHOT_COMPLETE);
    rc = coffee_shot_store_apply_event(&store, &active_terminal);
    CHECK((rc & 0xff) == SQLITE_IOERR);
    CHECK(store.ready == 0 && coffee_shot_store_test_db(&store) == nullptr);
    CHECK(coffee_shot_store_open(&store, path) == SQLITE_OK);
    coffee_shot_sample_page_t active_samples = {};
    CHECK(coffee_shot_store_sample_page(&store, "shot-active", 0, 4,
        &active_samples) == SQLITE_NOTFOUND);
    CHECK(coffee_shot_store_shot_detail(&store, "shot-active", &record) ==
        SQLITE_NOTFOUND);

    coffee_shot_event_t start_missing_temperature = start_event(
        "shot-temperature-missing", "unspecified", 1, 6700000);
    CHECK(coffee_shot_store_apply_event(&store,
        &start_missing_temperature) == SQLITE_OK);
    coffee_shot_event_t missing_temperature = sample_event(
        &start_missing_temperature.start, 2, 0, 6700000, 12100000,
        5, 94.0f, 50.0f);
    missing_temperature.temperature_valid = 0;
    missing_temperature.temperature_observations = 0;
    missing_temperature.heat_valid = 0;
    missing_temperature.heater_observations = 0;
    missing_temperature.quality_flags = COFFEE_SHOT_QUALITY_TEMPERATURE_MISSING;
    CHECK(coffee_shot_store_apply_event(&store, &missing_temperature) == SQLITE_OK);
    coffee_shot_event_t missing_terminal = terminal_event(
        &start_missing_temperature.start, 3, 12100000,
        COFFEE_SHOT_INCOMPLETE);
    CHECK(coffee_shot_store_apply_event(&store, &missing_terminal) == SQLITE_OK);
    CHECK(coffee_shot_store_sample_page(&store, "shot-temperature-missing",
        0, 4, &samples) == SQLITE_OK && samples.count == 1 &&
        !samples.samples[0].temperature_valid &&
        !samples.samples[0].display_offset_valid &&
        !samples.samples[0].pump_strength_percent_valid);
    char missing_json[1024] = {};
    const size_t missing_json_length = coffee_shot_json_sample_page(
        &samples, 0, missing_json, sizeof(missing_json));
    CHECK(missing_json_length != 0 &&
          strstr(missing_json, "\"temperature_mean_c\":null") != nullptr &&
          strstr(missing_json, "\"display_offset_c\":null") != nullptr &&
          strstr(missing_json, "\"pump_strength_percent\":null") != nullptr);

    coffee_shot_event_t start_pump_request = start_event(
        "shot-pump-request", "unspecified", 1, 13000000);
    CHECK(coffee_shot_store_apply_event(&store, &start_pump_request) == SQLITE_OK);
    const uint8_t requested_pump_values[] = {100, 43, 0};
    for (uint16_t index = 0; index < sizeof(requested_pump_values); ++index) {
        const uint64_t interval_start = 13000000ULL + index * 5400000ULL;
        coffee_shot_event_t requested_sample = sample_event(
            &start_pump_request.start, index + 2, index, interval_start,
            interval_start + 5400000ULL, 5, 93.0f, 50.0f);
        requested_sample.pump_strength_percent_valid = 1;
        requested_sample.pump_strength_percent = requested_pump_values[index];
        CHECK(coffee_shot_store_apply_event(&store, &requested_sample) == SQLITE_OK);
    }
    coffee_shot_event_t pump_request_terminal = terminal_event(
        &start_pump_request.start, 5, 29200000, COFFEE_SHOT_COMPLETE);
    CHECK(coffee_shot_store_apply_event(&store,
        &pump_request_terminal) == SQLITE_OK);
    CHECK(coffee_shot_store_sample_page(&store, "shot-pump-request", 0, 4,
        &samples) == SQLITE_OK && samples.count == 3 && samples.eof);
    for (uint16_t index = 0; index < 3; ++index) {
        CHECK(samples.samples[index].pump_strength_percent_valid &&
              samples.samples[index].pump_strength_percent ==
                  requested_pump_values[index]);
    }
    char pump_request_json[2048] = {};
    const size_t pump_request_json_length = coffee_shot_json_sample_page(
        &samples, 0, pump_request_json, sizeof(pump_request_json));
    CHECK(pump_request_json_length != 0 &&
          strstr(pump_request_json, "\"pump_strength_percent\":100") != nullptr &&
          strstr(pump_request_json, "\"pump_strength_percent\":43") != nullptr &&
          strstr(pump_request_json, "\"pump_strength_percent\":0") != nullptr &&
          strstr(pump_request_json, "acknowledged") == nullptr &&
          strstr(pump_request_json, "reported") == nullptr);

    coffee_shot_event_t start_write = start_event("shot-write", "unspecified", 1, 7000000);
    CHECK(coffee_shot_store_apply_event(&store, &start_write) == SQLITE_OK);
    coffee_shot_event_t write_sample = sample_event(&start_write.start, 2, 0,
        7000000, 12400000, 5, 93.0f, 60.0f);
    CHECK(coffee_shot_store_apply_event(&store, &write_sample) == SQLITE_OK);
    coffee_shot_event_t failed_write_sample = sample_event(&start_write.start,
        3, 1, 12400000, 12940000, 5, 93.1f, 55.0f);
    rc = coffee_shot_store_apply_event(&store, &failed_write_sample);
    CHECK(rc == SQLITE_OK);
    coffee_sqlite_vfs_fail_next(COFFEE_SQLITE_VFS_FAIL_WRITE);
    coffee_shot_event_t write_terminal = terminal_event(&start_write.start,
        4, 13000000, COFFEE_SHOT_COMPLETE);
    rc = coffee_shot_store_apply_event(&store, &write_terminal);
    CHECK((rc & 0xff) == SQLITE_IOERR);
    CHECK(store.ready == 0 && coffee_shot_store_test_db(&store) == nullptr);
    CHECK(coffee_shot_store_open(&store, path) == SQLITE_OK);
    CHECK(coffee_shot_store_sample_page(&store, "shot-write", 0, 4,
        &active_samples) == SQLITE_NOTFOUND);
    CHECK(coffee_shot_store_shot_detail(&store, "shot-write", &record) ==
        SQLITE_NOTFOUND);

    // Reopen an existing v24 recording without diagnostics. Its original
    // fault stays visible, with no driver operation or error invented.
    CHECK(sqlite3_exec(static_cast<sqlite3 *>(coffee_shot_store_test_db(&store)),
        "ALTER TABLE shot_pressure_events DROP COLUMN i2c_operation;"
        "ALTER TABLE shot_pressure_events DROP COLUMN i2c_error_code;",
        nullptr, nullptr, nullptr) == SQLITE_OK);
    coffee_shot_store_close(&store);
    CHECK(coffee_shot_store_open(&store, path) == SQLITE_OK);
    CHECK(coffee_shot_store_pressure_event_page(&store, "shot-one", 1, 1,
        &pressure_page) == SQLITE_OK && pressure_page.count == 1 &&
        pressure_page.events[0].event.reason == COFFEE_PRESSURE_REASON_I2C_ERROR);
    CHECK(coffee_shot_json_pressure_event_page_bounded(&pressure_page, 1,
        pressure_json, sizeof(pressure_json), &pressure_next, &pressure_eof) != 0 &&
        strstr(pressure_json, "\"i2c_operation\":null") != nullptr &&
        strstr(pressure_json, "\"i2c_error_code\":null") != nullptr);

    coffee_shot_store_close(&store);
    unsigned char original_header[100] = {};
    size_t original_length = 0;
    CHECK(read_file(path, original_header, sizeof(original_header),
                    &original_length) == 0 && original_length >= 100);
    int fd = open(path, O_RDWR);
    CHECK(fd >= 0);
    const unsigned char future_version[4] = {0, 0, 0, 99};
    CHECK(lseek(fd, 60, SEEK_SET) == 60);
    CHECK(write(fd, future_version, sizeof(future_version)) == sizeof(future_version));
    close(fd);
    unsigned char newer_header[100] = {};
    size_t newer_length = 0;
    CHECK(read_file(path, newer_header, sizeof(newer_header), &newer_length) == 0);
    CHECK(coffee_shot_store_open(&store, path) == SQLITE_SCHEMA);
    unsigned char after_reject[100] = {};
    size_t after_reject_length = 0;
    CHECK(read_file(path, after_reject, sizeof(after_reject),
                    &after_reject_length) == 0);
    CHECK(after_reject_length == newer_length &&
          memcmp(after_reject, newer_header, newer_length) == 0);

    char empty_path[256] = {};
    snprintf(empty_path, sizeof(empty_path), "%s/empty.sqlite3", directory);
    fd = open(empty_path, O_CREAT | O_WRONLY, 0600);
    CHECK(fd >= 0 && close(fd) == 0);
    CHECK(coffee_shot_store_open(&store, empty_path) == SQLITE_CORRUPT);
    struct stat empty_info = {};
    CHECK(stat(empty_path, &empty_info) == 0 && empty_info.st_size == 0);

    char migration_path[256] = {};
    snprintf(migration_path, sizeof(migration_path),
             "%s/migration-retry.sqlite3", directory);
    coffee_sqlite_vfs_fail_next(COFFEE_SQLITE_VFS_FAIL_SYNC);
    CHECK(coffee_shot_store_open(&store, migration_path) != SQLITE_OK);
    CHECK(store.ready == 0);
    struct stat migration_info = {};
    CHECK(stat(migration_path, &migration_info) == 0 && migration_info.st_size == 0);
    CHECK(coffee_shot_store_open(&store, migration_path) == SQLITE_CORRUPT);
    CHECK(stat(migration_path, &migration_info) == 0 && migration_info.st_size == 0);

    char corrupt_path[256] = {};
    snprintf(corrupt_path, sizeof(corrupt_path), "%s/corrupt.sqlite3", directory);
    const unsigned char corrupt_bytes[] = "not a sqlite database";
    fd = open(corrupt_path, O_CREAT | O_WRONLY, 0600);
    CHECK(fd >= 0);
    CHECK(write(fd, corrupt_bytes, sizeof(corrupt_bytes)) == sizeof(corrupt_bytes));
    close(fd);
    CHECK(coffee_shot_store_open(&store, corrupt_path) != SQLITE_OK);
    unsigned char corrupt_after[64] = {};
    size_t corrupt_length = 0;
    CHECK(read_file(corrupt_path, corrupt_after, sizeof(corrupt_after),
                    &corrupt_length) == 0);
    CHECK(corrupt_length == sizeof(corrupt_bytes) &&
          memcmp(corrupt_bytes, corrupt_after, corrupt_length) == 0);

    unlink(path);

    char hot_path[256] = {};
    snprintf(hot_path, sizeof(hot_path), "%s/hot.sqlite3", directory);
    coffee_shot_store_t hot_store = {};
    CHECK(coffee_shot_store_open(&hot_store, hot_path) == SQLITE_OK);
    coffee_shot_recipe_input_t recovery_recipe = {};
    snprintf(recovery_recipe.id, sizeof(recovery_recipe.id), "recovery");
    snprintf(recovery_recipe.name, sizeof(recovery_recipe.name), "Committed name");
    snprintf(recovery_recipe.coffee_kind, sizeof(recovery_recipe.coffee_kind), "espresso");
    snprintf(recovery_recipe.coffee_beans, sizeof(recovery_recipe.coffee_beans), "Recovery beans");
    recovery_recipe.coffee_weight_g = 18.0f;
    recovery_recipe.grind_number = 8;
    recovery_recipe.grind_letter = 'D';
    recovery_recipe.target_time_s = 28.0f;
    recovery_recipe.target_output_g = 36.0f;
    recovery_recipe.pump_strength_percent = 100;
    coffee_shot_recipe_t recovery_saved = {};
    CHECK(coffee_shot_store_recipe_create(&hot_store, &recovery_recipe,
        &recovery_saved) == SQLITE_OK);
    coffee_shot_event_t hot_start = start_event(
        "hot-active", "recovery", 1, 8000000);
    CHECK(coffee_shot_store_apply_event(&hot_store, &hot_start) == SQLITE_OK);
    coffee_shot_event_t hot_sample = sample_event(&hot_start.start, 2, 0,
        8000000, 13400000, 5, 94.5f, 60.0f);
    hot_sample.display_offset_mean_c = 10.0f;
    CHECK(coffee_shot_store_apply_event(&hot_store, &hot_sample) == SQLITE_OK);
    coffee_shot_event_t hot_scale = {};
    hot_scale.type = COFFEE_SHOT_EVENT_SCALE;
    hot_scale.sequence = 3;
    hot_scale.event_at_us = 8200000;
    hot_scale.start = hot_start.start;
    hot_scale.scale.kind = COFFEE_SHOT_SCALE_SAMPLE;
    hot_scale.scale.address_type = 1;
    const uint8_t hot_address[6] = { 9, 8, 7, 6, 5, 4 };
    memcpy(hot_scale.scale.address, hot_address, sizeof(hot_address));
    hot_scale.scale.generation = 3;
    hot_scale.scale.scale_sequence = 1;
    hot_scale.scale.received_us = hot_scale.event_at_us;
    hot_scale.scale.weight_cg = 1234;
    hot_scale.scale.filtered_weight_cg = 1200;
    hot_scale.scale.reported_flow_cg_s = 12;
    hot_scale.scale.scale_timer_ms = 8200;
    hot_scale.scale.display_unit_code = 1;
    hot_scale.scale.battery_percent = 75;
    hot_scale.scale.smoothing = 1;
    hot_scale.scale.raw_byte_18 = 0x42;
    CHECK(coffee_shot_store_apply_event(&hot_store, &hot_scale) == SQLITE_OK);
    coffee_shot_store_close(&hot_store);

    const pid_t child = fork();
    CHECK(child >= 0);
    if (child == 0) {
        coffee_shot_store_t crash_store = {};
        if (coffee_shot_store_open(&crash_store, hot_path) != SQLITE_OK)
            _exit(41);
        sqlite3 *connection = static_cast<sqlite3 *>(coffee_shot_store_test_db(&crash_store));
        char *detail = nullptr;
        int child_rc = sqlite3_exec(connection,
            "BEGIN IMMEDIATE; UPDATE recipes SET archived=1 WHERE id='recovery';",
            nullptr, nullptr, &detail);
        sqlite3_free(detail);
        if (child_rc != SQLITE_OK || sqlite3_db_cacheflush(connection) != SQLITE_OK)
            _exit(42);
        char child_journal[272] = {};
        snprintf(child_journal, sizeof(child_journal), "%s-journal", hot_path);
        struct stat child_info = {};
        if (stat(child_journal, &child_info) != 0 || child_info.st_size <= 0)
            _exit(43);
        _exit(0);  // Deliberately bypass SQLite close and transaction rollback.
    }
    int child_status = 0;
    CHECK(waitpid(child, &child_status, 0) == child);
    CHECK(WIFEXITED(child_status) && WEXITSTATUS(child_status) == 0);
    char hot_journal[272] = {};
    snprintf(hot_journal, sizeof(hot_journal), "%s-journal", hot_path);
    unsigned char hot_header[32] = {};
    size_t hot_header_length = 0;
    CHECK(read_file(hot_journal, hot_header, sizeof(hot_header),
                    &hot_header_length) == 0 && hot_header_length >= 8);
    CHECK(memcmp(hot_header, "\0\0\0\0\0\0\0\0", 8) != 0);
    CHECK(coffee_shot_store_open(&hot_store, hot_path) == SQLITE_OK);
    CHECK(coffee_shot_store_recipe_detail(&hot_store, "recovery", 1,
        &recovery_saved) == SQLITE_OK && recovery_saved.archived == 0 &&
        strcmp(recovery_saved.name, "Committed name") == 0);
    CHECK(coffee_shot_store_shot_detail(&hot_store, "hot-active", &record) ==
        SQLITE_NOTFOUND);
    CHECK(coffee_shot_store_sample_page(&hot_store, "hot-active", 0, 4,
        &samples) == SQLITE_NOTFOUND);
    coffee_shot_scale_page_t hot_scale_page = {};
    CHECK(coffee_shot_store_scale_event_page(&hot_store, "hot-active", 0, 16,
        &hot_scale_page) == SQLITE_NOTFOUND);
    struct stat recovered_journal_info = {};
    if (stat(hot_journal, &recovered_journal_info) == 0) {
        memset(hot_header, 0xff, sizeof(hot_header));
        CHECK(read_file(hot_journal, hot_header, sizeof(hot_header),
                        &hot_header_length) == 0 && hot_header_length >= 8);
        CHECK(memcmp(hot_header, "\0\0\0\0\0\0\0\0", 8) == 0);
    } else {
        CHECK(errno == ENOENT);
    }
    coffee_shot_store_close(&hot_store);

    char version_one_path[256] = {};
    snprintf(version_one_path, sizeof(version_one_path), "%s/version-one.sqlite3", directory);
    const int version_one_open = coffee_shot_store_open(&hot_store,
                                                         version_one_path);
    if (version_one_open != SQLITE_OK)
        fprintf(stderr, "version-one migration rc=%d error=%s\n",
                version_one_open, hot_store.error);
    CHECK(version_one_open == SQLITE_OK);
    coffee_shot_recipe_input_t old_recipe = {};
    snprintf(old_recipe.id, sizeof(old_recipe.id), "legacy-v1-recipe");
    snprintf(old_recipe.name, sizeof(old_recipe.name), "Legacy v1 recipe");
    snprintf(old_recipe.coffee_kind, sizeof(old_recipe.coffee_kind), "espresso");
    snprintf(old_recipe.coffee_beans, sizeof(old_recipe.coffee_beans), "Old beans");
    old_recipe.coffee_weight_g = 18.0f;
    old_recipe.grind_number = 9;
    old_recipe.grind_letter = 'E';
    old_recipe.target_time_s = 28.0f;
    old_recipe.target_output_g = 36.0f;
    old_recipe.pump_strength_percent = 40;
    coffee_shot_recipe_t old_recipe_saved = {};
    CHECK(coffee_shot_store_recipe_create(&hot_store, &old_recipe,
        &old_recipe_saved) == SQLITE_OK &&
        old_recipe_saved.pump_strength_percent == 40);
    coffee_shot_event_t v1_start = start_event(
        "version-one-shot", old_recipe.id, 1, 9000000);
    CHECK(coffee_shot_store_apply_event(&hot_store, &v1_start) == SQLITE_OK);
    coffee_shot_event_t v1_sample = sample_event(&v1_start.start, 2, 0,
        9000000, 14400000, 5, 92.0f, 40.0f);
    v1_sample.display_offset_mean_c = 10.0f;
    CHECK(coffee_shot_store_apply_event(&hot_store, &v1_sample) == SQLITE_OK);
    coffee_shot_event_t v1_terminal = terminal_event(&v1_start.start, 3,
        15000000, COFFEE_SHOT_COMPLETE);
    CHECK(coffee_shot_store_apply_event(&hot_store, &v1_terminal) == SQLITE_OK);
    CHECK(sqlite3_exec(static_cast<sqlite3 *>(coffee_shot_store_test_db(&hot_store)),
        "DROP INDEX shot_pressure_events_by_time;"
        "DROP TABLE shot_flow_debug_events;"
        "DROP TABLE shot_pressure_events;"
        "DROP INDEX shot_scale_events_by_time;"
        "DROP TABLE shot_scale_events;"
        "ALTER TABLE shots DROP COLUMN admission_monotonic_us;"
        "ALTER TABLE shots DROP COLUMN requested_monotonic_us;"
        "ALTER TABLE shots DROP COLUMN cup_duration_us;"
        "ALTER TABLE shots DROP COLUMN final_yield_cg;"
        "ALTER TABLE shots DROP COLUMN last_weight_delta_cg;"
        "ALTER TABLE shots DROP COLUMN scale_tail_end_us;"
        "ALTER TABLE shots DROP COLUMN cup_onset_us;"
        "ALTER TABLE shots DROP COLUMN scale_baseline_end_us;"
        "ALTER TABLE shots DROP COLUMN scale_baseline_start_us;"
        "ALTER TABLE shots DROP COLUMN scale_baseline_weight_cg;"
        "ALTER TABLE shots DROP COLUMN scale_policy_revision;"
        "ALTER TABLE shots DROP COLUMN scale_quality_flags;"
        "ALTER TABLE shots DROP COLUMN scale_tail_reason;"
        "ALTER TABLE shot_samples DROP COLUMN temperature_display_offset_c;"
        "ALTER TABLE shot_samples DROP COLUMN pump_strength_percent;"
        "ALTER TABLE recipe_revisions DROP COLUMN target_temperature_c;"
        "ALTER TABLE recipe_revisions DROP COLUMN pump_strength_percent;"
        "ALTER TABLE shots DROP COLUMN bloom_start_us;"
        "ALTER TABLE shots DROP COLUMN bloom_end_us;"
        "ALTER TABLE shots DROP COLUMN normal_brew_start_us;"
        "ALTER TABLE shots DROP COLUMN preinfusion_failure_reason;"
        "ALTER TABLE shots DROP COLUMN preinfusion_stop_request_failed;"
        "ALTER TABLE recipe_revisions DROP COLUMN preinfusion_enabled;"
        "ALTER TABLE recipe_revisions DROP COLUMN preinfusion_start_percent;"
        "ALTER TABLE recipe_revisions DROP COLUMN preinfusion_target_pressure_mbar;"
        "ALTER TABLE recipe_revisions DROP COLUMN bloom_duration_s;"
        "DROP INDEX shot_thermal_samples_by_time;"
        "DROP TABLE shot_thermal_samples;"
        DROP_THERMAL_MODEL_COLUMNS
        DROP_RECIPE_PROFILE_COLUMNS
        "PRAGMA user_version=1;", nullptr, nullptr, nullptr) == SQLITE_OK);
    coffee_shot_store_close(&hot_store);
    const int v1_reopen_rc =
        coffee_shot_store_open(&hot_store, version_one_path);
    if (v1_reopen_rc != SQLITE_OK)
        fprintf(stderr, "version-one migration open: %d %s\n",
                v1_reopen_rc, hot_store.error);
    CHECK(v1_reopen_rc == SQLITE_OK);
    CHECK(coffee_shot_store_shot_detail(&hot_store, "version-one-shot",
        &record) == SQLITE_OK && record.status == COFFEE_SHOT_COMPLETE &&
        record.has_end && record.end_monotonic_us == 15000000 &&
        record.scale_quality_flags == 0 &&
        !record.has_scale_baseline && !record.has_cup_onset &&
        record.recipe.pump_strength_percent == 100 &&
        record.recipe.preinfusion_enabled == 0 &&
        record.recipe.preinfusion_start_percent == 30 &&
        record.recipe.preinfusion_target_pressure_mbar == 3000 &&
        record.recipe.bloom_duration_s == 5.0f &&
        record.recipe.pressurized_bloom_duration_s == 0.0f &&
        !record.preinfusion.has_bloom_start_us &&
        !record.preinfusion.has_bloom_end_us &&
        !record.preinfusion.has_normal_brew_start_us &&
        record.preinfusion.failure_reason ==
            COFFEE_SHOT_PREINFUSION_FAILURE_NONE &&
        !record.preinfusion.stop_request_failed &&
        !record.has_scale_tail_end && !record.has_final_yield);
    CHECK(coffee_shot_store_sample_page(&hot_store, "version-one-shot", 0, 4,
        &samples) == SQLITE_OK && samples.count == 1 &&
        samples.samples[0].temperature_valid &&
        !samples.samples[0].display_offset_valid &&
        !samples.samples[0].pump_strength_percent_valid &&
        samples.samples[0].temperature_mean_c == 92.0f);
    coffee_shot_store_close(&hot_store);

    char version_two_path[256] = {};
    snprintf(version_two_path, sizeof(version_two_path), "%s/version-two.sqlite3", directory);
    CHECK(coffee_shot_store_open(&hot_store, version_two_path) == SQLITE_OK);
    coffee_shot_event_t v2_start = start_event(
        "version-two-shot", "unspecified", 1, 10000000);
    CHECK(coffee_shot_store_apply_event(&hot_store, &v2_start) == SQLITE_OK);
    coffee_shot_event_t v2_sample = sample_event(&v2_start.start, 2, 0,
        10000000, 15400000, 5, 93.0f, 35.0f);
    v2_sample.display_offset_mean_c = 10.0f;
    CHECK(coffee_shot_store_apply_event(&hot_store, &v2_sample) == SQLITE_OK);
    coffee_shot_event_t v2_stop = terminal_event(&v2_start.start, 3,
        15400000, COFFEE_SHOT_COMPLETE);
    CHECK(coffee_shot_store_apply_event(&hot_store, &v2_stop) == SQLITE_OK);
    CHECK(sqlite3_exec(static_cast<sqlite3 *>(coffee_shot_store_test_db(&hot_store)),
        "DROP INDEX shot_pressure_events_by_time;"
        "DROP TABLE shot_flow_debug_events;"
        "DROP TABLE shot_pressure_events;"
        "DROP INDEX shot_scale_events_by_time;"
        "DROP TABLE shot_scale_events;"
        "ALTER TABLE shots DROP COLUMN admission_monotonic_us;"
        "ALTER TABLE shots DROP COLUMN requested_monotonic_us;"
        "ALTER TABLE shots DROP COLUMN cup_duration_us;"
        "ALTER TABLE shots DROP COLUMN final_yield_cg;"
        "ALTER TABLE shots DROP COLUMN last_weight_delta_cg;"
        "ALTER TABLE shots DROP COLUMN scale_tail_end_us;"
        "ALTER TABLE shots DROP COLUMN cup_onset_us;"
        "ALTER TABLE shots DROP COLUMN scale_baseline_end_us;"
        "ALTER TABLE shots DROP COLUMN scale_baseline_start_us;"
        "ALTER TABLE shots DROP COLUMN scale_baseline_weight_cg;"
        "ALTER TABLE shots DROP COLUMN scale_policy_revision;"
        "ALTER TABLE shots DROP COLUMN scale_quality_flags;"
        "ALTER TABLE shots DROP COLUMN scale_tail_reason;"
        "ALTER TABLE shot_samples DROP COLUMN pump_strength_percent;"
        "ALTER TABLE recipe_revisions DROP COLUMN target_temperature_c;"
        "ALTER TABLE recipe_revisions DROP COLUMN pump_strength_percent;"
        "ALTER TABLE shots DROP COLUMN bloom_start_us;"
        "ALTER TABLE shots DROP COLUMN bloom_end_us;"
        "ALTER TABLE shots DROP COLUMN normal_brew_start_us;"
        "ALTER TABLE shots DROP COLUMN preinfusion_failure_reason;"
        "ALTER TABLE shots DROP COLUMN preinfusion_stop_request_failed;"
        "ALTER TABLE recipe_revisions DROP COLUMN preinfusion_enabled;"
        "ALTER TABLE recipe_revisions DROP COLUMN preinfusion_start_percent;"
        "ALTER TABLE recipe_revisions DROP COLUMN preinfusion_target_pressure_mbar;"
        "ALTER TABLE recipe_revisions DROP COLUMN bloom_duration_s;"
        "DROP INDEX shot_thermal_samples_by_time;"
        "DROP TABLE shot_thermal_samples;"
        DROP_THERMAL_MODEL_COLUMNS
        DROP_RECIPE_PROFILE_COLUMNS
        "PRAGMA user_version=2;", nullptr, nullptr, nullptr) == SQLITE_OK);
    coffee_shot_store_close(&hot_store);
    CHECK(coffee_shot_store_open(&hot_store, version_two_path) == SQLITE_OK);
    CHECK(coffee_shot_store_shot_detail(&hot_store, "version-two-shot",
        &record) == SQLITE_OK && record.status == COFFEE_SHOT_COMPLETE &&
        record.has_end && record.end_monotonic_us == 15400000 &&
        record.scale_quality_flags == 0 && !record.has_scale_policy_revision &&
        !record.has_scale_baseline && !record.has_cup_onset &&
        !record.has_scale_tail_end && !record.has_last_weight_delta &&
        !record.has_final_yield && !record.has_cup_duration);
    CHECK(coffee_shot_store_sample_page(&hot_store, "version-two-shot", 0, 4,
        &samples) == SQLITE_OK && samples.count == 1 &&
        !samples.samples[0].pump_strength_percent_valid &&
        samples.samples[0].temperature_mean_c == 93.0f);
    coffee_shot_scale_page_t scale_page_v2 = {};
    CHECK(coffee_shot_store_scale_event_page(&hot_store, "version-two-shot",
        0, COFFEE_SHOT_SCALE_EVENT_PAGE_MAX, &scale_page_v2) == SQLITE_OK &&
        scale_page_v2.count == 0 && scale_page_v2.eof);
    CHECK(sqlite3_exec(static_cast<sqlite3 *>(coffee_shot_store_test_db(&hot_store)),
        "UPDATE recipe_revisions SET name='changed' WHERE recipe_id='unspecified'",
        nullptr, nullptr, nullptr) != SQLITE_OK);
    coffee_shot_store_close(&hot_store);

    char version_three_path[256] = {};
    snprintf(version_three_path, sizeof(version_three_path), "%s/version-three.sqlite3", directory);
    CHECK(coffee_shot_store_open(&hot_store, version_three_path) == SQLITE_OK);
    coffee_shot_event_t v3_start = start_event(
        "version-three-shot", "unspecified", 1, 11000000);
    CHECK(coffee_shot_store_apply_event(&hot_store, &v3_start) == SQLITE_OK);
    coffee_shot_event_t v3_sample = sample_event(&v3_start.start, 2, 0,
        11000000, 16400000, 5, 93.0f, 40.0f);
    CHECK(coffee_shot_store_apply_event(&hot_store, &v3_sample) == SQLITE_OK);
    coffee_shot_event_t v3_scale = {};
    v3_scale.type = COFFEE_SHOT_EVENT_SCALE;
    v3_scale.sequence = 3;
    v3_scale.event_at_us = 11000000;
    v3_scale.start = v3_start.start;
    v3_scale.scale.kind = COFFEE_SHOT_SCALE_SAMPLE;
    v3_scale.scale.address_type = 1;
    v3_scale.scale.address[5] = 9;
    v3_scale.scale.generation = 4;
    v3_scale.scale.scale_sequence = 7;
    v3_scale.scale.received_us = 11000000;
    v3_scale.scale.weight_cg = 456;
    v3_scale.scale.filtered_weight_cg = 400;
    v3_scale.scale.reported_flow_cg_s = 12;
    v3_scale.scale.scale_timer_ms = 1000;
    v3_scale.scale.display_unit_code = 1;
    v3_scale.scale.battery_percent = 70;
    v3_scale.scale.smoothing = 1;
    v3_scale.scale.raw_byte_18 = 0x18;
    CHECK(coffee_shot_store_apply_event(&hot_store, &v3_scale) == SQLITE_OK);
    coffee_shot_event_t v3_terminal = terminal_event(&v3_start.start, 4,
        16500000, COFFEE_SHOT_COMPLETE);
    CHECK(coffee_shot_store_apply_event(&hot_store, &v3_terminal) == SQLITE_OK);
    CHECK(sqlite3_exec(static_cast<sqlite3 *>(coffee_shot_store_test_db(&hot_store)),
        "DROP INDEX shot_pressure_events_by_time;"
        "DROP TABLE shot_flow_debug_events;"
        "DROP TABLE shot_pressure_events;"
        "DROP INDEX shot_scale_events_by_time;"
        "ALTER TABLE shot_scale_events RENAME TO shot_scale_events_v4;"
        "CREATE TABLE shot_scale_events("
        "shot_id TEXT NOT NULL,event_sequence INTEGER NOT NULL CHECK(event_sequence>0),"
        "received_monotonic_us INTEGER NOT NULL CHECK(received_monotonic_us>=0),"
        "kind INTEGER NOT NULL CHECK(kind IN (1,2)),"
        "reason INTEGER NOT NULL DEFAULT 0 CHECK(reason BETWEEN 0 AND 14),"
        "address_type INTEGER NOT NULL CHECK(address_type IN (0,1)),"
        "address BLOB NOT NULL CHECK(length(address)=6),"
        "connection_generation INTEGER NOT NULL DEFAULT 0 CHECK(connection_generation>=0),"
        "scale_sequence INTEGER NOT NULL DEFAULT 0 CHECK(scale_sequence>=0),"
        "weight_cg INTEGER,filtered_weight_cg INTEGER,reported_flow_cg_s INTEGER,"
        "scale_timer_ms INTEGER,display_unit_code INTEGER,battery_percent INTEGER,"
        "smoothing INTEGER,raw_byte_18 INTEGER,count INTEGER NOT NULL DEFAULT 0,"
        "request_id INTEGER NOT NULL DEFAULT 0,detail_status INTEGER NOT NULL DEFAULT 0,"
        "quality_flags INTEGER NOT NULL DEFAULT 0,PRIMARY KEY(shot_id,event_sequence),"
        "FOREIGN KEY(shot_id) REFERENCES shots(id) ON UPDATE RESTRICT ON DELETE RESTRICT,"
        "CHECK((kind=1 AND reason=0 AND weight_cg IS NOT NULL AND "
        "filtered_weight_cg IS NOT NULL AND reported_flow_cg_s IS NOT NULL AND "
        "scale_timer_ms IS NOT NULL AND display_unit_code IS NOT NULL AND "
        "battery_percent BETWEEN 0 AND 100 AND smoothing IS NOT NULL AND "
        "raw_byte_18 IS NOT NULL) OR (kind=2 AND reason>0 AND "
        "weight_cg IS NULL AND filtered_weight_cg IS NULL AND "
        "reported_flow_cg_s IS NULL AND scale_timer_ms IS NULL AND "
        "display_unit_code IS NULL AND battery_percent IS NULL AND "
        "smoothing IS NULL AND raw_byte_18 IS NULL)));"
        "INSERT INTO shot_scale_events SELECT shot_id,event_sequence,"
        "received_monotonic_us,kind,reason,address_type,address,"
        "connection_generation,scale_sequence,weight_cg,filtered_weight_cg,"
        "reported_flow_cg_s,scale_timer_ms,display_unit_code,battery_percent,"
        "smoothing,raw_byte_18,count,request_id,detail_status,quality_flags "
        "FROM shot_scale_events_v4;"
        "DROP TABLE shot_scale_events_v4;"
        "ALTER TABLE shots DROP COLUMN admission_monotonic_us;"
        "ALTER TABLE shots DROP COLUMN requested_monotonic_us;"
        "ALTER TABLE shots DROP COLUMN scale_tail_reason;"
        "ALTER TABLE recipe_revisions DROP COLUMN target_temperature_c;"
        "ALTER TABLE recipe_revisions DROP COLUMN pump_strength_percent;"
        "ALTER TABLE shot_samples DROP COLUMN pump_strength_percent;"
        "ALTER TABLE shots DROP COLUMN bloom_start_us;"
        "ALTER TABLE shots DROP COLUMN bloom_end_us;"
        "ALTER TABLE shots DROP COLUMN normal_brew_start_us;"
        "ALTER TABLE shots DROP COLUMN preinfusion_failure_reason;"
        "ALTER TABLE shots DROP COLUMN preinfusion_stop_request_failed;"
        "ALTER TABLE recipe_revisions DROP COLUMN preinfusion_enabled;"
        "ALTER TABLE recipe_revisions DROP COLUMN preinfusion_start_percent;"
        "ALTER TABLE recipe_revisions DROP COLUMN preinfusion_target_pressure_mbar;"
        "ALTER TABLE recipe_revisions DROP COLUMN bloom_duration_s;"
        "DROP INDEX shot_thermal_samples_by_time;"
        "DROP TABLE shot_thermal_samples;"
        "CREATE INDEX shot_scale_events_by_time ON "
        "shot_scale_events(shot_id,received_monotonic_us,event_sequence);"
        DROP_THERMAL_MODEL_COLUMNS
        DROP_RECIPE_PROFILE_COLUMNS
        "PRAGMA user_version=3;", nullptr, nullptr, nullptr) == SQLITE_OK);
    coffee_shot_store_close(&hot_store);
    CHECK(coffee_shot_store_open(&hot_store, version_three_path) == SQLITE_OK);
    CHECK(coffee_shot_store_shot_detail(&hot_store, "version-three-shot",
        &record) == SQLITE_OK && record.status == COFFEE_SHOT_COMPLETE &&
        record.has_end && record.end_monotonic_us == 16500000 &&
        record.recipe.target_temperature_c == 0.0f &&
        !record.preinfusion.has_bloom_start_us &&
        !record.preinfusion.has_bloom_end_us &&
        !record.preinfusion.has_normal_brew_start_us &&
        record.preinfusion.failure_reason ==
            COFFEE_SHOT_PREINFUSION_FAILURE_NONE &&
        !record.preinfusion.stop_request_failed);
    coffee_shot_scale_page_t v3_scale_page = {};
    CHECK(coffee_shot_store_scale_event_page(&hot_store, "version-three-shot",
        0, 16, &v3_scale_page) == SQLITE_OK && v3_scale_page.count == 1 &&
        v3_scale_page.events[0].event.weight_cg == 456 &&
        v3_scale_page.events[0].event.received_us == 11000000 &&
        v3_scale_page.events[0].event.loss_first_us == 0 &&
        v3_scale_page.events[0].event.loss_last_us == 0);
    int migrated_version = 0;
    sqlite3_stmt *version_statement = nullptr;
    CHECK(sqlite3_prepare_v2(static_cast<sqlite3 *>(coffee_shot_store_test_db(&hot_store)),
        "PRAGMA user_version", -1, &version_statement, nullptr) == SQLITE_OK);
    CHECK(sqlite3_step(version_statement) == SQLITE_ROW);
    migrated_version = sqlite3_column_int(version_statement, 0);
    sqlite3_finalize(version_statement);
    CHECK(migrated_version == 24);
    CHECK(coffee_shot_store_sample_page(&hot_store, "version-three-shot", 0,
        4, &samples) == SQLITE_OK && samples.count == 1 &&
        !samples.samples[0].pump_strength_percent_valid);
    coffee_shot_store_close(&hot_store);
    CHECK(coffee_shot_store_open(&hot_store, version_three_path) == SQLITE_OK);
    CHECK(sqlite3_prepare_v2(static_cast<sqlite3 *>(coffee_shot_store_test_db(&hot_store)),
        "PRAGMA user_version", -1, &version_statement, nullptr) == SQLITE_OK);
    CHECK(sqlite3_step(version_statement) == SQLITE_ROW &&
          sqlite3_column_int(version_statement, 0) == 24);
    sqlite3_finalize(version_statement);
    CHECK(sqlite3_exec(static_cast<sqlite3 *>(coffee_shot_store_test_db(&hot_store)),
        "DROP TABLE shot_flow_debug_events;"
        "ALTER TABLE shots DROP COLUMN admission_monotonic_us;"
        "ALTER TABLE shots DROP COLUMN requested_monotonic_us;"
        "DROP INDEX shot_thermal_samples_by_time;"
        "DROP TABLE shot_thermal_samples;"
        DROP_THERMAL_MODEL_COLUMNS
        DROP_RECIPE_PROFILE_COLUMNS
        "PRAGMA user_version=12;",
        nullptr, nullptr, nullptr) == SQLITE_OK);
    coffee_shot_store_close(&hot_store);
    CHECK(coffee_shot_store_open(&hot_store, version_three_path) == SQLITE_OK);
    CHECK(coffee_shot_store_shot_detail(&hot_store, "version-three-shot",
        &record) == SQLITE_OK && record.has_end);
    coffee_pump_flow_debug_page_t migrated_debug_page = {};
    CHECK(coffee_shot_store_flow_debug_page(&hot_store, "version-three-shot",
        0, 4, &migrated_debug_page) == SQLITE_OK &&
        migrated_debug_page.count == 0 && migrated_debug_page.eof);
    CHECK(sqlite3_exec(static_cast<sqlite3 *>(coffee_shot_store_test_db(&hot_store)),
        "DROP TABLE shot_flow_debug_events;"
        "DROP INDEX shot_pressure_events_by_time;"
        "DROP TABLE shot_pressure_events;"
        "ALTER TABLE shots DROP COLUMN admission_monotonic_us;"
        "ALTER TABLE shots DROP COLUMN requested_monotonic_us;"
        "ALTER TABLE shot_samples DROP COLUMN pump_strength_percent;"
        "ALTER TABLE shots DROP COLUMN bloom_start_us;"
        "ALTER TABLE shots DROP COLUMN bloom_end_us;"
        "ALTER TABLE shots DROP COLUMN normal_brew_start_us;"
        "ALTER TABLE shots DROP COLUMN preinfusion_failure_reason;"
        "ALTER TABLE shots DROP COLUMN preinfusion_stop_request_failed;"
        "ALTER TABLE recipe_revisions DROP COLUMN preinfusion_enabled;"
        "ALTER TABLE recipe_revisions DROP COLUMN preinfusion_start_percent;"
        "ALTER TABLE recipe_revisions DROP COLUMN preinfusion_target_pressure_mbar;"
        "ALTER TABLE recipe_revisions DROP COLUMN bloom_duration_s;"
        "DROP INDEX shot_thermal_samples_by_time;"
        "DROP TABLE shot_thermal_samples;"
        DROP_THERMAL_MODEL_COLUMNS
        DROP_RECIPE_PROFILE_COLUMNS
        "PRAGMA user_version=9;", nullptr, nullptr, nullptr) == SQLITE_OK);
    coffee_shot_store_close(&hot_store);
    CHECK(coffee_shot_store_open(&hot_store, version_three_path) == SQLITE_OK);
    CHECK(sqlite3_prepare_v2(static_cast<sqlite3 *>(coffee_shot_store_test_db(&hot_store)),
        "PRAGMA user_version", -1, &version_statement, nullptr) == SQLITE_OK);
    CHECK(sqlite3_step(version_statement) == SQLITE_ROW &&
          sqlite3_column_int(version_statement, 0) == 24);
    sqlite3_finalize(version_statement);
    CHECK(coffee_shot_store_shot_detail(&hot_store, "version-three-shot",
        &record) == SQLITE_OK &&
        !record.preinfusion.has_bloom_start_us &&
        !record.preinfusion.has_bloom_end_us &&
        !record.preinfusion.has_normal_brew_start_us &&
        record.preinfusion.failure_reason ==
            COFFEE_SHOT_PREINFUSION_FAILURE_NONE &&
        !record.preinfusion.stop_request_failed);
    CHECK(coffee_shot_store_sample_page(&hot_store, "version-three-shot", 0,
        4, &samples) == SQLITE_OK && samples.count == 1 &&
        !samples.samples[0].pump_strength_percent_valid);
    coffee_shot_recipe_t legacy_recipe = {};
    CHECK(coffee_shot_store_recipe_detail(&hot_store, "unspecified", 1,
        &legacy_recipe) == SQLITE_OK &&
        legacy_recipe.target_temperature_c == 0.0f &&
        legacy_recipe.pump_strength_percent == 100 &&
        legacy_recipe.preinfusion_enabled == 0 &&
        legacy_recipe.preinfusion_start_percent == 30 &&
        legacy_recipe.preinfusion_target_pressure_mbar == 3000 &&
        legacy_recipe.bloom_duration_s == 5.0f &&
        legacy_recipe.pressurized_bloom_duration_s == 0.0f);
    CHECK(sqlite3_exec(static_cast<sqlite3 *>(coffee_shot_store_test_db(&hot_store)),
        "DROP TABLE shot_flow_debug_events;"
        "DROP INDEX shot_pressure_events_by_time;"
        "DROP TABLE shot_pressure_events;"
        "ALTER TABLE shots DROP COLUMN admission_monotonic_us;"
        "ALTER TABLE shots DROP COLUMN requested_monotonic_us;"
        "ALTER TABLE recipe_revisions DROP COLUMN target_temperature_c;"
        "ALTER TABLE recipe_revisions DROP COLUMN pump_strength_percent;"
        "ALTER TABLE shot_samples DROP COLUMN pump_strength_percent;"
        "ALTER TABLE shots DROP COLUMN bloom_start_us;"
        "ALTER TABLE shots DROP COLUMN bloom_end_us;"
        "ALTER TABLE shots DROP COLUMN normal_brew_start_us;"
        "ALTER TABLE shots DROP COLUMN preinfusion_failure_reason;"
        "ALTER TABLE shots DROP COLUMN preinfusion_stop_request_failed;"
        "ALTER TABLE recipe_revisions DROP COLUMN preinfusion_enabled;"
        "ALTER TABLE recipe_revisions DROP COLUMN preinfusion_start_percent;"
        "ALTER TABLE recipe_revisions DROP COLUMN preinfusion_target_pressure_mbar;"
        "ALTER TABLE recipe_revisions DROP COLUMN bloom_duration_s;"
        "DROP INDEX shot_thermal_samples_by_time;"
        "DROP TABLE shot_thermal_samples;"
        DROP_THERMAL_MODEL_COLUMNS
        DROP_RECIPE_PROFILE_COLUMNS
        "PRAGMA user_version=5;", nullptr, nullptr, nullptr) == SQLITE_OK);
    coffee_shot_store_close(&hot_store);
    CHECK(coffee_shot_store_open(&hot_store, version_three_path) == SQLITE_OK);
    CHECK(coffee_shot_store_shot_detail(&hot_store, "version-three-shot",
        &record) == SQLITE_OK && record.status == COFFEE_SHOT_COMPLETE &&
        record.has_end && record.end_monotonic_us == 16500000 &&
        record.recipe.target_temperature_c == 0.0f);
    CHECK(coffee_shot_store_sample_page(&hot_store, "version-three-shot", 0,
        4, &samples) == SQLITE_OK && samples.count == 1 &&
        samples.samples[0].temperature_mean_c == 93.0f &&
        !samples.samples[0].pump_strength_percent_valid);
    memset(&v3_scale_page, 0, sizeof(v3_scale_page));
    CHECK(coffee_shot_store_scale_event_page(&hot_store, "version-three-shot",
        0, 16, &v3_scale_page) == SQLITE_OK && v3_scale_page.count == 1 &&
        v3_scale_page.events[0].event.weight_cg == 456);
    CHECK(sqlite3_prepare_v2(static_cast<sqlite3 *>(coffee_shot_store_test_db(&hot_store)),
        "PRAGMA user_version", -1, &version_statement, nullptr) == SQLITE_OK);
    CHECK(sqlite3_step(version_statement) == SQLITE_ROW &&
          sqlite3_column_int(version_statement, 0) == 24);
    sqlite3_finalize(version_statement);

    coffee_stop_learning_state_t learned = {};
    CHECK(coffee_shot_store_stop_learning_load(&hot_store, &learned) ==
          SQLITE_OK && !learned.available && learned.correction_cg == 0);
    coffee_stop_learning_update_t learning_update = {};
    snprintf(learning_update.profile_key,
        sizeof(learning_update.profile_key), "recipe-a:1:target-4000:scale-a");
    snprintf(learning_update.shot_id, sizeof(learning_update.shot_id),
             "learn-shot-1");
    learning_update.target_cg = 4000;
    learning_update.final_yield_cg = 5000;
    CHECK(coffee_shot_store_stop_learning_apply(&hot_store,
        &learning_update, &learned) == SQLITE_OK &&
        learned.correction_cg == 25 &&
        strcmp(learned.last_trained_shot_id, "learn-shot-1") == 0);
    const uint32_t first_learning_revision = learned.revision;
    learning_update.final_yield_cg = 12000;
    CHECK(coffee_shot_store_stop_learning_apply(&hot_store,
        &learning_update, &learned) == SQLITE_OK &&
        learned.correction_cg == 25 &&
        learned.revision == first_learning_revision);

    snprintf(learning_update.profile_key,
        sizeof(learning_update.profile_key), "recipe-b:1:target-4000:scale-a");
    snprintf(learning_update.shot_id, sizeof(learning_update.shot_id),
             "learn-shot-2");
    learning_update.final_yield_cg = 12000;
    CHECK(coffee_shot_store_stop_learning_apply(&hot_store,
        &learning_update, &learned) == SQLITE_OK &&
        learned.correction_cg == 25);
    const uint32_t correction_revision_before_failure = learned.revision;
    CHECK(sqlite3_exec(static_cast<sqlite3 *>(coffee_shot_store_test_db(&hot_store)),
        "CREATE TRIGGER fail_stop_learning BEFORE INSERT ON stop_learning_state "
        "BEGIN SELECT RAISE(ABORT,'injected learning write failure'); END;",
        nullptr, nullptr, nullptr) == SQLITE_OK);
    snprintf(learning_update.shot_id, sizeof(learning_update.shot_id),
             "learn-write-fail");
    learning_update.final_yield_cg = 12000;
    CHECK(coffee_shot_store_stop_learning_apply(&hot_store,
        &learning_update, &learned) != SQLITE_OK);
    coffee_stop_learning_state_t after_learning_failure = {};
    CHECK(coffee_shot_store_stop_learning_load(&hot_store,
        &after_learning_failure) == SQLITE_OK &&
        after_learning_failure.correction_cg == 25 &&
        after_learning_failure.revision == correction_revision_before_failure &&
        strcmp(after_learning_failure.last_trained_shot_id,
               "learn-shot-2") == 0);
    CHECK(sqlite3_exec(static_cast<sqlite3 *>(coffee_shot_store_test_db(&hot_store)),
        "DROP TRIGGER fail_stop_learning", nullptr, nullptr, nullptr) ==
        SQLITE_OK);
    for (unsigned i = 0; i < 24; ++i) {
        char shot_id[COFFEE_SHOT_ID_BYTES] = {};
        snprintf(shot_id, sizeof(shot_id), "converge-%02u", i);
        snprintf(learning_update.shot_id, sizeof(learning_update.shot_id),
                 "%s", shot_id);
        learning_update.final_yield_cg = 4000 + (200 - learned.correction_cg);
        CHECK(coffee_shot_store_stop_learning_apply(&hot_store,
            &learning_update, &learned) == SQLITE_OK);
    }
    CHECK(learned.correction_cg >= 190 && learned.correction_cg <= 210);
    char last_trained[COFFEE_SHOT_ID_BYTES] = {};
    snprintf(last_trained, sizeof(last_trained), "%s",
             learned.last_trained_shot_id);
    coffee_shot_store_close(&hot_store);
    CHECK(coffee_shot_store_open(&hot_store, version_three_path) == SQLITE_OK);
    CHECK(coffee_shot_store_stop_learning_load(&hot_store, &learned) ==
          SQLITE_OK && learned.correction_cg >= 190 &&
          learned.correction_cg <= 210 &&
          strcmp(learned.last_trained_shot_id, last_trained) == 0);
    snprintf(learning_update.shot_id, sizeof(learning_update.shot_id),
             "%s", last_trained);
    learning_update.final_yield_cg = 12000;
    const uint32_t learned_revision = learned.revision;
    CHECK(coffee_shot_store_stop_learning_apply(&hot_store,
        &learning_update, &learned) == SQLITE_OK &&
        learned.revision == learned_revision);
    CHECK(coffee_shot_store_stop_learning_reset(&hot_store,
        learning_update.profile_key, &learned) == SQLITE_OK &&
        learned.correction_cg == 0 &&
        strcmp(learned.last_trained_shot_id, last_trained) == 0);

    coffee_temperature_learning_state_t restored_temperature = {};
    CHECK(coffee_shot_store_temperature_learning_load(&hot_store,
        &restored_temperature) == SQLITE_OK &&
        !restored_temperature.thermal_model_available);
    coffee_temperature_model_fit_t thermal_fit = {};
    snprintf(thermal_fit.shot_id, sizeof(thermal_fit.shot_id),
             "thermal-known-1");
    snprintf(thermal_fit.recipe_id, sizeof(thermal_fit.recipe_id),
             "recipe-a");
    thermal_fit.recipe_revision = 3;
    thermal_fit.heater_gain_micro_c_s = 2000000U;
    thermal_fit.heater_delay_ms = 12000U;
    thermal_fit.rmse_milli_c = 180;
    thermal_fit.sample_count = 64;
    thermal_fit.support_count = 32;
    thermal_fit.delay_grid_index = 12;
    thermal_fit.reason = COFFEE_THERMAL_FIT_ACCEPTED;
    CHECK(coffee_shot_store_temperature_model_fit_apply(&hot_store,
        &thermal_fit, &restored_temperature) == SQLITE_OK &&
        restored_temperature.thermal_model_available &&
        restored_temperature.heater_gain_micro_c_s == 2000000U &&
        restored_temperature.heater_delay_ms == 12000U &&
        restored_temperature.thermal_fit_rmse_milli_c == 180 &&
        restored_temperature.thermal_fit_support_count == 32U &&
        strcmp(restored_temperature.thermal_fit_shot_id,
               "thermal-known-1") == 0 &&
        strcmp(restored_temperature.thermal_fit_recipe_id, "recipe-a") == 0 &&
        restored_temperature.thermal_fit_recipe_revision == 3U);
    const uint32_t fitted_revision = restored_temperature.revision;
    thermal_fit.heater_gain_micro_c_s = 1500000U;
    CHECK(coffee_shot_store_temperature_model_fit_apply(&hot_store,
        &thermal_fit, &restored_temperature) == SQLITE_OK &&
        restored_temperature.revision == fitted_revision &&
        restored_temperature.heater_gain_micro_c_s == 2000000U);
    CHECK(sqlite3_exec(static_cast<sqlite3 *>(coffee_shot_store_test_db(&hot_store)),
        "CREATE TABLE temperature_learning_state_v17("
        "id INTEGER PRIMARY KEY CHECK(id=1),"
        "schema_version INTEGER NOT NULL CHECK(schema_version=1),"
        "revision INTEGER NOT NULL CHECK(revision>0),"
        "profile_key TEXT NOT NULL,"
        "multiplier_ppm INTEGER NOT NULL CHECK(multiplier_ppm BETWEEN 500000 AND 1250000),"
        "last_trained_shot_id TEXT NOT NULL DEFAULT '',"
        "last_target_milli_c INTEGER NOT NULL DEFAULT 0,"
        "last_mean_error_milli_c INTEGER NOT NULL DEFAULT 0,"
        "last_peak_temperature_milli_c INTEGER NOT NULL DEFAULT 0,"
        "last_change_ppm INTEGER NOT NULL DEFAULT 0,"
        "last_sample_count INTEGER NOT NULL DEFAULT 0,"
        "last_saturation_permille INTEGER NOT NULL DEFAULT 0 CHECK(last_saturation_permille BETWEEN 0 AND 1000),"
        "last_duration_us INTEGER NOT NULL DEFAULT 0,"
        "update_reason INTEGER NOT NULL DEFAULT 0,"
        "thermal_model_available INTEGER NOT NULL DEFAULT 0 CHECK(thermal_model_available IN (0,1)),"
        "heater_gain_micro_c_s INTEGER NOT NULL DEFAULT 847400 CHECK(heater_gain_micro_c_s BETWEEN 50000 AND 3000000),"
        "heater_delay_ms INTEGER NOT NULL DEFAULT 17471 CHECK(heater_delay_ms BETWEEN 0 AND 30000),"
        "thermal_fit_rmse_milli_c INTEGER NOT NULL DEFAULT 0 CHECK(thermal_fit_rmse_milli_c>=0),"
        "thermal_fit_support_count INTEGER NOT NULL DEFAULT 0 CHECK(thermal_fit_support_count>=0),"
        "thermal_fit_sample_count INTEGER NOT NULL DEFAULT 0 CHECK(thermal_fit_sample_count>=0),"
        "thermal_fit_delay_grid_index INTEGER NOT NULL DEFAULT 0 CHECK(thermal_fit_delay_grid_index BETWEEN 0 AND 30),"
        "thermal_fit_reason INTEGER NOT NULL DEFAULT 0 CHECK(thermal_fit_reason BETWEEN 0 AND 8),"
        "thermal_fit_shot_id TEXT NOT NULL DEFAULT '',"
        "thermal_fit_recipe_id TEXT NOT NULL DEFAULT '',"
        "thermal_fit_recipe_revision INTEGER NOT NULL DEFAULT 0 CHECK(thermal_fit_recipe_revision>=0));"
        "INSERT INTO temperature_learning_state_v17 SELECT * FROM temperature_learning_state;"
        "DROP TABLE temperature_learning_state;"
        "ALTER TABLE temperature_learning_state_v17 RENAME TO temperature_learning_state;"
        DROP_RECIPE_PROFILE_COLUMNS
        "PRAGMA user_version=17;", nullptr, nullptr, nullptr) == SQLITE_OK);
    coffee_shot_store_close(&hot_store);
    CHECK(coffee_shot_store_open(&hot_store, version_three_path) == SQLITE_OK);
    CHECK(coffee_shot_store_temperature_learning_load(&hot_store,
        &restored_temperature) == SQLITE_OK &&
        restored_temperature.thermal_model_available &&
        restored_temperature.heater_gain_micro_c_s == 2000000U &&
        restored_temperature.heater_delay_ms == 12000U &&
        strcmp(restored_temperature.thermal_fit_shot_id,
               "thermal-known-1") == 0);
    snprintf(thermal_fit.shot_id, sizeof(thermal_fit.shot_id),
             "thermal-high-gain-2");
    thermal_fit.heater_gain_micro_c_s = 5000000U;
    thermal_fit.sample_count = 3;
    thermal_fit.support_count = 3;
    CHECK(coffee_shot_store_temperature_model_fit_apply(&hot_store,
        &thermal_fit, &restored_temperature) == SQLITE_OK &&
        restored_temperature.heater_gain_micro_c_s == 5000000U &&
        restored_temperature.heater_delay_ms == 12000U);
    snprintf(thermal_fit.shot_id, sizeof(thermal_fit.shot_id),
             "thermal-delay-tied-3");
    thermal_fit.reason = COFFEE_THERMAL_FIT_DELAY_UNIDENTIFIABLE;
    thermal_fit.heater_gain_micro_c_s = 6000000U;
    thermal_fit.heater_delay_ms = 5000U;
    thermal_fit.rmse_milli_c = 240;
    thermal_fit.sample_count = 3;
    thermal_fit.support_count = 3;
    thermal_fit.delay_grid_index = 5;
    CHECK(coffee_shot_store_temperature_model_fit_apply(&hot_store,
        &thermal_fit, &restored_temperature) == SQLITE_OK &&
        restored_temperature.heater_gain_micro_c_s == 6000000U &&
        restored_temperature.heater_delay_ms == 12000U &&
        restored_temperature.thermal_fit_reason ==
            COFFEE_THERMAL_FIT_DELAY_UNIDENTIFIABLE);
    snprintf(thermal_fit.shot_id, sizeof(thermal_fit.shot_id),
             "thermal-flat-3");
    thermal_fit.reason = COFFEE_THERMAL_FIT_FLAT_INPUT;
    thermal_fit.heater_gain_micro_c_s = 847400U;
    thermal_fit.heater_delay_ms = 17471U;
    thermal_fit.rmse_milli_c = 600;
    thermal_fit.sample_count = 48;
    thermal_fit.support_count = 20;
    thermal_fit.delay_grid_index = 17;
    CHECK(coffee_shot_store_temperature_model_fit_apply(&hot_store,
        &thermal_fit, &restored_temperature) == SQLITE_OK &&
        restored_temperature.thermal_model_available &&
        restored_temperature.heater_gain_micro_c_s == 6000000U &&
        restored_temperature.heater_delay_ms == 12000U &&
        restored_temperature.thermal_fit_reason ==
            COFFEE_THERMAL_FIT_FLAT_INPUT &&
        restored_temperature.thermal_fit_sample_count == 48U);
    CHECK(coffee_shot_store_temperature_learning_reset(&hot_store,
        COFFEE_THERMAL_MODEL_PROFILE_KEY, &restored_temperature) == SQLITE_OK &&
        !restored_temperature.thermal_model_available &&
        restored_temperature.heater_gain_micro_c_s ==
            COFFEE_THERMAL_MODEL_SEED_GAIN_MICRO_C_S &&
        restored_temperature.heater_delay_ms ==
            COFFEE_THERMAL_MODEL_SEED_DELAY_MS);
    coffee_shot_store_close(&hot_store);

    unlink(empty_path);
    unlink(migration_path);
    unlink(corrupt_path);
    unlink(hot_path);
    unlink(hot_journal);
    unlink(version_one_path);
    unlink(version_two_path);
    unlink(version_three_path);
    char version_one_journal[272] = {};
    snprintf(version_one_journal, sizeof(version_one_journal), "%s-journal",
             version_one_path);
    unlink(version_one_journal);
    char version_two_journal[272] = {};
    snprintf(version_two_journal, sizeof(version_two_journal), "%s-journal",
             version_two_path);
    unlink(version_two_journal);
    rmdir(directory);
    puts("PASS real SQLite TEMP staging, SQL histories, loss, VFS and revisions");
    return 0;
}
