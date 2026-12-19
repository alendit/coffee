static void release_scale_queues(QueueHandle_t callback,
                                 QueueHandle_t request,
                                 uint8_t *callback_storage,
                                 uint8_t *request_storage) {
    if (callback != NULL) vQueueDelete(callback);
    if (request != NULL) vQueueDelete(request);
    memset(&callback_queue_control, 0, sizeof(callback_queue_control));
    memset(&request_queue_control, 0, sizeof(request_queue_control));
    if (callback_storage != NULL) heap_caps_free(callback_storage);
    if (request_storage != NULL) heap_caps_free(request_storage);
}

static bool create_scale_queues(QueueHandle_t *callback_out,
                                QueueHandle_t *request_out,
                                uint8_t **callback_storage_out,
                                uint8_t **request_storage_out) {
    *callback_out = NULL;
    *request_out = NULL;
    *callback_storage_out = NULL;
    *request_storage_out = NULL;
    uint8_t *callback_storage = (uint8_t *)heap_caps_aligned_alloc(
        portBYTE_ALIGNMENT,
        COFFEE_BLE_CALLBACK_QUEUE_DEPTH * sizeof(callback_event_t),
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (callback_storage == NULL) return false;
    uint8_t *request_storage = (uint8_t *)heap_caps_aligned_alloc(
        portBYTE_ALIGNMENT,
        COFFEE_BLE_REQUEST_QUEUE_DEPTH * sizeof(owner_request_t),
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (request_storage == NULL) {
        release_scale_queues(NULL, NULL, callback_storage, NULL);
        return false;
    }

    QueueHandle_t callback = xQueueCreateStatic(
        COFFEE_BLE_CALLBACK_QUEUE_DEPTH, sizeof(callback_event_t),
        callback_storage, &callback_queue_control);
    QueueHandle_t request = callback == NULL ? NULL : xQueueCreateStatic(
        COFFEE_BLE_REQUEST_QUEUE_DEPTH, sizeof(owner_request_t),
        request_storage, &request_queue_control);
    if (callback == NULL || request == NULL) {
        release_scale_queues(callback, request, callback_storage,
                             request_storage);
        return false;
    }
    *callback_out = callback;
    *request_out = request;
    *callback_storage_out = callback_storage;
    *request_storage_out = request_storage;
    return true;
}

static void release_published_scale_queues(void) {
    QueueHandle_t callback = NULL;
    QueueHandle_t request = NULL;
    uint8_t *callback_storage = NULL;
    uint8_t *request_storage = NULL;
    portENTER_CRITICAL(&owner_mux);
    callback = callback_queue;
    request = request_queue;
    callback_storage = callback_queue_storage;
    request_storage = request_queue_storage;
    callback_queue = NULL;
    request_queue = NULL;
    callback_queue_storage = NULL;
    request_queue_storage = NULL;
    portEXIT_CRITICAL(&owner_mux);
    release_scale_queues(callback, request, callback_storage,
                         request_storage);
}

static void reset_retryable_start_error(int error) {
    const uint64_t failed_at_us = (uint64_t)esp_timer_get_time();
    portENTER_CRITICAL(&owner_mux);
    coffee_scale_lifecycle_init(&lifecycle);
    lifecycle.stage = COFFEE_SCALE_STAGE_MANAGER_TASK;
    lifecycle.error_code = error;
    last_runtime_error = error;
    last_runtime_stage = COFFEE_SCALE_STAGE_MANAGER_TASK;
    startup_started_us = 0;
    stage_started_us = failed_at_us;
    manager_task_handle = NULL;
    portEXIT_CRITICAL(&owner_mux);
}

static mp_obj_t coffee_ble_start(void) {
    ensure_initialized();
    uint32_t internal_free = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    uint32_t internal_largest = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    uint32_t psram_free = heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    uint32_t psram_largest = heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    uint64_t request_started_us = (uint64_t)esp_timer_get_time();
    bool initial_device_set = false;
    ble_addr_t initial_device = { 0 };
    portENTER_CRITICAL(&owner_mux);
    bool fresh = coffee_scale_lifecycle_request_start(&lifecycle);
    if (!fresh) {
        portEXIT_CRITICAL(&owner_mux);
        return status_object();
    }
    lifecycle.error_code = 0;
    lifecycle.stage = COFFEE_SCALE_STAGE_NONE;
    last_runtime_error = 0;
    last_runtime_stage = COFFEE_SCALE_STAGE_NONE;
    start_internal_free = internal_free;
    start_internal_largest = internal_largest;
    start_psram_free = psram_free;
    start_psram_largest = psram_largest;
    initial_device_set = remembered_device_set;
    initial_device = remembered_device;
    startup_started_us = request_started_us;
    stage_started_us = startup_started_us;
    portEXIT_CRITICAL(&owner_mux);

    QueueHandle_t callback_candidate = NULL;
    QueueHandle_t request_candidate = NULL;
    uint8_t *callback_storage_candidate = NULL;
    uint8_t *request_storage_candidate = NULL;
    if (!create_scale_queues(&callback_candidate, &request_candidate,
                             &callback_storage_candidate,
                             &request_storage_candidate)) {
        reset_retryable_start_error(ESP_ERR_NO_MEM);
        return status_object();
    }
    portENTER_CRITICAL(&owner_mux);
    callback_queue = callback_candidate;
    request_queue = request_candidate;
    callback_queue_storage = callback_storage_candidate;
    request_queue_storage = request_storage_candidate;
    portEXIT_CRITICAL(&owner_mux);

    if (initial_device_set) {
        coffee_submit_scale_quality(COFFEE_SHOT_SCALE_REASON_DEVICE_SELECTION,
            request_started_us, 0, 0, initial_device.type,
            initial_device.val, 0, 0);
    }
    if (!startup_timer_created) {
        const esp_timer_create_args_t timer_args = {
            .callback = startup_deadline_callback,
            .arg = NULL,
            .dispatch_method = ESP_TIMER_TASK,
            .name = "scale_start_deadline",
            .skip_unhandled_events = false,
        };
        esp_err_t timer_error = esp_timer_create(&timer_args, &startup_timer);
        if (timer_error != ESP_OK) {
            release_published_scale_queues();
            reset_retryable_start_error(timer_error);
            return status_object();
        }
        startup_timer_created = true;
    }
    uint64_t timer_now_us = (uint64_t)esp_timer_get_time();
    uint64_t deadline_us = startup_started_us + COFFEE_BLE_STARTUP_DEADLINE_US;
    uint64_t remaining_us = deadline_us > timer_now_us ?
        deadline_us - timer_now_us : 1;
    esp_err_t timer_start_error = esp_timer_start_once(startup_timer,
        remaining_us);
    if (timer_start_error != ESP_OK) {
        (void)esp_timer_stop(startup_timer);
        release_published_scale_queues();
        reset_retryable_start_error(timer_start_error);
        return status_object();
    }
    BaseType_t task_result = xTaskCreateWithCaps(coffee_scale_task,
        COFFEE_BLE_MANAGER_TASK_NAME, COFFEE_BLE_MANAGER_STACK_BYTES,
        (void *)&scale_driver,
        COFFEE_BLE_MANAGER_PRIORITY, &manager_task_handle,
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (task_result != pdPASS) {
        (void)esp_timer_stop(startup_timer);
        release_published_scale_queues();
        reset_retryable_start_error(ESP_ERR_NO_MEM);
    }
    return status_object();
}
