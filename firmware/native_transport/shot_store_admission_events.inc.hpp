int admission_validate_start(coffee_shot_store_t *store,
                             const coffee_shot_start_t *start) {
    if (!valid_start(start)) return SQLITE_MISUSE;
    coffee_shot_recipe_t recipe = {};
    int rc = read_recipe_by_revision(store, start->recipe_id,
        start->recipe_revision, &recipe);
    if (rc == SQLITE_NOTFOUND) {
        copy_error(store, "shot references an unknown recipe revision");
        return SQLITE_CONSTRAINT;
    }
    if (rc != SQLITE_OK) return rc;
    int64_t previous_sequence = 0;
    uint8_t status = 0;
    bool contiguous = false;
    bool has_end = false;
    rc = read_shot_sequence(store, start->id, &previous_sequence,
        &status, &contiguous, &has_end, nullptr, nullptr, nullptr, nullptr);
    if (rc == SQLITE_OK) {
        copy_error(store, "shot ID already exists");
        return SQLITE_CONSTRAINT;
    }
    return rc == SQLITE_NOTFOUND ? SQLITE_OK : rc;
}

void admission_reset_state(ShotAdmissionState *state) {
    if (state == nullptr) return;
    state->phase = kAdmissionIdle;
    state->transaction_batch = 0;
    state->minimum_duration_observed = 0;
    state->profile_trace_count = 0;
    state->stop_reason[0] = '\0';
    memset(&state->start, 0, sizeof(state->start));
}

int admission_clear_current(coffee_shot_store_t *store,
                            ShotAdmissionState *state, bool tombstone) {
    if (state == nullptr || state->phase == kAdmissionIdle) return SQLITE_OK;
    char shot_id[COFFEE_SHOT_ID_BYTES] = {};
    coffee_text_copy(shot_id, sizeof(shot_id), admission_start_data(state)->id);
    if (tombstone) admission_add_tombstone(state, shot_id);
    int rc = flush_admission_transaction(store);
    if (rc == SQLITE_OK && db(store) != nullptr)
        rc = clear_pending_rows(store, shot_id);
    if (rc != SQLITE_OK) return rc;
    admission_reset_state(state);
    return SQLITE_OK;
}

int admission_discard_current(coffee_shot_store_t *store,
                              ShotAdmissionState *state) {
    return admission_clear_current(store, state, true);
}

void admission_begin(ShotAdmissionState *state,
                     const coffee_shot_event_t *event) {
    state->start = event->start;
    state->phase = kAdmissionPending;
    state->last_sequence = event->sequence;
    state->sequence_contiguous = true;
    state->status = COFFEE_SHOT_ACTIVE;
    state->has_end = false;
    state->end_us = 0;
    state->quality_flags = 0;
    state->scale_quality_flags = 0;
    state->scale_metrics = {};
    state->preinfusion = {};
}

bool admission_event_matches(const ShotAdmissionState *state,
                             const coffee_shot_event_t *event) {
    return state->phase != kAdmissionIdle &&
        admission_same_start(*admission_start_data(state), event->start);
}

bool admission_event_finalizes(const coffee_shot_event_t *event) {
    if (event->type == COFFEE_SHOT_EVENT_TERMINAL) {
        return !event->scale_metrics.has_scale_tail_reason ||
            event->scale_metrics.scale_tail_reason !=
                COFFEE_SHOT_SCALE_TAIL_OPEN;
    }
    return event->type == COFFEE_SHOT_EVENT_SCALE_UPDATE &&
        event->scale_metrics.has_scale_tail_reason &&
        event->scale_metrics.has_scale_tail_end &&
        event->scale_metrics.scale_tail_reason != COFFEE_SHOT_SCALE_TAIL_OPEN;
}

