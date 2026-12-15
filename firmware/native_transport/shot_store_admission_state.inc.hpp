ShotAdmissionState *allocate_admission_state() {
#if defined(COFFEE_SHOT_STORE_TESTING)
    if (coffee_shot_store_test_fail_admission_allocation()) return nullptr;
#endif
#if defined(ESP_PLATFORM)
    void *memory = heap_caps_malloc(sizeof(ShotAdmissionState),
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
    void *memory = malloc(sizeof(ShotAdmissionState));
#endif
    if (memory == nullptr) return nullptr;
    return new (memory) ShotAdmissionState{};
}

void finalize_admission_statements(ShotAdmissionState *state) {
    if (state == nullptr) return;
    sqlite3_stmt **statements[] = {
        &state->sample_insert, &state->thermal_insert_pending,
        &state->thermal_insert_durable, &state->thermal_owner_check,
        &state->thermal_orphan_check,
        &state->thermal_orphan_delete,
        &state->scale_insert,
        &state->pressure_insert, &state->shot_insert, &state->samples_copy,
        &state->durable_sequence, &state->durable_pressure_sequence_update,
        &state->heat_insert, &state->heat_read, &state->heat_invalidate,
        &state->thermal_samples_copy, &state->late_samples_copy,
        &state->pressure_aggregate, &state->scale_aggregate, &state->tail_cadence,
        &state->pending_delete[0], &state->pending_delete[1],
        &state->pending_delete[2], &state->pending_delete[3],
        &state->pending_delete[4],
    };
    for (sqlite3_stmt **statement : statements) {
        if (*statement == nullptr) continue;
        sqlite3_finalize(*statement);
        *statement = nullptr;
    }
}

void release_admission_state(coffee_shot_store_t *store) {
    if (admission(store) == nullptr) return;
    finalize_admission_statements(admission(store));
#if defined(ESP_PLATFORM)
    heap_caps_free(admission(store));
#else
    free(admission(store));
#endif
    store->staging = nullptr;
}

// A failed SQLite call can invalidate the connection while its caller
// still needs the in-flight admission record to finish error handling.
class AdmissionLease {
    coffee_shot_store_t *store;
public:
    explicit AdmissionLease(coffee_shot_store_t *owner) : store(owner) {
        admission(store)->applying = true;
    }
    ~AdmissionLease() {
        admission(store)->applying = false;
        if (!store->ready) release_admission_state(store);
    }
    AdmissionLease(const AdmissionLease &) = delete;
    AdmissionLease &operator=(const AdmissionLease &) = delete;
};

bool admission_same_start(const coffee_shot_start_t &left,
                          const coffee_shot_start_t &right) {
    return strcmp(left.id, right.id) == 0 &&
        strcmp(left.recipe_id, right.recipe_id) == 0 &&
        left.recipe_revision == right.recipe_revision &&
        left.preinfusion_enabled == right.preinfusion_enabled &&
        left.requested_monotonic_us == right.requested_monotonic_us &&
        left.admission_monotonic_us == right.admission_monotonic_us &&
        left.start_monotonic_us == right.start_monotonic_us;
}

bool admission_has_tombstone(const ShotAdmissionState *state,
                             const char *shot_id) {
    if (state == nullptr || shot_id == nullptr || shot_id[0] == '\0')
        return false;
    for (size_t i = 0; i < kAdmissionTombstoneCount; ++i) {
        if (state->dropped_ids[i][0] != '\0' &&
            strcmp(state->dropped_ids[i], shot_id) == 0) return true;
    }
    return false;
}

coffee_shot_start_t *admission_start_data(ShotAdmissionState *state) {
    return state == nullptr ? nullptr : &state->start;
}

const coffee_shot_start_t *admission_start_data(
    const ShotAdmissionState *state) {
    return state == nullptr ? nullptr : &state->start;
}

void admission_add_tombstone(ShotAdmissionState *state,
                             const char *shot_id) {
    if (state == nullptr || shot_id == nullptr || shot_id[0] == '\0' ||
        admission_has_tombstone(state, shot_id)) return;
    const size_t index = state->tombstone_next % kAdmissionTombstoneCount;
    coffee_text_copy(state->dropped_ids[index], sizeof(state->dropped_ids[index]),
        shot_id);
    state->tombstone_next = static_cast<uint8_t>(
        (index + 1) % kAdmissionTombstoneCount);
}

int admission_clear_current(coffee_shot_store_t *store,
                            ShotAdmissionState *state, bool tombstone);
int admission_discard_current(coffee_shot_store_t *store,
                              ShotAdmissionState *state);

bool shot_event_proves_minimum_duration(const coffee_shot_event_t *event) {
    if (event == nullptr ||
        event->event_at_us < event->start.start_monotonic_us ||
        event->event_at_us - event->start.start_monotonic_us <
            COFFEE_SHOT_MINIMUM_DURATION_US) return false;
    if (event->type == COFFEE_SHOT_EVENT_SAMPLE) {
        return event->cycle_count == 5 &&
            event->interval_end_us == event->event_at_us &&
            event->interval_start_us <= event->interval_end_us &&
            (event->quality_flags & COFFEE_SHOT_QUALITY_SEQUENCE_GAP) == 0;
    }
    if (event->type == COFFEE_SHOT_EVENT_TERMINAL) {
        return event->expected_sequence == event->sequence &&
            (event->terminal_status == COFFEE_SHOT_COMPLETE ||
             event->terminal_status == COFFEE_SHOT_INCOMPLETE);
    }
    return false;
}
