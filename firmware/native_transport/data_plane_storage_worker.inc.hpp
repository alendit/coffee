__attribute__((noinline))
uint8_t storage_task_capture_batch(StorageFiles &files, bool mounted) {
    coffee_capture_record_t record = {};
    bool had_record = false;
    bool did_storage_operation = false;
    for (unsigned i = 0; i < 4; ++i) {
        if (!coffee_uart_storage_pop(&record)) break;
        had_record = true;
        if (mounted) {
            storage_set_operation("capture-write");
            write_record(record, files);
            did_storage_operation = true;
        }
    }
    return (had_record ? kStorageWorkHadRecord : 0U) |
           (did_storage_operation ? kStorageWorkDidOperation : 0U);
}

// Keep serialized event, loss and query scratch in separate stack frames.
__attribute__((noinline))
uint8_t storage_task_shot_event_batch(ShotStorage &storage, bool mounted,
                                      bool &waiting_close) {
    uint8_t result = 0;
    for (unsigned i = 0; i < 4 && mounted && storage.db.ready; ++i) {
        coffee_shot_event_t event = {};
        if (s_shot_event_queue == nullptr) break;
        // The worker is the sole consumer. Leave a second close in FIFO
        // order until the prior fit releases its slot.
        if (storage.fit_pending) {
            if (xQueuePeek(s_shot_event_queue, &event, 0) != pdTRUE) break;
            if (event.type == COFFEE_SHOT_EVENT_THERMAL &&
                event.thermal.phase == COFFEE_SHOT_THERMAL_CLOSE) {
                waiting_close = true;
                break;
            }
        }
        if (xQueueReceive(s_shot_event_queue, &event, 0) != pdTRUE) break;
        result |= kStorageWorkHadRecord | kStorageWorkDidOperation;
        storage_set_operation("shot-record");
        process_shot_store_event(storage, event);
    }
    return result;
}

__attribute__((noinline))
bool storage_task_shot_loss_batch(ShotStorage &storage, bool mounted) {
    if (mounted && storage.db.ready && process_shot_loss_latch(storage)) {
        storage_set_operation("shot-loss-recovery");
        return true;
    }
    return false;
}

__attribute__((noinline))
bool storage_task_shot_query_batch(ShotStorage &storage, bool mounted) {
    if (!mounted || !storage.db.ready || s_shot_job_queue == nullptr) {
        return false;
    }
    coffee_shot_request_t shot_request = {};
    if (xQueueReceive(s_shot_job_queue, &shot_request, 0) != pdTRUE) {
        return false;
    }
    storage_set_operation("shot-query");
    process_shot_request(storage, shot_request);
    if (shot_request.recipe.profile != nullptr)
        heap_caps_free(const_cast<coffee_profile_write_t *>(shot_request.recipe.profile));
    return true;
}

