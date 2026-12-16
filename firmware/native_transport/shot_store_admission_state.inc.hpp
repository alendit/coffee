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

void release_admission_state(coffee_shot_store_t *store) {
    auto *state = coffee_db_resource(store->session, COFFEE_DB_RELEASE_STAGE);
    if (!state) return;
#if defined(ESP_PLATFORM)
    heap_caps_free(state);
#else
    free(state);
#endif
}

class AdmissionLease {
    coffee_shot_store_t *store;
public:
    explicit AdmissionLease(coffee_shot_store_t *owner) : store(owner) {}
    ~AdmissionLease() {
        coffee_db_event(store->session, COFFEE_DB_RETURN);
        if (!store->ready) {
            release_admission_state(store);
            if (coffee_db_event(store->session, COFFEE_DB_RELEASE)) release_runtime();
        }
    }
    AdmissionLease(const AdmissionLease &) = delete;
    AdmissionLease &operator=(const AdmissionLease &) = delete;
};
