__attribute__((noinline))
uint8_t storage_task_capture_batch(bool mounted) {
    coffee_capture_record_t record = {};
    bool had_record = false;
    bool did_storage_operation = false;
    for (unsigned i = 0; i < 4; ++i) {
        if (!coffee_uart_storage_pop(&record)) break;
        had_record = true;
        if (mounted) {
            storage_set_operation("capture-write");
            write_record(record);
            did_storage_operation = true;
        }
    }
    return (had_record ? kStorageWorkHadRecord : 0U) |
           (did_storage_operation ? kStorageWorkDidOperation : 0U);
}

// Keep serialized event, loss and query scratch in separate stack frames.
__attribute__((noinline))
uint8_t storage_task_shot_event_batch(bool mounted) {
    uint8_t result = 0;
    for (unsigned i = 0; i < 4 && mounted && s_shot_store_ready; ++i) {
        coffee_shot_event_t event = {};
        if (s_shot_event_queue == nullptr ||
            xQueueReceive(s_shot_event_queue, &event, 0) != pdTRUE) break;
        result |= kStorageWorkHadRecord | kStorageWorkDidOperation;
        storage_set_operation("shot-record");
        process_shot_store_event(event);
        if (!s_shot_store_ready) break;
    }
    return result;
}

__attribute__((noinline))
bool storage_task_shot_loss_batch(bool mounted) {
    if (mounted && s_shot_store_ready && process_shot_loss_latch()) {
        storage_set_operation("shot-loss-recovery");
        return true;
    }
    return false;
}

__attribute__((noinline))
bool storage_task_shot_query_batch(bool mounted) {
    if (!mounted || !s_shot_store_ready || s_shot_job_queue == nullptr) {
        return false;
    }
    coffee_shot_request_t shot_request = {};
    if (xQueueReceive(s_shot_job_queue, &shot_request, 0) != pdTRUE) {
        return false;
    }
    storage_set_operation("shot-query");
    process_shot_request(shot_request);
    if (shot_request.recipe.profile != nullptr)
        heap_caps_free(const_cast<coffee_profile_write_t *>(shot_request.recipe.profile));
    return true;
}

__attribute__((noinline))
uint8_t storage_task_shot_batch(bool mounted) {
    uint8_t result = storage_task_shot_event_batch(mounted);
    if (storage_task_shot_loss_batch(mounted)) {
        result |= kStorageWorkDidOperation;
    }
    if (storage_task_shot_query_batch(mounted)) {
        result |= kStorageWorkHadRecord | kStorageWorkDidOperation;
    }
    return result;
}

__attribute__((noinline))
bool storage_task_log_batch(bool mounted) {
    LogRequest request = {};
    if (s_log_queue == nullptr ||
        xQueueReceive(s_log_queue, &request, 0) != pdTRUE) return false;
    storage_set_operation("log-range");
    if (mounted) {
        complete_log_request(request);
    } else {
        set_job(request.job_id, 3, "storage is unavailable");
    }
    return true;
}

__attribute__((noinline))
bool storage_task_resource_history_batch(bool mounted) {
    ResourceHistoryBuffer *buffer = resource_history_pop();
    if (buffer == nullptr) return false;
    storage_set_operation("resource-history");
    if (!mounted) {
        resource_history_drop("storage is unavailable", true);
    } else {
        const uint64_t write_started = now_us();
        coffee_resource_history_result_t result =
            coffee_resource_history_append(kLogDirectory, buffer->line,
                                           buffer->length);
        const uint64_t write_duration = now_us() - write_started;
        portENTER_CRITICAL(&s_lock);
        s_status.resource_history_last_write_us = write_duration;
        if (write_duration > s_status.resource_history_max_write_us)
            s_status.resource_history_max_write_us = write_duration;
        portEXIT_CRITICAL(&s_lock);
        if (!result.okay) {
            resource_history_drop(result.error, true);
        } else {
            portENTER_CRITICAL(&s_lock);
            ++s_status.resource_history_rows;
            if (result.recovered_tail)
                ++s_status.resource_history_recovered_tails;
            s_status.resource_history_state = 1;
            s_status.resource_history_error[0] = '\0';
            portEXIT_CRITICAL(&s_lock);
            refresh_catalog();
        }
    }
    resource_history_release(buffer);
    return true;
}

static int8_t flow_debug_storage_ready_slot(
    const coffee_pump_flow_debug_slot_t *slots) {
    if (slots == nullptr) return -1;
    int8_t selected = -1;
    portENTER_CRITICAL(&s_lock);
    if (!s_pump_strength.shot_active) {
        for (uint8_t index = 0;
             index < COFFEE_PUMP_FLOW_DEBUG_SLOT_COUNT; ++index) {
            if (slots[index].state == COFFEE_PUMP_FLOW_DEBUG_SLOT_READY) {
                selected = static_cast<int8_t>(index);
                break;
            }
        }
    }
    portEXIT_CRITICAL(&s_lock);
    return selected;
}

static bool storage_optional_work_deferred(void) {
    bool native_request_active = false;
    bool pump_shot_active = false;
    portENTER_CRITICAL(&s_lock);
    native_request_active = s_native_request_snapshot.valid != 0U;
    pump_shot_active = s_pump_strength.shot_active != 0U;
    portEXIT_CRITICAL(&s_lock);
    const uint32_t shot_event_queue_depth = s_shot_event_queue == nullptr ? 0U :
        uxQueueMessagesWaiting(s_shot_event_queue);
    return native_request_active || pump_shot_active ||
        shot_event_queue_depth != 0U;
}

