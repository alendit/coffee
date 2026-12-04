

static bool temperature_fit_candidate_from_pages(
    const coffee_shot_start_t &identity, uint32_t delay_ms,
    coffee_temperature_model_fit_t *fit) {
    if (fit == nullptr || s_shot_query_result == nullptr) return false;
    memset(fit, 0, sizeof(*fit));
    coffee_temperature_model_fit_reset(&s_temperature_model_fit_workspace,
        delay_ms, identity.requested_monotonic_us);
    uint32_t offset = 0;
    bool done = false;
    while (!done) {
        coffee_shot_sample_page_t *page =
            &s_shot_query_result->temperature_fit.sample_page;
        const int rc = coffee_shot_store_recording_sample_page(
            &s_shot_store, identity.id, offset, 16U, page);
        if (rc != SQLITE_OK || !page->thermal_page_available) {
            fit->reason = COFFEE_THERMAL_FIT_MISSING_INPUT;
            return false;
        }
        for (uint16_t index = 0; index < page->thermal_count; ++index) {
            const coffee_shot_thermal_record_t &record =
                page->thermal_samples[index];
            if (record.sample.phase == COFFEE_SHOT_THERMAL_CLOSE) {
                done = true;
                break;
            }
            coffee_temperature_model_fit_observe(
                &s_temperature_model_fit_workspace, record.at_us,
                &record.sample);
        }
        offset += page->thermal_count;
        if (page->thermal_eof || page->thermal_count == 0) done = true;
    }
    const bool fitted = coffee_temperature_model_fit_finish(
        &s_temperature_model_fit_workspace, fit);
    return fitted;
}

static void __attribute__((noinline)) temperature_fit_after_close(
    const coffee_shot_event_t &event) {
    portENTER_CRITICAL(&s_lock);
    const bool reset_unresolved = s_temperature_learning_reset_unresolved;
    portEXIT_CRITICAL(&s_lock);
    if (reset_unresolved) return;
    auto &scratch = s_shot_query_result->temperature_fit;
    memset(&scratch, 0, sizeof(scratch));
    auto &fit = scratch.fit;
    auto &learned = scratch.learned;
    auto &prior = scratch.prior;
    auto &detail = scratch.detail;
    coffee_text_copy(fit.shot_id, sizeof(fit.shot_id), event.start.id);
    coffee_text_copy(fit.recipe_id, sizeof(fit.recipe_id),
        event.start.recipe_id);
    fit.recipe_revision = event.start.recipe_revision;
    if (coffee_shot_store_temperature_learning_load(&s_shot_store,
            &prior) != SQLITE_OK) {
        fit.reason = COFFEE_THERMAL_FIT_STORAGE_ERROR;
    } else if (coffee_shot_store_shot_detail(&s_shot_store, event.start.id,
            &detail) != SQLITE_OK) {
        fit.reason = COFFEE_THERMAL_FIT_MISSING_INPUT;
    } else if (detail.status == COFFEE_SHOT_INTERRUPTED) {
        fit.reason = event.thermal.close_reason ==
                COFFEE_SHOT_THERMAL_CLOSE_STEAM ||
            event.thermal.close_reason == COFFEE_SHOT_THERMAL_CLOSE_WATER ?
                COFFEE_THERMAL_FIT_MODE_PREEMPTED :
                COFFEE_THERMAL_FIT_MISSING_INPUT;
    } else if (detail.status != COFFEE_SHOT_COMPLETE) {
        fit.reason = COFFEE_THERMAL_FIT_INSUFFICIENT;
    } else {
        auto &best = scratch.best;
        uint32_t second_best_rmse = UINT32_MAX;
        uint8_t accepted_candidates = 0;
        uint8_t best_reason = COFFEE_THERMAL_FIT_INSUFFICIENT;
        uint32_t best_observed_samples = 0;
        uint16_t best_observed_support = 0;
        uint32_t best_observed_delay_index = 0;
        for (uint32_t delay_ms = 0; delay_ms <= 30000U; delay_ms += 1000U) {
            auto &candidate = scratch.candidate;
            const bool candidate_ok = temperature_fit_candidate_from_pages(
                event.start, delay_ms, &candidate);
            if (candidate.sample_count > best_observed_samples) {
                best_observed_samples = candidate.sample_count;
                best_observed_support = candidate.support_count;
                best_observed_delay_index = delay_ms / 1000U;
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
                const uint32_t prior_delay = prior.thermal_model_available ?
                    prior.heater_delay_ms : COFFEE_THERMAL_MODEL_SEED_DELAY_MS;
                if (temperature_fit_candidate_from_pages(event.start,
                        prior_delay, &gain_only)) {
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
                coffee_text_copy(fit.shot_id, sizeof(fit.shot_id),
                    event.start.id);
                coffee_text_copy(fit.recipe_id, sizeof(fit.recipe_id),
                    event.start.recipe_id);
                fit.recipe_revision = event.start.recipe_revision;
            }
        } else {
            fit.reason = best_reason;
            fit.sample_count = best_observed_samples;
            fit.support_count = best_observed_support;
            fit.delay_grid_index = best_observed_delay_index;
        }
    }
    coffee_text_copy(fit.shot_id, sizeof(fit.shot_id), event.start.id);
    coffee_text_copy(fit.recipe_id, sizeof(fit.recipe_id), event.start.recipe_id);
    fit.recipe_revision = event.start.recipe_revision;
    const int rc = coffee_shot_store_temperature_model_fit_apply(
        &s_shot_store, &fit, &learned);
    if (rc == SQLITE_OK) {
        set_temperature_learning_status(&learned, true, nullptr);
    } else {
        set_temperature_learning_status(nullptr, s_temperature_learning_loaded,
            s_shot_store.error[0] != '\0' ? s_shot_store.error :
                "thermal response fit state could not be written");
    }
}