__attribute__((noinline))
uint8_t storage_task_shot_batch(ShotStorage &storage, bool mounted) {
    if (!mounted || !storage.db.ready) return 0;
    bool waiting_close = false;
    uint8_t result = storage_task_shot_event_batch(storage, mounted, waiting_close);
    if (storage_task_shot_loss_batch(storage, mounted)) {
        result |= kStorageWorkDidOperation;
    }
    // Keep draining incoming observations before starting a read. Fit
    // scratch shares the query slot, so a page always ends this turn.
    if (!waiting_close && s_shot_event_queue &&
        uxQueueMessagesWaiting(s_shot_event_queue))
        return result;
    if (storage.db.ready && storage.fit_pending) {
        storage_set_operation("thermal-fit");
        temperature_fit_after_close(storage);
        return result | kStorageWorkHadRecord | kStorageWorkDidOperation;
    }
    if (storage_task_shot_query_batch(storage, mounted)) {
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
    native_request_active = s_recipes.request.valid != 0U;
    pump_shot_active = s_pump_strength.shot_active != 0U;
    portEXIT_CRITICAL(&s_lock);
    const uint32_t shot_event_queue_depth = s_shot_event_queue == nullptr ? 0U :
        uxQueueMessagesWaiting(s_shot_event_queue);
    return native_request_active || pump_shot_active ||
        shot_event_queue_depth != 0U;
}

// Keep steady-state queue scratch out of the loop and its OTA confirmation path.
__attribute__((noinline))
void storage_task_loop(ShotStorage &storage, bool initially_mounted) {
    StorageOwner owner;
    StorageReceipt reply = {};
    reply.mounted = initially_mounted;
    reply.clock = now_us();
    for (;;) {
        const StorageCommand command = coffee_storage_next(&owner, &reply);
        const bool mounted = command.mounted;
        reply.work = 0;
        switch (command.work) {
        case StorageWork::Capture:
            if (!mounted || !storage_optional_work_deferred())
                reply.work = storage_task_capture_batch(storage.files, mounted);
            break;
        case StorageWork::Shots:
            reply.work = storage_task_shot_batch(storage, mounted);
            break;
        case StorageWork::Debug: {
            coffee_pump_flow_debug_slot_t *flow_debug_slots =
                __atomic_load_n(&s_pump_flow_debug_slots, __ATOMIC_ACQUIRE);
            if (mounted && !storage_optional_work_deferred() &&
                storage.db.ready &&
                flow_debug_slots != nullptr) {
                const int8_t ready_slot =
                    flow_debug_storage_ready_slot(flow_debug_slots);
                if (ready_slot >= 0) {
                    storage_set_operation("flow-debug-store");
                    const int rc = coffee_shot_store_flow_debug_write(
                        &storage.db,
                        &flow_debug_slots[static_cast<uint8_t>(ready_slot)]);
                    if (rc != SQLITE_BUSY) {
                        portENTER_CRITICAL(&s_lock);
                        flow_debug_slots[ready_slot].state = COFFEE_PUMP_FLOW_DEBUG_SLOT_FREE;
                        if (rc == SQLITE_OK) s_pump_flow_debug_error[0] = '\0';
                        else {
                            if (s_pump_flow_debug_storage_errors != UINT32_MAX)
                                ++s_pump_flow_debug_storage_errors;
                            coffee_text_copy(s_pump_flow_debug_error, sizeof(s_pump_flow_debug_error),
                                             "flow debug store failed");
                        }
                        portEXIT_CRITICAL(&s_lock);
                        reply.work = kStorageWorkDidOperation;
                    }
                }
            }
            break;
        }
        case StorageWork::Log:
            if ((!mounted || !storage_optional_work_deferred()) &&
                storage_task_log_batch(mounted)) reply.work = kStorageWorkDidOperation;
            break;
        case StorageWork::History:
            if ((!mounted || !storage_optional_work_deferred()) &&
                storage_task_resource_history_batch(mounted)) reply.work = kStorageWorkDidOperation;
            break;
        case StorageWork::Ota:
            if (s_ota_queue != nullptr &&
                xQueueReceive(s_ota_queue, &storage.files.ota, 0) == pdTRUE) {
                process_ota_command(storage.files.ota, mounted, storage.files);
                reply.work = kStorageWorkDidOperation;
            }
            reply.clock = now_us();
            break;
        case StorageWork::Flush:
            if (!storage_optional_work_deferred()) {
                storage_set_operation("log-flush");
                flush_log();
                reply.work = kStorageWorkDidOperation;
            }
            break;
        case StorageWork::Mount:
            storage_set_operation("storage-mount");
            reply.mounted = initialize_storage(storage, false);
            storage_sample_stack();
            storage_set_operation(reply.mounted ? "idle" : "storage-degraded");
            reply.clock = now_us();
            break;
        case StorageWork::Database:
            storage_set_operation("shot-database-open");
            initialize_shot_store(storage, false);
            break;
        case StorageWork::Finish:
            if (command.sample) {
                storage_sample_stack();
                storage_set_operation("idle");
            }
            if (command.sleep) vTaskDelay(pdMS_TO_TICKS(10));
            break;
        case StorageWork::Start:
            return; // initialization is internal to the owner
        }
        if (command.work == StorageWork::Ota || command.work == StorageWork::Mount ||
            command.work == StorageWork::Flush) {
            reply.database_ready = storage.db.ready;
            reply.database_retry = storage.retry_at_us;
        }
    }
}

void storage_task(void *context) {
    auto &storage = *static_cast<ShotStorage *>(context);
    coffee_startup_diagnostics_checkpoint(
        "storage_task_enter", "storage", "enter", nullptr);
    storage_set_operation("storage-mount");
    bool mounted = initialize_storage(storage, true);
    storage_sample_stack();
    coffee_startup_diagnostics_checkpoint(
        "storage_initialization_returned", "storage",
        mounted ? "ok" : "degraded",
        mounted ? nullptr : "storage initialization failed");
    storage_set_operation(mounted ? "idle" : "storage-degraded");
    storage_task_loop(storage, mounted);
}