// Keep late-only SQLite work out of the normal event owner's stack frame.
__attribute__((noinline))
int apply_late_pressure_event(coffee_shot_store_t *store,
                              const coffee_shot_event_t *event) {
    const coffee_pressure_event_t &pressure = event->pressure;
    if (!valid_pressure_event(event)) return SQLITE_MISUSE;

    int rc = begin_transaction(store);
    if (rc != SQLITE_OK) return rc;
    int64_t previous_sequence = 0;
    uint8_t current_status = 0;
    bool contiguous = false;
    bool has_end = false;
    uint64_t start_us = 0, end_us = 0, tail_end_us = 0;
    uint8_t tail_reason = 0;
    rc = read_shot_sequence(store, event->start.id, &previous_sequence,
        &current_status, &contiguous, &has_end, &start_us, &end_us,
        &tail_reason, &tail_end_us);
    if (rc == SQLITE_NOTFOUND) {
        (void)rollback_transaction(store, rc, "read late pressure shot");
        store->error[0] = '\0';
        return SQLITE_NOTFOUND;
    }
    if (rc != SQLITE_OK)
        return rollback_transaction(store, rc, "read late pressure shot");
    if (event->sequence <= static_cast<uint64_t>(previous_sequence)) {
        copy_error(store, "duplicate or reordered pressure event");
        return rollback_transaction(store, SQLITE_CONSTRAINT,
                                    "late pressure event sequence");
    }
    const bool pressure_tail_allows = has_end &&
        pressure.received_us > end_us &&
        (tail_reason == COFFEE_SHOT_SCALE_TAIL_OPEN ||
         (tail_end_us != 0 && pressure.received_us <= tail_end_us));
    if (pressure.received_us < start_us ||
        (has_end && pressure.received_us > end_us &&
         !pressure_tail_allows) ||
        (current_status == COFFEE_SHOT_INTERRUPTED && !has_end)) {
        copy_error(store, "pressure event is outside its shot interval");
        return rollback_transaction(store, SQLITE_CONSTRAINT,
                                    "late pressure event interval");
    }
    const bool prefix_expected = event->sequence ==
        static_cast<uint64_t>(previous_sequence + 1);
    const bool next_contiguous = contiguous && prefix_expected;
    rc = insert_pressure_event(store, event, prefix_expected ? 0U :
        static_cast<uint32_t>(COFFEE_PRESSURE_QUALITY_INGRESS_LOSS));
    if (rc == SQLITE_OK)
        rc = execute_cached_for_shot(store, s_admission_state->late_samples_copy,
                                     event->start.id,
                                     "copy late pressure machine intervals");
    if (rc == SQLITE_OK)
        rc = execute_cached_for_shot(store,
            s_admission_state->pressure_aggregate, event->start.id,
            "aggregate late pressure history");
    if (rc == SQLITE_OK)
        rc = update_durable_pressure_event_sequence(store, event, next_contiguous);
    if (rc == SQLITE_OK) rc = clear_pending_rows(store, event->start.id);
    if (rc != SQLITE_OK)
        return rollback_transaction(store, rc, "store late pressure event");
    return commit_transaction(store);
}

