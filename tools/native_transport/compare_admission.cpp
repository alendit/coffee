// Feed the same event, discard and loss streams to both real SQLite
// drivers. Record receipts and read the complete durable history afterwards.
#include "shot_store.h"
#include "pump_flow_debug.h"
#include <cstdio>
#include <cstring>
#include <initializer_list>

static coffee_shot_store_t db = {};

static void send(const coffee_shot_event_t &event) {
    const int rc = coffee_shot_store_apply_event(&db, &event);
    std::printf("%s %u %llu %u %d %d %s\n", event.start.id, event.type,
        static_cast<unsigned long long>(event.sequence),
        coffee_shot_event_has_minimum_duration(&event), rc, db.ready, db.error);
}

static void diagnostics() {
    coffee_pump_flow_debug_slot_t slot = {};
    auto &s = slot.start_snapshot;
    s.format_version = COFFEE_PUMP_FLOW_DEBUG_FORMAT_VERSION;
    std::strcpy(s.shot_id, "test-1");
    std::strcpy(s.runtime_id, "machine");
    s.posterior.delay_ms = 115;
    s.posterior.covariance_nk = -1.125f;
    s.settings.drive_exponent = 2.45f;
    s.captured_us = 20000000;
    slot.end_snapshot = s;
    slot.end_snapshot.captured_us += 4000000;
    slot.end_snapshot.posterior.delay_log_evidence[20] = -1.25f;
    slot.state = COFFEE_PUMP_FLOW_DEBUG_SLOT_READY;
    slot.end_snapshot_valid = 1;
    slot.dropped_decisions = 42;
    slot.next_sequence = 130;
    for (unsigned i = 1; i < slot.next_sequence; ++i) {
        if (i % 3) {
            auto &d = slot.decisions[slot.decision_count++];
            d.sequence = i;
            d.decision_us = 20000000 + 20000 * i;
            d.flags = i % 2 ? COFFEE_PUMP_FLOW_DEBUG_STAGED : 0;
            d.flow_error_percent = i - 45;
            d.forecast_bar = 6.125f;
            d.desired_percent = i % 100;
        } else {
            auto &c = slot.commands[slot.command_count++];
            c.sequence = i;
            c.sent_us = 20000000 + 20000 * i;
            c.acknowledged_us = c.finished_us = c.sent_us + 3242;
            c.result = COFFEE_PUMP_FLOW_DEBUG_COMMAND_ACK;
        }
    }
    const int rc = coffee_shot_store_flow_debug_write(&db, &slot);
    std::printf("debug %d %s\n", rc, db.error);
    coffee_pump_flow_debug_page_t page = {};
    for (unsigned offset = 0; offset < slot.next_sequence; offset += 13) {
        const int result = coffee_shot_store_flow_debug_page(&db, s.shot_id, offset, 13, &page);
        std::printf("debug-page %d %u %u %u\n", result, page.count, page.next_offset, page.eof);
        for (unsigned i = 0; i < page.count; ++i) {
            const auto &r = page.records[i];
            std::printf("%llu %u %u ", (unsigned long long)r.sequence, r.kind, r.payload_length);
            for (unsigned j = 0; j < r.payload_length; ++j) std::printf("%02x", r.payload[j]);
            std::puts("");
        }
    }
    std::printf("duplicate-debug %d\n", coffee_shot_store_flow_debug_write(&db, &slot));
}

static void learn() {
    coffee_stop_learning_update_t u = {};
    coffee_stop_learning_state_t stop = {};
    std::strcpy(u.profile_key, "espresso");
    u.target_cg = 4000;
    for (unsigned i = 0; i < 80; ++i) {
        if (i == 39) std::strcpy(u.profile_key, "decaf");
        std::snprintf(u.shot_id, sizeof(u.shot_id), "trial-%u", i / 2);
        u.final_yield_cg = i < 30 ? 4150 : i < 60 ? 3800 : 3992 + (i % 16);
        const int rc = i == 54 ?
            coffee_shot_store_stop_learning_reset(&db, "", &stop) :
            coffee_shot_store_stop_learning_apply(&db, &u, &stop);
        std::printf("stop %d %u %d %s %s\n", rc, stop.revision, stop.correction_cg,
            stop.profile_key, stop.last_trained_shot_id);
    }
    coffee_temperature_learning_state_t model = {};
    coffee_temperature_model_fit_t fit = {};
    std::strcpy(fit.recipe_id, "blend");
    fit.recipe_revision = 1;
    fit.sample_count = 45;
    fit.support_count = 4;
    for (unsigned i = 0; i < 32; ++i) {
        std::snprintf(fit.shot_id, sizeof(fit.shot_id), "heat-%u", i - (i == 9));
        fit.reason = i % 11;
        fit.heater_delay_ms = i * 220;
        fit.heater_gain_micro_c_s = 816420 + i;
        fit.delay_grid_index = i;
        const int rc = i == 15 ?
            coffee_shot_store_temperature_learning_reset(&db, "coffee", &model) :
            coffee_shot_store_temperature_model_fit_apply(&db, &fit, &model);
        std::printf("fit %d %u %u %u %u %u %s %s %s\n", rc, model.available, model.revision,
            model.thermal_fit_reason, model.heater_gain_micro_c_s, model.heater_delay_ms,
            model.thermal_fit_shot_id, model.last_trained_shot_id, model.profile_key);
    }
}