// Keep steady-state queue scratch out of the loop and its OTA confirmation path.
__attribute__((noinline))
void storage_task_loop(bool mounted, uint64_t retry_at,
                       uint64_t flush_deadline) {
    for (;;) {
        uint8_t work = (!mounted || !storage_optional_work_deferred()) ?
            storage_task_capture_batch(mounted) : 0U;
        bool had_record = (work & kStorageWorkHadRecord) != 0;
        bool did_storage_operation =
            (work & kStorageWorkDidOperation) != 0;
        work = storage_task_shot_batch(mounted);
        had_record = had_record ||
            (work & kStorageWorkHadRecord) != 0;
        did_storage_operation = did_storage_operation ||
            (work & kStorageWorkDidOperation) != 0;
        coffee_pump_flow_debug_slot_t *flow_debug_slots =
            __atomic_load_n(&s_pump_flow_debug_slots, __ATOMIC_ACQUIRE);
        if (mounted && !storage_optional_work_deferred() &&
            s_shot_store_ready && s_shot_store.ready &&
            flow_debug_slots != nullptr) {
            const int8_t ready_slot =
                flow_debug_storage_ready_slot(flow_debug_slots);
            if (ready_slot >= 0) {
                storage_set_operation("flow-debug-store");
                const int rc = coffee_shot_store_flow_debug_write(
                    &s_shot_store,
                    &flow_debug_slots[static_cast<uint8_t>(ready_slot)]);
                if (rc == SQLITE_OK) {
                    portENTER_CRITICAL(&s_lock);
                    flow_debug_slots[
                        static_cast<uint8_t>(ready_slot)].state =
                            COFFEE_PUMP_FLOW_DEBUG_SLOT_FREE;
                    s_pump_flow_debug_error[0] = '\0';
                    portEXIT_CRITICAL(&s_lock);
                    did_storage_operation = true;
                } else if (rc != SQLITE_BUSY) {
                    portENTER_CRITICAL(&s_lock);
                    if (s_pump_flow_debug_storage_errors != UINT32_MAX)
                        ++s_pump_flow_debug_storage_errors;
                    coffee_text_copy(s_pump_flow_debug_error,
                        sizeof(s_pump_flow_debug_error),
                        "flow debug store failed");
                    flow_debug_slots[
                        static_cast<uint8_t>(ready_slot)].state =
                            COFFEE_PUMP_FLOW_DEBUG_SLOT_FREE;
                    portEXIT_CRITICAL(&s_lock);
                    did_storage_operation = true;
                }
            }
        }
        if ((!mounted || !storage_optional_work_deferred()) &&
            storage_task_log_batch(mounted)) {
            did_storage_operation = true;
        }
        if ((!mounted || !storage_optional_work_deferred()) &&
            storage_task_resource_history_batch(mounted)) {
            did_storage_operation = true;
        }
        if (s_ota_queue != nullptr &&
            xQueueReceive(s_ota_queue, &s_storage_ota_command, 0) == pdTRUE) {
            process_ota_command(s_storage_ota_command, mounted);
            did_storage_operation = true;
        }
        uint64_t now = now_us();
        if (mounted && !storage_optional_work_deferred() &&
            now >= flush_deadline) {
            storage_set_operation("log-flush");
            flush_log();
            flush_deadline = now + 1000000ULL;
            did_storage_operation = true;
        }
        if (!mounted && now >= retry_at) {
            storage_set_operation("storage-mount");
            mounted = initialize_storage(false);
            storage_sample_stack();
            storage_set_operation(mounted ? "idle" : "storage-degraded");
            retry_at = now_us() + 5000000ULL;
            did_storage_operation = true;
        }
        if (mounted && !s_shot_store_ready &&
            now >= s_shot_store_retry_at_us) {
            storage_set_operation("shot-database-open");
            initialize_shot_store(false);
            did_storage_operation = true;
        }
        if (did_storage_operation) {
            storage_sample_stack();
            storage_set_operation("idle");
        }
        uint32_t depth = 0, high_water = 0, dropped = 0;
        coffee_uart_storage_queue_snapshot(&depth, &high_water, &dropped);
        uint32_t shot_depth = s_shot_event_queue == nullptr ? 0 :
            uxQueueMessagesWaiting(s_shot_event_queue);
        uint32_t resource_depth = s_resource_ready_queue == nullptr ? 0 :
            uxQueueMessagesWaiting(s_resource_ready_queue);
        portENTER_CRITICAL(&s_lock);
        s_status.storage_queue_depth = depth;
        s_status.storage_queue_high_water = high_water;
        s_status.storage_dropped_records = dropped;
        s_status.shot_queue_depth = shot_depth;
        s_status.shot_queue_high_water = s_shot_event_queue_high_water;
        s_status.shot_queue_dropped = s_shot_events_dropped;
        s_status.resource_history_queue_depth = resource_depth;
        if (resource_depth > s_status.resource_history_queue_high_water)
            s_status.resource_history_queue_high_water = resource_depth;
        portEXIT_CRITICAL(&s_lock);
        if (!had_record) {
            vTaskDelay(pdMS_TO_TICKS(10));
        }
    }
}

void storage_task(void *) {
    coffee_startup_diagnostics_checkpoint(
        "storage_task_enter", "storage", "enter", nullptr);
    storage_set_operation("storage-mount");
    bool mounted = initialize_storage(true);
    storage_sample_stack();
    coffee_startup_diagnostics_checkpoint(
        "storage_initialization_returned", "storage",
        mounted ? "ok" : "degraded",
        mounted ? nullptr : "storage initialization failed");
    storage_set_operation(mounted ? "idle" : "storage-degraded");
    const uint64_t retry_at = now_us() + 5000000ULL;
    const uint64_t flush_deadline = now_us() + 1000000ULL;
    storage_task_loop(mounted, retry_at, flush_deadline);
}