int admission_finalize(coffee_shot_store_t *store,
                       ShotAdmissionState *state) {
    if (state->phase != kAdmissionPending ||
        !state->minimum_duration_observed) {
        char shot_id[COFFEE_SHOT_ID_BYTES] = {};
        if (state->phase == kAdmissionPending)
            coffee_text_copy(shot_id, sizeof(shot_id),
                admission_start_data(state)->id);
        const int clear_rc = admission_clear_current(store, state, true);
        if (clear_rc != SQLITE_OK) return clear_rc;
        if (shot_id[0] != '\0')
            (void)delete_orphan_thermal_rows(store, shot_id);
        return COFFEE_SHOT_STORE_ADMISSION_DROPPED;
    }

    char shot_id[COFFEE_SHOT_ID_BYTES] = {};
    coffee_text_copy(shot_id, sizeof(shot_id), admission_start_data(state)->id);
    admission_add_tombstone(state, shot_id);
    state->phase = kAdmissionFinalizing;
    int rc = flush_admission_transaction(store);
    if (rc != SQLITE_OK) {
        admission_reset_state(state);
        return rc;
    }
    rc = admission_validate_start(store, admission_start_data(state));
    if (rc != SQLITE_OK) {
        (void)admission_clear_current(store, state, false);
        return rc;
    }
    rc = begin_transaction(store);
    if (rc != SQLITE_OK) {
        (void)admission_clear_current(store, state, false);
        return rc;
    }
    rc = insert_completed_shot(store, *state);
    if (rc == SQLITE_OK) rc = apply_heat_corrections(store, *state);
    if (rc == SQLITE_OK)
        rc = execute_cached_for_shot(store, state->samples_copy, shot_id,
                                     "copy staged machine intervals");
    if (rc == SQLITE_OK)
        rc = execute_cached_for_shot(store, state->thermal_samples_copy,
                                     shot_id,
                                     "copy staged thermal context");
    if (rc == SQLITE_OK)
        rc = execute_cached_for_shot(store, state->pressure_aggregate, shot_id,
                                     "aggregate pressure history");
    uint64_t tail_cadence = 0;
    if (rc == SQLITE_OK) rc = read_tail_cadence(store, shot_id, &tail_cadence);
    if (rc == SQLITE_OK)
        rc = execute_cached_for_shot_cadence(store, state->scale_aggregate,
            shot_id, tail_cadence, "aggregate scale history");
    if (rc != SQLITE_OK) {
        if (store->ready && db(store) != nullptr &&
            !sqlite3_get_autocommit(db(store)))
            (void)rollback_transaction(store, rc, "finalize staged shot");
        (void)admission_clear_current(store, state, false);
        return rc;
    }
    rc = commit_transaction(store);
    if (rc != SQLITE_OK) {
        (void)admission_clear_current(store, state, false);
        return rc;
    }
    rc = clear_pending_rows(store, shot_id);
    if (rc != SQLITE_OK) {
        (void)admission_clear_current(store, state, false);
        return rc;
    }
    admission_reset_state(state);
    return rc;
}

bool valid_thermal_event(const coffee_shot_event_t *event) {
    if (event == nullptr || event->type != COFFEE_SHOT_EVENT_THERMAL ||
        !valid_start(&event->start) || event->sequence > INT64_MAX ||
        event->event_at_us == 0 ||
        event->event_at_us > static_cast<uint64_t>(INT64_MAX)) return false;
    const coffee_shot_thermal_sample_t &sample = event->thermal;
    if (sample.phase < COFFEE_SHOT_THERMAL_PRE_CONTEXT ||
        sample.phase > COFFEE_SHOT_THERMAL_CLOSE ||
        sample.close_reason > COFFEE_SHOT_THERMAL_CLOSE_OWNER_REVOKED ||
        ((sample.phase == COFFEE_SHOT_THERMAL_CLOSE) !=
            (sample.close_reason != COFFEE_SHOT_THERMAL_CLOSE_NONE)) ||
        sample.sensor_temperature_valid > 1U ||
        sample.display_offset_valid > 1U ||
        sample.heater_request_valid > 1U ||
        sample.heater_actual_valid > 1U ||
        sample.reported_output_flow_valid > 1U ||
        sample.pump_inlet_estimate_valid > 1U ||
        sample.water_load_valid > 1U ||
        sample.pump_on > 1U || sample.valve_on > 1U ||
        sample.heater_request_permille < 0 ||
        sample.heater_request_permille > 1000 ||
        sample.heater_actual_permille < 0 ||
        sample.heater_actual_permille > 1000 ||
        sample.heater_owner_id > INT32_MAX ||
        sample.path_owner_id > INT32_MAX ||
        sample.water_load_source > COFFEE_SHOT_WATER_LOAD_REPORTED_OUTPUT ||
        sample.reported_output_flow_source >
            COFFEE_SHOT_FLOW_SOURCE_PUMP_MODEL ||
        sample.pump_inlet_estimate_source >
            COFFEE_SHOT_FLOW_SOURCE_PUMP_MODEL) return false;
    if ((!sample.reported_output_flow_valid &&
         sample.reported_output_flow_source != COFFEE_SHOT_FLOW_SOURCE_NONE) ||
        (sample.reported_output_flow_valid &&
         (sample.reported_output_flow_source !=
              COFFEE_SHOT_FLOW_SOURCE_SCALE_REPORTED ||
          sample.reported_output_flow_at_us == 0 ||
          sample.reported_output_flow_at_us > event->event_at_us)) ||
        (!sample.pump_inlet_estimate_valid &&
         sample.pump_inlet_estimate_source != COFFEE_SHOT_FLOW_SOURCE_NONE) ||
        (sample.pump_inlet_estimate_valid &&
         (sample.pump_inlet_estimate_source !=
              COFFEE_SHOT_FLOW_SOURCE_PUMP_MODEL ||
          sample.pump_inlet_estimate_at_us == 0 ||
          sample.pump_inlet_estimate_at_us > event->event_at_us)) ||
        (!sample.water_load_valid &&
         (sample.water_load_source != COFFEE_SHOT_WATER_LOAD_NONE ||
          sample.water_load_milli_g_s != 0)) ||
        (sample.water_load_valid &&
         sample.water_load_source == COFFEE_SHOT_WATER_LOAD_NONE &&
         ((sample.pump_on && sample.valve_on) ||
          sample.water_load_milli_g_s != 0)) ||
        (sample.water_load_source ==
             COFFEE_SHOT_WATER_LOAD_INITIAL_1P3_G_S &&
         (!sample.water_load_valid || !sample.pump_on || !sample.valve_on ||
          sample.water_load_milli_g_s != 1300)) ||
        (sample.water_load_source ==
             COFFEE_SHOT_WATER_LOAD_REPORTED_OUTPUT &&
         (!sample.water_load_valid || !sample.pump_on || !sample.valve_on ||
          !sample.reported_output_flow_valid ||
          sample.reported_output_flow_cg_s < 0))) return false;
    if ((sample.phase == COFFEE_SHOT_THERMAL_PRE_CONTEXT ||
         sample.phase == COFFEE_SHOT_THERMAL_LOADING) &&
        event->event_at_us >= event->start.start_monotonic_us) return false;
    if (sample.phase == COFFEE_SHOT_THERMAL_EXTRACTION &&
        event->event_at_us < event->start.start_monotonic_us) return false;
    return true;
}