static void catalogue() {
    coffee_shot_recipe_input_t edit = {};
    std::strcpy(edit.id, "blend");
    std::strcpy(edit.name, "First");
    std::strcpy(edit.coffee_kind, "espresso");
    std::strcpy(edit.coffee_beans, "Blend");
    edit.coffee_weight_g = 18.5f;
    edit.grind_number = 9;
    edit.grind_letter = 'H';
    edit.target_output_g = 39.5f;
    edit.target_time_s = 28;
    coffee_shot_recipe_t recipe = {};
    auto receipt = [&](const char *name, int rc) {
        std::printf("recipe %s %d %d %s %s %u %u %u %u %s %.3f %.3f %.3f\n",
            name, rc, db.ready, db.error, recipe.id, recipe.revision, recipe.archived,
            recipe.profile_kind, recipe.stage_count, recipe.name, recipe.coffee_weight_g,
            recipe.target_output_g, recipe.bloom_duration_s);
    };
    receipt("create", coffee_shot_store_recipe_create(&db, &edit, &recipe));
    receipt("duplicate", coffee_shot_store_recipe_create(&db, &edit, &recipe));
    receipt("select", coffee_shot_store_recipe_select(&db, recipe.id, 1, &recipe));
    edit.expected_revision = 1;
    edit.preinfusion_enabled = 1;
    receipt("invalid", coffee_shot_store_recipe_revise(&db, &edit, &recipe));
    edit.preinfusion_enabled = 0;
    coffee_profile_write_t profile = {};
    profile.kind = COFFEE_RECIPE_STAGES;
    profile.program.version = COFFEE_RECIPE_PROFILE_VERSION;
    profile.program.stage_count = 1;
    profile.program.stages[0].pump = COFFEE_PROFILE_PUMP_PRESSURE;
    profile.program.stages[0].end = 6.25f;
    profile.program.finish_count = 1;
    profile.program.finish[0] = {COFFEE_PROFILE_CUP_WEIGHT, 0, COFFEE_PROFILE_FINISH, 0, 39.5f};
    char source[COFFEE_RECIPE_PROFILE_MAX_TEXT];
    for (size_t i = 0; i < sizeof(source); ++i) source[i] = 'a' + i % 23;
    profile.text = source;
    profile.text_length = sizeof(source);
    edit.profile = &profile;
    std::strcpy(edit.name, "Second");
    receipt("revise", coffee_shot_store_recipe_revise(&db, &edit, &recipe));
    receipt("stale", coffee_shot_store_recipe_revise(&db, &edit, &recipe));
    receipt("selected", coffee_shot_store_selected_recipe(&db, &recipe));
    receipt("latest", coffee_shot_store_recipe_detail(&db, recipe.id, 0, &recipe));
    coffee_profile_program_t program = {};
    receipt("stages", coffee_shot_store_recipe_select_program(&db, "blend", 2, &recipe, &program));
    std::printf("program %u %u %.3f\n", program.version, program.stage_count, program.stages[0].end);
    char restored[sizeof(source)];
    for (size_t capacity : {size_t(0), size_t(4096), sizeof(source) - 1, sizeof(source)}) {
        size_t used = 0;
        receipt("source", coffee_shot_store_recipe_profile_text(&db, &recipe, restored, capacity, &used));
        std::printf("source %zu %d\n", used, std::memcmp(source, restored, used));
    }
    std::strcpy(edit.id, "draft");
    edit.expected_revision = 0;
    profile.program = {};
    profile.kind = COFFEE_RECIPE_DRAFT;
    profile.text_length = 1;
    receipt("draft", coffee_shot_store_recipe_create(&db, &edit, &recipe));
    receipt("draft-select", coffee_shot_store_recipe_select(&db, "draft", 1, &recipe));
    receipt("stale-archive", coffee_shot_store_recipe_archive(&db, "blend", 1));
    receipt("archive", coffee_shot_store_recipe_archive(&db, "blend", 2));
    receipt("repeat-archive", coffee_shot_store_recipe_archive(&db, "blend", 2));
    receipt("fallback", coffee_shot_store_selected_recipe(&db, &recipe));
    receipt("archived", coffee_shot_store_recipe_select(&db, "blend", 2, &recipe));
    receipt("missing", coffee_shot_store_recipe_detail(&db, "missing", 0, &recipe));
    for (int filter = 0; filter < 4; ++filter) {
        coffee_shot_recipe_page_t page = {};
        do {
            const int rc = coffee_shot_store_recipe_library(&db, page.next_offset, 1,
                filter & 1, filter & 2, &page);
            std::printf("page %d %d %u %u %u %s\n", filter, rc, page.next_offset,
                page.count, page.eof, page.recipes[0].id);
            if (rc || !page.count) break;
        } while (!page.eof);
    }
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
    diagnostics();
    catalogue();
    learn();
    coffee_shot_store_close(&db);
}
