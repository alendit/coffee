extern "C" int coffee_shot_store_apply_event(
    coffee_shot_store_t *store, const coffee_shot_event_t *event) {
    if (store == nullptr || !store->ready || event == nullptr) return SQLITE_MISUSE;
    return coffee_db_apply(storage_task_id(), store, event, nullptr);
}

extern "C" int coffee_shot_store_apply_loss(
    coffee_shot_store_t *store, const coffee_shot_loss_t *loss) {
    if (store == nullptr || !store->ready || loss == nullptr) return SQLITE_MISUSE;
    return coffee_db_apply(storage_task_id(), store, nullptr, loss);
}
