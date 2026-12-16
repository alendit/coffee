__attribute__((noinline))
bool storage_capture(StorageFiles &files, bool mounted) {
    coffee_capture_record_t record = {};
    if (!coffee_uart_storage_pop(&record)) return false;
    if (mounted) {
        storage_set_operation("capture-write");
        write_record(record, files);
    }
    return true;
}

// Borrow queue scratch only for this turn.
__attribute__((noinline))
bool storage_shot_event(ShotStorage &storage, bool &waiting_close) {
    auto &event = storage.files.event_slot();
    if (!s_shot_event_queue) return false;
    // The worker is the sole consumer. Leave a second close in FIFO
    // order until the prior fit releases its slot.
    if (storage.fit_pending) {
        if (xQueuePeek(s_shot_event_queue, &event, 0) != pdTRUE) return false;
        if (event.type == COFFEE_SHOT_EVENT_THERMAL &&
            event.thermal.phase == COFFEE_SHOT_THERMAL_CLOSE) {
            waiting_close = true;
            return false;
        }
    }
    if (xQueueReceive(s_shot_event_queue, &event, 0) != pdTRUE) return false;
    storage_set_operation("shot-record");
    process_shot_store_event(storage, event);
    return true;
}

__attribute__((noinline))
bool storage_shot_loss(ShotStorage &storage) {
    if (process_shot_loss_latch(storage)) {
        storage_set_operation("shot-loss-recovery");
        return true;
    }
    return false;
}

__attribute__((noinline))
bool storage_shot_query(ShotStorage &storage) {
    if (s_shot_job_queue == nullptr) {
        return false;
    }
    auto &shot_request = storage.files.request_slot();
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
void storage_shot_service(ShotStorage &storage, StorageTurn &turn) {
    using Work = StorageOperation;
    switch (turn.op) {
        case Work::Event:
            turn.done = storage_shot_event(storage, turn.waiting_close);
            break;
        case Work::Loss:
            turn.done = storage_shot_loss(storage);
            turn.queued = s_shot_event_queue && uxQueueMessagesWaiting(s_shot_event_queue);
            turn.fit = storage.fit_pending;
            break;
        case Work::Fit:
            storage_set_operation("thermal-fit");
            temperature_fit_after_close(storage);
            turn.done = true;
            break;
        case Work::Query:
            turn.done = storage_shot_query(storage);
            break;
        default: break;
    }
    turn.ready = storage.db.ready;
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
    if (!pump_view(*coffee_drive_state(&s_pump)).shot_active) {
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
    native_request_active = s_recipes.status().request.valid != 0U;
    pump_shot_active = pump_view(*coffee_drive_state(&s_pump)).shot_active != 0U;
    portEXIT_CRITICAL(&s_lock);
    const uint32_t shot_event_queue_depth = s_shot_event_queue == nullptr ? 0U :
        uxQueueMessagesWaiting(s_shot_event_queue);
    return native_request_active || pump_shot_active ||
        shot_event_queue_depth != 0U;
}

// Keep steady-state queue scratch off the OTA and startup call paths.
__attribute__((noinline))
void storage_service(ShotStorage &storage, StorageTurn &turn) {
    const bool mounted = turn.mounted;
    using Work = StorageOperation;
    switch (turn.op) {
        case Work::Deferred:
            turn.done = storage_optional_work_deferred();
            break;
        case Work::Capture:
            turn.done = storage_capture(storage.files, mounted);
            break;
        case Work::Event:
        case Work::Loss:
        case Work::Fit:
        case Work::Query:
            storage_shot_service(storage, turn);
            break;
        case Work::Debug: {
            coffee_pump_flow_debug_slot_t *flow_debug_slots =
                __atomic_load_n(&s_pump_flow_debug_slots, __ATOMIC_ACQUIRE);
            if (flow_debug_slots != nullptr) {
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
                        turn.done = true;
                    }
                }
            }
            break;
        }
        case Work::Log:
            turn.done = storage_task_log_batch(mounted);
            break;
        case Work::History:
            turn.done = storage_task_resource_history_batch(mounted);
            break;
        case Work::Ota:
            if (s_ota_queue != nullptr &&
                xQueueReceive(s_ota_queue, &storage.files.ota, 0) == pdTRUE) {
                process_ota_command(storage.files.ota, mounted, storage.files);
                turn.done = true;
            }
            turn.now = now_us();
            break;
        case Work::Flush:
            storage_set_operation("log-flush");
            flush_log();
            break;
        case Work::Mount:
            storage_set_operation("storage-mount");
            turn.mounted = initialize_storage(storage, false);
            storage_sample_stack();
            storage_set_operation(turn.mounted ? "idle" : "storage-degraded");
            turn.now = now_us();
            break;
        case Work::Database:
            storage_set_operation("shot-database-open");
            initialize_shot_store(storage, false);
            break;
        case Work::Sample:
            storage_sample_stack();
            storage_set_operation("idle");
            break;
        case Work::Wait:
            vTaskDelay(pdMS_TO_TICKS(10));
            break;
        case Work::Initial: break;
    }
}

// FreeRTOS hands the workspace to Rust. The startup path returns before
// any steady-state operation, including the first queue receive.
bool storage_dispatch(void *context, StorageTurn *turn) {
    auto &storage = *static_cast<ShotStorage *>(context);
    if (turn->op == StorageOperation::Initial) {
        coffee_startup_diagnostics_checkpoint(
            "storage_task_enter", "storage", "enter", nullptr);
        storage_set_operation("storage-mount");
        turn->mounted = initialize_storage(storage, true);
        storage_sample_stack();
        coffee_startup_diagnostics_checkpoint(
            "storage_initialization_returned", "storage",
            turn->mounted ? "ok" : "degraded",
            turn->mounted ? nullptr : "storage initialization failed");
        storage_set_operation(turn->mounted ? "idle" : "storage-degraded");
        turn->now = now_us();
    } else {
        storage_service(storage, *turn);
    }
    turn->ready = storage.db.ready;
    turn->database_retry = storage.retry_at_us;
    return true;
}
