// All delay trials consume the same rows in trace order, including the
// off-grid prior used by the quantized-RMSE tie break.
static bool __attribute__((noinline)) temperature_fit_page(ShotStorage &storage) {
    auto &scratch = storage.query.temperature_fit;
    uint16_t count = 0;
    uint8_t eof = 0;
    const int rc = coffee_shot_store_thermal_page(&storage.db, scratch.start.id,
        scratch.next_index, 0, storage.fit_page_rows, false, scratch.rows, &count, &eof);
    if (rc != SQLITE_OK) {
        scratch.fit.reason = COFFEE_THERMAL_FIT_MISSING_INPUT;
        return true;
    }
    for (uint16_t i = 0; i < count; ++i) {
        const auto &record = scratch.rows[i];
        if (record.sample.phase == COFFEE_SHOT_THERMAL_CLOSE) return true;
        for (auto &trial : scratch.trials)
            coffee_temperature_model_fit_observe(&trial, record.at_us, &record.sample);
        scratch.next_index = record.trace_index + 1U;
    }
    return eof || count == 0;
}

static void temperature_fit_select(ShotStorage &storage) {
    auto &scratch = storage.query.temperature_fit;
    auto &fit = scratch.fit;
    auto &best = scratch.best;
    uint32_t second_best_rmse = UINT32_MAX;
    uint8_t accepted_candidates = 0;
    uint8_t best_reason = COFFEE_THERMAL_FIT_INSUFFICIENT;
    uint32_t best_observed_samples = 0;
    uint16_t best_observed_support = 0;
    uint32_t best_observed_delay_index = 0;
    for (unsigned index = 0; index < storage.delay_candidates; ++index) {
        auto &candidate = scratch.candidate;
        candidate = {};
        const bool candidate_ok = coffee_temperature_model_fit_finish(
            &scratch.trials[index], &candidate);
        if (candidate.sample_count > best_observed_samples) {
            best_observed_samples = candidate.sample_count;
            best_observed_support = candidate.support_count;
            best_observed_delay_index = index;
        }
        if (candidate_ok) {
            ++accepted_candidates;
            if (candidate.rmse_milli_c < best.rmse_milli_c ||
                best.reason != COFFEE_THERMAL_FIT_ACCEPTED) {
                if (best.reason == COFFEE_THERMAL_FIT_ACCEPTED)
                    second_best_rmse = best.rmse_milli_c;
                best = candidate;
            } else if (static_cast<uint32_t>(candidate.rmse_milli_c) <
                       second_best_rmse) {
                second_best_rmse = candidate.rmse_milli_c;
            }
        } else if (best_reason == COFFEE_THERMAL_FIT_INSUFFICIENT ||
                   candidate.reason == COFFEE_THERMAL_FIT_MISSING_INPUT ||
                   candidate.reason == COFFEE_THERMAL_FIT_DEGENERATE ||
                   candidate.reason == COFFEE_THERMAL_FIT_UNPHYSICAL) {
            best_reason = candidate.reason;
        }
    }
    if (best.reason == COFFEE_THERMAL_FIT_ACCEPTED) {
        /* Recorded temperatures are quantized to 1mC. If the delay
         * candidates cannot be separated by that resolution, retain the
         * prior delay and still use an identifiable gain fit. */
        if (accepted_candidates >= 2U &&
            second_best_rmse != UINT32_MAX &&
            second_best_rmse <=
                static_cast<uint32_t>(best.rmse_milli_c) + 1U) {
            auto &gain_only = scratch.candidate;
            gain_only = {};
            const auto &prior_trial = scratch.trials[storage.delay_candidates];
            const uint32_t prior_delay = prior_trial.heater_delay_ms;
            if (coffee_temperature_model_fit_finish(&prior_trial, &gain_only)) {
                fit = gain_only;
                fit.reason = COFFEE_THERMAL_FIT_DELAY_UNIDENTIFIABLE;
                fit.heater_delay_ms = prior_delay;
                fit.delay_grid_index = prior_delay / 1000U;
            } else {
                fit.reason = gain_only.reason == COFFEE_THERMAL_FIT_NONE ?
                    COFFEE_THERMAL_FIT_DEGENERATE : gain_only.reason;
                fit.rmse_milli_c = gain_only.rmse_milli_c;
                fit.support_count = gain_only.support_count;
                fit.sample_count = gain_only.sample_count;
                fit.delay_grid_index = prior_delay / 1000U;
            }
        } else {
            fit = best;
        }
    } else {
        fit.reason = best_reason;
        fit.sample_count = best_observed_samples;
        fit.support_count = best_observed_support;
        fit.delay_grid_index = best_observed_delay_index;
    }
}

