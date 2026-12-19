// Both fields are copied under the data-plane lock. The storage owner
// wakes the UI after the lock is released.
extern "C" void coffee_storage_history(uint32_t revision) {
    s_status.shot_history_revision = revision;
    s_snapshot.shot_history_revision = revision;
}

extern "C" void coffee_storage_failure(coffee_shot_store_t *store, int result) {
    record_first_shot_store_failure(result,
        coffee_shot_store_extended_error(store, result));
}

extern "C" const char *coffee_storage_detail(const coffee_shot_store_t *store) {
    return store->error;
}

extern "C" void coffee_storage_health(const coffee_shot_store_t *store,
        uint8_t state, const char *fallback) {
    set_shot_store_health(state, store->error[0] ? store->error : fallback);
}

#ifndef ESP_PLATFORM
extern "C" bool coffee_storage_deliver(coffee_shot_store_t *, void *, uint64_t *,
    const coffee_shot_event_t *, coffee_shot_loss_t *);

static inline __attribute__((always_inline))
bool deliver_shot(ShotStorage &storage, const coffee_shot_event_t *event) {
    static_assert(sizeof(storage.query) >= COFFEE_SHOT_QUERY_BYTES, "fit arena");
    return coffee_storage_deliver(&storage.db, &storage.query, &storage.retry_at_us,
                                  event, &storage.files.loss_slot());
}
#endif
