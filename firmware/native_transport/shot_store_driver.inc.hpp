extern "C" {
#ifndef ESP_PLATFORM
int coffee_db_open(void *, coffee_shot_store_t *, const char *, size_t);
void coffee_db_close(void *, coffee_shot_store_t *);
#endif
int coffee_db_extended_error(void *, coffee_shot_store_t *, int);
bool coffee_db_current(void *, const coffee_shot_store_t *);
int coffee_db_apply(void *, coffee_shot_store_t *, const coffee_shot_event_t *,
                    const coffee_shot_loss_t *);
}

static_assert(offsetof(coffee_shot_recipe_input_t, profile) ==
    ((offsetof(coffee_shot_recipe_input_t, pressurized_bloom_duration_s) + sizeof(float) +
      alignof(void *) - 1) & ~(alignof(void *) - 1)), "recipe fields prefix");
extern "C" void *storage_task_id() {
#if defined(ESP_PLATFORM)
    return xTaskGetCurrentTaskHandle();
#else
    static thread_local uint8_t token;
    return &token;
#endif
}
