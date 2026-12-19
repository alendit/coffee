#include "shot_store.h"
#include "coffee_sqlite_vfs.h"

#include <sqlite3.h>

#include <algorithm>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <vector>

extern "C" bool coffee_shot_store_test_fail_admission_allocation() {
    return false;
}

namespace {

uint64_t monotonic_ns() {
    timespec value = {};
    if (clock_gettime(CLOCK_MONOTONIC, &value) != 0) return 0;
    return static_cast<uint64_t>(value.tv_sec) * 1000000000ULL +
        static_cast<uint64_t>(value.tv_nsec);
}

struct TraceStats {
    std::vector<uint64_t> sample_insert_ns;
    std::vector<uint64_t> scale_insert_ns;
    std::vector<uint64_t> pressure_insert_ns;
    std::vector<uint64_t> pressure_aggregate_ns;
    std::vector<uint64_t> scale_aggregate_ns;
    uint64_t temp_begins = 0;
    uint64_t main_begins = 0;
    uint64_t temp_commits = 0;
    uint64_t main_commits = 0;
    uint64_t rollbacks = 0;
    bool main_transaction = false;
    uint64_t temp_cleanup_autocommits = 0;
};

int trace_callback(unsigned event, void *context, void *statement_ptr,
                   void *detail) {
    TraceStats *stats = static_cast<TraceStats *>(context);
    if (stats == nullptr) return 0;
    if (event == SQLITE_TRACE_STMT) {
        const char *sql = static_cast<const char *>(detail);
        if (sql == nullptr) return 0;
        sqlite3_stmt *statement = static_cast<sqlite3_stmt *>(statement_ptr);
        if (strncmp(sql, "DELETE FROM temp.coffee_pending_", 31) == 0 &&
            statement != nullptr &&
            sqlite3_get_autocommit(sqlite3_db_handle(statement)) != 0)
            ++stats->temp_cleanup_autocommits;
        if (strncmp(sql, "BEGIN IMMEDIATE", 15) == 0) {
            ++stats->main_begins;
            stats->main_transaction = true;
        } else if (strncmp(sql, "BEGIN", 5) == 0) {
            ++stats->temp_begins;
        } else if (strncmp(sql, "COMMIT", 6) == 0) {
            if (stats->main_transaction) {
                ++stats->main_commits;
                stats->main_transaction = false;
            } else {
                ++stats->temp_commits;
            }
        } else if (strncmp(sql, "ROLLBACK", 8) == 0) {
            ++stats->rollbacks;
            stats->main_transaction = false;
        }
        return 0;
    }
    if (event != SQLITE_TRACE_PROFILE || statement_ptr == nullptr || detail == nullptr)
        return 0;
    sqlite3_stmt *statement = static_cast<sqlite3_stmt *>(statement_ptr);
    const char *sql = sqlite3_sql(statement);
    if (sql == nullptr) return 0;
    const uint64_t elapsed_ns = *static_cast<sqlite3_uint64 *>(detail);
    if (strstr(sql, "INSERT INTO main.shot_pressure_events") != nullptr)
        stats->pressure_aggregate_ns.push_back(elapsed_ns);
    else if (strstr(sql, "INSERT INTO main.shot_scale_events") != nullptr)
        stats->scale_aggregate_ns.push_back(elapsed_ns);
    return 0;
}

void insert_timing_callback(void *context,
                            coffee_shot_store_test_insert_kind_t kind,
                            uint64_t elapsed_ns) {
    TraceStats *stats = static_cast<TraceStats *>(context);
    if (stats == nullptr) return;
    switch (kind) {
        case COFFEE_SHOT_STORE_TEST_INSERT_SAMPLE:
            stats->sample_insert_ns.push_back(elapsed_ns);
            break;
        case COFFEE_SHOT_STORE_TEST_INSERT_SCALE:
            stats->scale_insert_ns.push_back(elapsed_ns);
            break;
        case COFFEE_SHOT_STORE_TEST_INSERT_PRESSURE:
            stats->pressure_insert_ns.push_back(elapsed_ns);
            break;
        default:
            break;
    }
}

void report_latency(const char *name, std::vector<uint64_t> values) {
    if (values.empty()) {
        printf("  %s n=0\n", name);
        return;
    }
    std::sort(values.begin(), values.end());
    auto quantile = [&values](unsigned numerator) {
        size_t index = (values.size() * numerator + 99U) / 100U;
        if (index == 0) index = 1;
        return values[std::min(index - 1, values.size() - 1)];
    };
    printf("  %s n=%lu p50_us=%.3f p95_us=%.3f p99_us=%.3f max_us=%.3f\n",
        name, static_cast<unsigned long>(values.size()),
        quantile(50) / 1000.0, quantile(95) / 1000.0,
        quantile(99) / 1000.0, values.back() / 1000.0);
}

struct Workload {
    const char *name;
    uint32_t duration_seconds;
    uint32_t machine_period_us;
    uint32_t scale_period_us;
    uint32_t pressure_period_us;
    uint32_t tail_seconds;
};

coffee_shot_event_t start_event(const char *shot_id,
                                const coffee_shot_recipe_t &recipe,
                                uint64_t at_us) {
    coffee_shot_event_t event = {};
    event.type = COFFEE_SHOT_EVENT_START;
    event.sequence = 1;
    event.event_at_us = at_us;
    snprintf(event.start.id, sizeof(event.start.id), "%s", shot_id);
    snprintf(event.start.recipe_id, sizeof(event.start.recipe_id), "%s",
             recipe.id);
    event.start.recipe_revision = recipe.revision;
    snprintf(event.start.runtime_id, sizeof(event.start.runtime_id), "bench-runtime");
    snprintf(event.start.firmware_revision, sizeof(event.start.firmware_revision),
             "bench-host");
    snprintf(event.start.profile_revision, sizeof(event.start.profile_revision),
             "bench-profile");
    event.start.start_monotonic_us = at_us;
    event.start.start_utc_us = 1760000000000000LL;
    event.start.metric_definition_revision = 1;
    return event;
}

coffee_shot_event_t scale_event(const coffee_shot_start_t &start,
                                uint64_t sequence, uint64_t at_us,
                                uint32_t sample_sequence, uint64_t weight,
                                bool tail) {
    coffee_shot_event_t event = {};
    event.type = COFFEE_SHOT_EVENT_SCALE;
    event.sequence = sequence;
    event.event_at_us = at_us;
    event.start = start;
    event.scale.kind = COFFEE_SHOT_SCALE_SAMPLE;
    event.scale.address_type = 1;
    const uint8_t address[6] = {1, 2, 3, 4, 5, 6};
    memcpy(event.scale.address, address, sizeof(address));
    event.scale.generation = 1;
    event.scale.scale_sequence = sample_sequence;
    event.scale.received_us = at_us;
    event.scale.weight_cg = static_cast<int32_t>(weight);
    event.scale.filtered_weight_cg = static_cast<int32_t>(weight + 3);
    event.scale.reported_flow_cg_s = tail ? 0 :
        static_cast<int32_t>((sample_sequence % 23U) * 5U);
    event.scale.scale_timer_ms = static_cast<uint32_t>(at_us / 1000U);
    event.scale.display_unit_code = 1;
    event.scale.battery_percent = 80;
    event.scale.smoothing = 2;
    event.scale.raw_byte_18 = static_cast<uint8_t>(sample_sequence & 0xffU);
    return event;
}

coffee_shot_event_t pressure_event(const coffee_shot_start_t &start,
                                   uint64_t sequence, uint64_t at_us,
                                   uint32_t sample_sequence) {
    coffee_shot_event_t event = {};
    event.type = COFFEE_SHOT_EVENT_PRESSURE;
    event.sequence = sequence;
    event.event_at_us = at_us;
    event.start = start;
    event.pressure.kind = COFFEE_PRESSURE_EVENT_SAMPLE;
    event.pressure.sequence = sample_sequence;
    event.pressure.generation = 1;
    event.pressure.received_us = at_us;
    event.pressure.has_sample = 1;
    event.pressure.pressure_valid = 1;
    event.pressure.adc_code = 6000 + static_cast<int32_t>(sample_sequence % 300U);
    event.pressure.sensor_voltage_uv = 2287500;
    event.pressure.raw_pressure_millibar =
        7000 + static_cast<int32_t>(sample_sequence % 150U);
    event.pressure.filtered_pressure_millibar =
        6900 + static_cast<int32_t>(sample_sequence % 150U);
    event.pressure.has_filtered_pressure = 1;
    event.pressure.calibration_version = 1;
    return event;
}

coffee_shot_event_t machine_sample(const coffee_shot_start_t &start,
                                   uint64_t sequence, uint16_t index,
                                   uint64_t first, uint64_t end) {
    coffee_shot_event_t event = {};
    event.type = COFFEE_SHOT_EVENT_SAMPLE;
    event.sequence = sequence;
    event.event_at_us = end;
    event.start = start;
    event.sample_index = index;
    event.interval_start_us = first;
    event.interval_end_us = end;
    event.cycle_count = 5;
    event.temperature_valid = 1;
    event.temperature_observations = 5;
    event.temperature_mean_c = 92.0f + (index % 8) * 0.25f;
    event.display_offset_mean_c = 6.0f;
    event.heat_valid = 1;
    event.heater_observations = 5;
    event.heater_percent = 48.0f + (index % 4);
    return event;
}

int apply_timed(coffee_shot_store_t *store, const coffee_shot_event_t &event,
                uint64_t *elapsed_ns) {
    const uint64_t start = monotonic_ns();
    const int rc = coffee_shot_store_apply_event(store, &event);
    const uint64_t end = monotonic_ns();
    if (elapsed_ns != nullptr && end >= start) *elapsed_ns = end - start;
    return rc;
}

bool scalar_count(sqlite3 *connection, const char *sql,
                  const char *shot_id, int64_t *value) {
    sqlite3_stmt *statement = nullptr;
    int rc = sqlite3_prepare_v2(connection, sql, -1, &statement, nullptr);
    if (rc == SQLITE_OK)
        rc = sqlite3_bind_text(statement, 1, shot_id, -1, SQLITE_STATIC);
    if (rc == SQLITE_OK) rc = sqlite3_step(statement);
    if (rc == SQLITE_ROW) {
        *value = sqlite3_column_int64(statement, 0);
        rc = SQLITE_OK;
    }
    const int final_rc = sqlite3_finalize(statement);
    return rc == SQLITE_OK && final_rc == SQLITE_OK;
}

int run_workload(const Workload &workload, const char *directory) {
    char path[512] = {};
    char shot_id[COFFEE_SHOT_ID_BYTES] = {};
    snprintf(path, sizeof(path), "%s/%s.sqlite3", directory, workload.name);
    snprintf(shot_id, sizeof(shot_id), "bench-%s", workload.name);
    coffee_shot_store_t store = {};
    const uint64_t open_start = monotonic_ns();
    int rc = coffee_shot_store_open(&store, path);
    const uint64_t open_end = monotonic_ns();
    if (rc != SQLITE_OK) {
        fprintf(stderr, "%s: store open rc=%d error=%s\n",
            workload.name, rc, store.error);
        return 1;
    }
    auto fail_workload = [&store, &workload]() {
        fprintf(stderr, "%s failed store_error=%s\n",
            workload.name, store.error);
        coffee_shot_store_test_set_insert_timing_hook(&store, nullptr, nullptr);
        coffee_shot_store_close(&store);
        return 4;
    };
    coffee_shot_recipe_t recipe = {};
    if (coffee_shot_store_selected_recipe(&store, &recipe) != SQLITE_OK)
        return fail_workload();
    TraceStats trace = {};
    uint64_t event_count = 0;
    std::vector<uint64_t> event_scale_us;
    std::vector<uint64_t> event_pressure_us;
    std::vector<uint64_t> event_machine_us;
    coffee_shot_event_t start = {};
    coffee_shot_event_t terminal = {};
    coffee_shot_event_t close_tail = {};
    coffee_sqlite_vfs_test_io_stats_t raw_io = {};
    coffee_sqlite_vfs_test_io_stats_t final_io = {};
    coffee_shot_record_t detail = {};
    int64_t rows[3] = {};
    int cache_current = 0, cache_highwater = 0;
    rc = sqlite3_trace_v2(static_cast<sqlite3 *>(coffee_shot_store_test_db(&store)),
        SQLITE_TRACE_STMT | SQLITE_TRACE_PROFILE, trace_callback, &trace);
    if (rc != SQLITE_OK) return fail_workload();
    coffee_shot_store_test_set_insert_timing_hook(&store,
        insert_timing_callback, &trace);

    coffee_sqlite_vfs_test_reset_io_stats();
    const uint64_t ingestion_start = monotonic_ns();
    start = start_event(shot_id, recipe, 0);
    rc = apply_timed(&store, start, nullptr);
    if (rc != SQLITE_OK) return fail_workload();
    ++event_count;

    uint64_t duration_us =
        static_cast<uint64_t>(workload.duration_seconds) * 1000000ULL;
    uint64_t next_scale_us = workload.scale_period_us;
    uint64_t next_pressure_us = workload.pressure_period_us;
    uint32_t scale_sequence = 0;
    uint32_t pressure_sequence = 0;
    uint32_t sample_count =
        static_cast<uint32_t>(duration_us / workload.machine_period_us);
    for (uint32_t index = 0; index < sample_count; ++index) {
        const uint64_t first = static_cast<uint64_t>(index) *
            workload.machine_period_us;
        const uint64_t end = first + workload.machine_period_us;
        while (next_scale_us <= end || next_pressure_us <= end) {
            const uint64_t at_us = std::min(next_scale_us, next_pressure_us);
            if (next_scale_us == at_us) {
                ++scale_sequence;
                coffee_shot_event_t scale = scale_event(start.start,
                    event_count + 1, at_us, scale_sequence,
                    1000U + scale_sequence * 2U, false);
                uint64_t elapsed = 0;
                rc = apply_timed(&store, scale, &elapsed);
                if (rc != SQLITE_OK) return fail_workload();
                event_scale_us.push_back(elapsed);
                next_scale_us += workload.scale_period_us;
                ++event_count;
            }
            if (next_pressure_us == at_us) {
                coffee_shot_event_t pressure = pressure_event(start.start,
                    event_count + 1, at_us, ++pressure_sequence);
                uint64_t elapsed = 0;
                rc = apply_timed(&store, pressure, &elapsed);
                if (rc != SQLITE_OK) return fail_workload();
                event_pressure_us.push_back(elapsed);
                next_pressure_us += workload.pressure_period_us;
                ++event_count;
            }
        }
        coffee_shot_event_t sample = machine_sample(start.start,
            event_count + 1, static_cast<uint16_t>(index), first, end);
        uint64_t elapsed = 0;
        rc = apply_timed(&store, sample, &elapsed);
        if (rc != SQLITE_OK) return fail_workload();
        event_machine_us.push_back(elapsed);
        ++event_count;
    }

    terminal.type = COFFEE_SHOT_EVENT_TERMINAL;
    terminal.sequence = event_count + 1;
    terminal.expected_sequence = terminal.sequence;
    terminal.event_at_us = duration_us;
    terminal.start = start.start;
    terminal.terminal_status = COFFEE_SHOT_COMPLETE;
    terminal.scale_metrics.has_scale_tail_reason = 1;
    terminal.scale_metrics.scale_tail_reason = COFFEE_SHOT_SCALE_TAIL_OPEN;
    rc = apply_timed(&store, terminal, nullptr);
    if (rc != SQLITE_OK) return fail_workload();
    ++event_count;

    uint64_t tail_end_us = duration_us +
        static_cast<uint64_t>(workload.tail_seconds) * 1000000ULL;
    uint64_t tail_scale_sequence = scale_sequence;
    uint64_t settle_at_us = duration_us + 600000ULL;
    for (uint64_t at_us = duration_us + workload.scale_period_us;
         at_us <= tail_end_us; at_us += workload.scale_period_us) {
        const uint64_t weight = at_us < settle_at_us ?
            1000U + tail_scale_sequence * 2U :
            1600U + workload.duration_seconds * 2U;
        coffee_shot_event_t scale = scale_event(start.start, event_count + 1,
            at_us, ++tail_scale_sequence, weight, true);
        uint64_t elapsed = 0;
        rc = apply_timed(&store, scale, &elapsed);
        if (rc != SQLITE_OK) return fail_workload();
        event_scale_us.push_back(elapsed);
        ++event_count;
    }

    coffee_sqlite_vfs_test_get_io_stats(&raw_io);
    coffee_sqlite_vfs_test_reset_io_stats();
    uint64_t ingestion_end = monotonic_ns();
    close_tail.type = COFFEE_SHOT_EVENT_SCALE_UPDATE;
    close_tail.sequence = event_count + 1;
    close_tail.event_at_us = tail_end_us;
    close_tail.start = start.start;
    close_tail.scale_metrics.has_scale_tail_reason = 1;
    close_tail.scale_metrics.scale_tail_reason = COFFEE_SHOT_SCALE_TAIL_STABLE;
    close_tail.scale_metrics.has_scale_tail_end = 1;
    close_tail.scale_metrics.scale_tail_end_us = tail_end_us;
    uint64_t finalize_start = monotonic_ns();
    rc = coffee_shot_store_apply_event(&store, &close_tail);
    uint64_t finalize_end = monotonic_ns();
    if (rc != SQLITE_OK) return fail_workload();
    ++event_count;
    coffee_sqlite_vfs_test_get_io_stats(&final_io);
    sqlite3_trace_v2(static_cast<sqlite3 *>(coffee_shot_store_test_db(&store)), 0,
                     nullptr, nullptr);
    coffee_shot_store_test_set_insert_timing_hook(&store, nullptr, nullptr);

    if (coffee_shot_store_shot_detail(&store, shot_id, &detail) != SQLITE_OK ||
        detail.status != COFFEE_SHOT_COMPLETE) return fail_workload();
    if (!scalar_count(static_cast<sqlite3 *>(coffee_shot_store_test_db(&store)),
            "SELECT count(*) FROM main.shot_samples WHERE shot_id=?1",
            shot_id, &rows[0]) ||
        !scalar_count(static_cast<sqlite3 *>(coffee_shot_store_test_db(&store)),
            "SELECT count(*) FROM main.shot_scale_events WHERE shot_id=?1",
            shot_id, &rows[1]) ||
        !scalar_count(static_cast<sqlite3 *>(coffee_shot_store_test_db(&store)),
            "SELECT count(*) FROM main.shot_pressure_events WHERE shot_id=?1",
            shot_id, &rows[2])) return fail_workload();
    sqlite3_db_status(static_cast<sqlite3 *>(coffee_shot_store_test_db(&store)),
        SQLITE_DBSTATUS_CACHE_USED, &cache_current, &cache_highwater, 0);
    double ingestion_seconds = ingestion_end > ingestion_start ?
        (ingestion_end - ingestion_start) / 1000000000.0 : 0.0;
    printf("WORKLOAD %s duration_s=%u qualified_cycle_us=80000 "
           "cycles_per_interval=5 synthetic_machine_interval_us=%u "
           "scale_period_us=%u "
           "pressure_period_us=%u tail_s=%u events=%llu main_rows=%lld/%lld/%lld\n",
        workload.name, workload.duration_seconds, workload.machine_period_us,
        workload.scale_period_us, workload.pressure_period_us,
        workload.tail_seconds, static_cast<unsigned long long>(event_count),
        static_cast<long long>(rows[0]), static_cast<long long>(rows[1]),
        static_cast<long long>(rows[2]));
    printf("  store_open_us=%llu "
           "ingestion_ns=%llu ingestion_s=%.3f events_per_s=%.1f "
           "finalization_ns=%llu\n",
        static_cast<unsigned long long>((open_end - open_start) / 1000ULL),
        static_cast<unsigned long long>(ingestion_end - ingestion_start),
        ingestion_seconds,
        ingestion_seconds > 0 ? event_count / ingestion_seconds : 0.0,
        static_cast<unsigned long long>(finalize_end - finalize_start));
    printf("  tx temp=%llu/%llu main=%llu/%llu cleanup_autocommits=%llu "
           "rollback=%llu "
           "raw_vfs read/write/sync=%llu/%llu/%llu final_vfs=%llu/%llu/%llu "
           "write_bytes=%llu/%llu main_cache_used=%d "
           "sqlite_memstatus=disabled_by_config\n",
        static_cast<unsigned long long>(trace.temp_begins),
        static_cast<unsigned long long>(trace.temp_commits),
        static_cast<unsigned long long>(trace.main_begins),
        static_cast<unsigned long long>(trace.main_commits),
        static_cast<unsigned long long>(trace.temp_cleanup_autocommits),
        static_cast<unsigned long long>(trace.rollbacks),
        static_cast<unsigned long long>(raw_io.read_calls),
        static_cast<unsigned long long>(raw_io.write_calls),
        static_cast<unsigned long long>(raw_io.sync_calls),
        static_cast<unsigned long long>(final_io.read_calls),
        static_cast<unsigned long long>(final_io.write_calls),
        static_cast<unsigned long long>(final_io.sync_calls),
        static_cast<unsigned long long>(raw_io.write_bytes),
        static_cast<unsigned long long>(final_io.write_bytes),
        cache_current);
    report_latency("prepared_sample_insert", trace.sample_insert_ns);
    report_latency("prepared_scale_insert", trace.scale_insert_ns);
    report_latency("prepared_pressure_insert", trace.pressure_insert_ns);
    report_latency("prepared_pressure_aggregate", trace.pressure_aggregate_ns);
    report_latency("prepared_scale_aggregate", trace.scale_aggregate_ns);
    report_latency("apply_event_scale", event_scale_us);
    report_latency("apply_event_pressure", event_pressure_us);
    report_latency("apply_event_machine", event_machine_us);
    bool valid = raw_io.write_calls == 0 && raw_io.sync_calls == 0 &&
        final_io.write_calls != 0 && final_io.sync_calls != 0 &&
        trace.temp_begins == 1 && trace.temp_commits == 1 &&
        trace.main_begins == 1 && trace.main_commits == 1;
    coffee_shot_store_close(&store);
    char journal[544] = {};
    snprintf(journal, sizeof(journal), "%s-journal", path);
    unlink(path);
    unlink(journal);
    return valid ? 0 : 3;
}

}  // namespace

int main() {
    const uint64_t sqlite_version = static_cast<uint64_t>(sqlite3_libversion_number());
    printf("SQLITE version=%s version_number=%llu source_id=%s\n",
        sqlite3_libversion(), static_cast<unsigned long long>(sqlite_version),
        sqlite3_sourceid());
    char directory[] = "/private/tmp/coffee-shot-benchmark-XXXXXX";
    if (mkdtemp(directory) == nullptr) {
        perror("mkdtemp");
        return 1;
    }
    const Workload workloads[] = {
        {"normal-32s", 32, 400000, 80000, 80000, 2},
        {"stress-long-60s", 60, 400000, 40000, 80000, 10},
    };
    for (const Workload &workload : workloads) {
        const int rc = run_workload(workload, directory);
        if (rc != 0) {
            rmdir(directory);
            return rc;
        }
    }
    rmdir(directory);
    return 0;
}
