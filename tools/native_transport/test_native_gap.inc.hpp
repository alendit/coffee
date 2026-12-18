// Use the measured interruption times and cup weights. Intermediate samples
// and the continuation to the predictive threshold are synthetic.
struct GapHistory {
    bool reject;
    unsigned gaps;
    unsigned terminals;
    uint64_t end_us;
};

static bool record_gap_case(void *context, coffee_shot_event_t *event, uint32_t *) {
    auto &history = *static_cast<GapHistory *>(context);
    if (history.reject) return false;
    if (event->type == COFFEE_SHOT_EVENT_QUALITY &&
        (event->quality_flags & COFFEE_SHOT_QUALITY_TELEMETRY_GAP)) {
        assert(!(event->quality_flags & COFFEE_SHOT_QUALITY_STALE_MACHINE));
        ++history.gaps;
    }
    if (event->type == COFFEE_SHOT_EVENT_TERMINAL) {
        assert(event->terminal_status == COFFEE_SHOT_INCOMPLETE);
        assert(event->quality_flags & COFFEE_SHOT_QUALITY_TELEMETRY_GAP);
        ++history.terminals;
        history.end_us = event->event_at_us;
    }
    return true;
}

static void native_gap_cases() {
    constexpr uint64_t start = 10000000;
    constexpr uint64_t timings[] = {6176463ULL, 40303096ULL};
    for (unsigned mode = 0; mode < 3; ++mode) {
        for (const uint64_t elapsed : timings) {
            const uint64_t gap = start + elapsed;
            const int32_t weight = elapsed < 10000000 ? 90 : 2290;
            GapHistory history{};
            history.reject = mode == 2;
            TelemetryState state{};
            auto &recorder = state.shot_recorder;
            if (mode != 0) recorder.configure(record_gap_case, &history, nullptr, nullptr);
            s_brew_observations.begin_stop_input_run_locked(19, 1000, 10);
            state.stop_input_run_active = true;
            state.stop_input_run_generation = 19;
            state.stop_input_lifecycle_epoch =
                s_brew_observations.stop_input_run_locked().lifecycle_epoch;
            state.stop_input_admission_us = 1000;
            feed_scale(&recorder, COFFEE_SHOT_SCALE_QUALITY,
                COFFEE_SHOT_SCALE_REASON_DEVICE_SELECTION, start - 800000, 1, 0, 0);
            feed_scale(&recorder, COFFEE_SHOT_SCALE_QUALITY,
                COFFEE_SHOT_SCALE_REASON_STREAM_READY, start - 700000, 2, 0, 0);
            uint32_t seq = 2;
            auto sample = [&](uint64_t at, int32_t delta) {
                feed_scale(&recorder, COFFEE_SHOT_SCALE_SAMPLE, 0, at, ++seq, 500 + delta, 100);
            };
            for (uint64_t at = start - 600000; at < start; at += 100000) sample(at, 0);
            coffee_shot_start_t pinned{};
            strcpy(pinned.id, "kimbo");
            strcpy(pinned.recipe_id, "cremina");
            pinned.recipe_revision = 1;
            recorder.native_request(start - 200000, pinned.id, &pinned);
            recorder.native_admission(start - 100000);
            recorder.native_start(start);
            state.cycle.seed().native_shot_start_us = state.cycle.seed().shot_started_us = start;
            state.cycle.seed().native_shot_timer_owned = state.cycle.seed().suppress_egress_brew_edges = true;
            state.brew_input.timer_known = 1;
            state.brew_input.timer_state = COFFEE_MACHINE_TIMER_SHOT;
            state.brew_input.gicar_known = state.brew_input.lcc_known = 1;
            state.brew_input.last_gicar_rx_us = state.brew_input.last_lcc_rx_us = gap;
            state.brew_input.brew_button_rx_us = gap;
            s_recipes.seed_status().request.valid = 1;
            s_recipes.seed_status().request.execution_start_us = start;
            s_recipes.seed_status().request.profile_kind = COFFEE_RECIPE_STAGES;
            strcpy(s_recipes.seed_status().request.shot_id, pinned.id);
            s_recipes.seed_requested().yield_g = 36;
            s_recipes.seed_status().live_valid = false;
            for (uint64_t at = start + 100000; at < gap; at += 100000)
                sample(at, weight * (at - start) / elapsed);
            sample(gap, weight);
            fake_now_us = gap;
            telemetry_gicar_egress_gap(&state, gap);
            telemetry_gicar_egress_gap(&state, gap);
            assert(state.cycle->native_shot_timer_owned && state.cycle->shot_started_us == start);
            assert(state.brew_input.telemetry_gap_generation == 0);
            assert(!history.terminals && history.gaps == (mode == 1 ? 1U : 0U));
            publish_shot_live_status(&state);
            coffee_stop_input_snapshot_t stop{};
            assert(s_brew_observations.copy_stop_input_locked(19, &stop));
            assert(stop.ready && stop.target_valid && stop.target_output_g == 36 &&
                   stop.profile_yield_requested && stop.scale_sample_valid);
            coffee_brew_runtime_snapshot_t shot{};
            s_brew_observations.copy_runtime_projection_locked(s_status, &shot);
            assert(shot.shot_live.phase == COFFEE_SHOT_LIVE_MACHINE &&
                   !strcmp(shot.shot_live.shot_id, pinned.id) &&
                   shot.shot_live.start_monotonic_us == start &&
                   shot.shot_live.last_weight_delta_cg == weight &&
                   shot.shot_live.has_last_weight_delta &&
                   shot.pump_measurements.scale_valid &&
                   !shot.pump_measurements.machine_stop_observed);
            if (weight == 2290) {
                BrewTimePriority pace{};
                const float target = pace.target(stop.target_output_g, 50, elapsed / 1e6f,
                    shot.shot_live.last_weight_delta_cg / 100.f, [](float) { return 5.f; });
                assert(fabsf(target - 1.351f) < 0.001f);
            }
            auto predict = [&]() {
                coffee_brew_output_stop_decision_t decision{};
                coffee_brew_output_stop_calculate(stop.target_valid, stop.target_output_g,
                    stop.shot_live.has_last_weight_delta, stop.shot_live.last_weight_delta_cg,
                    stop.shot_reported_flow_cg_s, stop.scale_sequence == seq,
                    0, 500, 0, &decision);
                assert(decision.prediction_valid);
                return decision.threshold_crossed;
            };
            assert(!predict());
            // Continue without a forwarded cycle. New scale input must still
            // advance both observations on the original shot and epoch.
            const uint32_t epoch = stop.shot_live.scale_flow_epoch;
            fake_now_us += 100000;
            sample(fake_now_us, 3550);
            publish_shot_live_status(&state);
            assert(s_brew_observations.copy_stop_input_locked(19, &stop));
            assert(stop.shot_live.scale_flow_epoch == epoch &&
                   stop.shot_live.last_weight_delta_cg == 3550 && predict());
            strcpy(s_recipes.seed_status().request.shot_id, "other");
            publish_shot_live_status(&state);
            assert(s_brew_observations.copy_stop_input_locked(19, &stop) && !stop.target_valid);
            recorder.native_stop(fake_now_us, COFFEE_SHOT_COMPLETE);
            assert(history.terminals == (mode == 1 ? 1U : 0U));
            if (mode == 1) assert(history.end_us == fake_now_us);
        }
    }
}