// Return to the recording queue after each page. No open SQL statement or
// transaction spans a yield, and no other query can reuse scratch mid-fit.
static void __attribute__((noinline)) temperature_fit_after_close(ShotStorage &storage) {
    portENTER_CRITICAL(&s_lock);
    const bool reset_unresolved = s_temperature_learning_reset_unresolved;
    portEXIT_CRITICAL(&s_lock);
    storage.fit_pending = false;
    if (reset_unresolved || !storage.db.ready) return;
    auto &scratch = storage.query.temperature_fit;
    auto &fit = scratch.fit;
    auto &learned = scratch.learned;
    const auto &start = scratch.start;
    if (scratch.next_index == 0) {
        auto &prior = scratch.prior;
        auto &detail = scratch.detail;
        fit = {};
        scratch.best = {};
        if (coffee_shot_store_temperature_learning_load(&storage.db,
                &prior) != SQLITE_OK) {
            fit.reason = COFFEE_THERMAL_FIT_STORAGE_ERROR;
        } else if (coffee_shot_store_shot_detail(&storage.db, start.id,
                &detail) != SQLITE_OK) {
            fit.reason = COFFEE_THERMAL_FIT_MISSING_INPUT;
        } else if (detail.status == COFFEE_SHOT_INTERRUPTED) {
            fit.reason = scratch.close_reason == COFFEE_SHOT_THERMAL_CLOSE_STEAM ||
                scratch.close_reason == COFFEE_SHOT_THERMAL_CLOSE_WATER ?
                    COFFEE_THERMAL_FIT_MODE_PREEMPTED :
                    COFFEE_THERMAL_FIT_MISSING_INPUT;
        } else if (detail.status != COFFEE_SHOT_COMPLETE) {
            fit.reason = COFFEE_THERMAL_FIT_INSUFFICIENT;
        } else {
            const uint32_t prior_delay = prior.thermal_model_available ?
                prior.heater_delay_ms : COFFEE_THERMAL_MODEL_SEED_DELAY_MS;
            for (unsigned i = 0; i <= storage.delay_candidates; ++i)
                coffee_temperature_model_fit_reset(&scratch.trials[i],
                    i == storage.delay_candidates ? prior_delay : i * 1000U,
                    start.requested_monotonic_us);
        }
    }
    if (fit.reason == COFFEE_THERMAL_FIT_NONE) {
        if (!temperature_fit_page(storage)) {
            storage.fit_pending = true;
            return;
        }
        if (fit.reason == COFFEE_THERMAL_FIT_NONE) temperature_fit_select(storage);
    }
    coffee_text_copy(fit.shot_id, sizeof(fit.shot_id), start.id);
    coffee_text_copy(fit.recipe_id, sizeof(fit.recipe_id), start.recipe_id);
    fit.recipe_revision = start.recipe_revision;
    const int rc = coffee_shot_store_temperature_model_fit_apply(
        &storage.db, &fit, &learned);
    if (rc == SQLITE_OK) {
        set_temperature_learning_status(&learned, true, nullptr);
    } else {
        set_temperature_learning_status(nullptr, s_temperature_learning_loaded,
            storage.db.error[0] != '\0' ? storage.db.error :
                "thermal response fit state could not be written");
    }
}
