// Feed the same event, discard and loss streams to both real SQLite
// drivers. Record receipts and read the complete durable history afterwards.
#include "shot_store.h"
#include <cstdio>
#include <cstring>

static coffee_shot_store_t db = {};

static void send(const coffee_shot_event_t &event) {
    const int rc = coffee_shot_store_apply_event(&db, &event);
    std::printf("%s %u %llu %u %d %d %s\n", event.start.id, event.type,
        static_cast<unsigned long long>(event.sequence),
        coffee_shot_event_has_minimum_duration(&event), rc, db.ready, db.error);
}

int main(int argc, char **argv) {
    if (argc != 2 || coffee_shot_store_open(&db, argv[1])) return 1;
    for (unsigned trial = 0; trial < 1024; ++trial) {
        const uint64_t start = 10000000ULL * (trial + 1);
        const uint64_t end = start + COFFEE_SHOT_MINIMUM_DURATION_US;
        coffee_shot_event_t e = {};
        auto &s = e.start;
        std::snprintf(s.id, sizeof(s.id), "test-%u", trial);
        std::strcpy(s.recipe_id, trial % 89 ? "unspecified" : "unknown");
        std::strcpy(s.runtime_id, "machine");
        std::strcpy(s.firmware_revision, "firmware");
        std::strcpy(s.profile_revision, "profile");
        s.recipe_revision = s.metric_definition_revision = 1;
        s.start_monotonic_us = s.admission_monotonic_us = start;
        s.start_utc_us = 1760000000000000LL + start;
        e.type = COFFEE_SHOT_EVENT_THERMAL;
        e.event_at_us = start - 500;
        e.thermal.phase = COFFEE_SHOT_THERMAL_LOADING;
        e.thermal.heater_request_permille = trial % 43 ? 998 : 1001;
        send(e);
        if (!(trial % 41)) {
            e.type = COFFEE_SHOT_EVENT_DISCARD;
            e.event_at_us = start;
            send(e);
        }
        e.type = COFFEE_SHOT_EVENT_START;
        e.sequence = 1;
        e.event_at_us = start;
        send(e);
        if (!(trial % 37)) send(e);
        e.type = COFFEE_SHOT_EVENT_PROFILE;
        for (unsigned i = 0; i < trial % 22; ++i) {
            e.profile.stage = i;
            e.profile.target = static_cast<float>(i + 1);
            send(e);
        }
        e.type = COFFEE_SHOT_EVENT_SAMPLE;
        e.sequence = trial % 11 ? 2 : 3;
        e.interval_start_us = start;
        e.interval_end_us = e.event_at_us = end - (trial % 5 == 0);
        e.cycle_count = trial % 31 ? 5 : 6;
        e.heat_valid = 1;
        e.heater_percent = trial % 29 ? 54 : 105;
        if (!(trial % 17)) s.preinfusion_enabled = 1;
        send(e);
        if (!(trial % 13)) send(e);
        e.type = COFFEE_SHOT_EVENT_SCALE;
        ++e.sequence;
        e.scale = {};
        e.scale.kind = COFFEE_SHOT_SCALE_SAMPLE;
        e.scale.received_us = e.event_at_us;
        e.scale.scale_sequence = 1;
        e.scale.generation = 1;
        e.scale.weight_cg = 1200;
        e.scale.battery_percent = trial % 19 ? 97 : 255;
        send(e);
        if (!(trial % 7)) {
            coffee_shot_loss_t loss = {};
            loss.start = s;
            loss.failed_at_us = end;
            int rc = coffee_shot_store_apply_loss(&db, &loss);
            std::printf("%s loss %d %s\n", s.id, rc, db.error);
        }
        if (!(trial % 23)) continue; // next start supersedes this shot
        ++e.sequence;
        e.type = COFFEE_SHOT_EVENT_TERMINAL;
        e.expected_sequence = e.sequence;
        e.terminal_status = COFFEE_SHOT_COMPLETE;
        e.preinfusion = {};
        std::memset(e.stop_reason, 's', sizeof(e.stop_reason));
        if (trial % 59) std::strcpy(e.stop_reason, "target");
        if (trial % 2) {
            e.scale_metrics.has_scale_tail_reason = 1;
            e.scale_metrics.scale_tail_reason = COFFEE_SHOT_SCALE_TAIL_OPEN;
        }
        send(e);
        if (trial % 2) {
            ++e.sequence;
            e.type = COFFEE_SHOT_EVENT_SCALE_UPDATE;
            e.scale_metrics.has_scale_tail_end = trial % 47 != 0;
            e.scale_metrics.scale_tail_end_us = e.event_at_us = end + 1000;
            e.scale_metrics.scale_tail_reason = COFFEE_SHOT_SCALE_TAIL_STABLE;
            send(e);
        }
        e.type = COFFEE_SHOT_EVENT_PRESSURE;
        ++e.sequence;
        e.pressure.kind = COFFEE_PRESSURE_EVENT_SAMPLE;
        e.pressure.sequence = 1;
        e.pressure.received_us = e.event_at_us = end + (trial % 3 ? 0 : 500);
        e.pressure.calibration_version = trial % 61 != 0;
        e.pressure.has_sample = e.pressure.pressure_valid = 1;
        e.pressure.has_filtered_pressure = trial % 71 != 0;
        send(e);
        send(e);
        if (!db.ready) return 2;
    }
    coffee_shot_store_close(&db);
}