int apply_thermal_event(coffee_shot_store_t *store,
                        ShotAdmissionState *state,
                        const coffee_shot_event_t *event) {
    if (!valid_thermal_event(event)) return SQLITE_MISUSE;
    const bool pending = state->phase == kAdmissionPending &&
        admission_event_matches(state, event);
    const bool provisional = state->phase == kAdmissionIdle &&
        (event->thermal.phase == COFFEE_SHOT_THERMAL_PRE_CONTEXT ||
         event->thermal.phase == COFFEE_SHOT_THERMAL_LOADING);
    if (pending || provisional) {
        int rc = begin_pending_transaction(store, state);
        if (rc != SQLITE_OK) return rc;
        rc = insert_thermal_sample(store, event, true);
        if (rc != SQLITE_OK)
            return rollback_transaction(store, rc,
                                        "stage thermal context");
        return SQLITE_OK;
    }

    int rc = SQLITE_OK;
    sqlite3_stmt *owner = state->thermal_owner_check;
    rc = reset_cached_statement(store, owner,
                                    "reset thermal shot owner lookup");
    if (rc != SQLITE_OK) return rc;
    bind_text(owner, 1, event->start.id);
    rc = sqlite3_step(owner);
    bool durable = false;
    if (rc == SQLITE_ROW) {
        durable = true;
        rc = SQLITE_DONE;
    } else if (rc != SQLITE_DONE) {
        return finish_cached_statement(store, owner, rc,
                                       "read thermal shot owner");
    }
    rc = finish_cached_statement(store, owner, rc,
                                 "read thermal shot owner");
    if (rc != SQLITE_OK || !durable) return rc;

    rc = begin_transaction(store);
    if (rc != SQLITE_OK) return rc;
    rc = insert_thermal_sample(store, event, false);
    if (rc != SQLITE_OK)
        return rollback_transaction(store, rc,
                                    "append optional thermal context");
    return commit_transaction(store);
}
