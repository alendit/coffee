bool display_capture_take(TickType_t timeout = 0) {
    return s_display_capture_mutex != nullptr &&
        xSemaphoreTake(s_display_capture_mutex, timeout) == pdTRUE;
}

bool display_capture_runtime_matches(const char *expected_runtime) {
    portENTER_CRITICAL(&s_lock);
    const bool matches = coffee_identity_matches_locked(expected_runtime);
    portEXIT_CRITICAL(&s_lock);
    return matches;
}

coffee_display_capture_result_t display_capture_result(
    coffee_display_capture::Result result) {
    switch (result) {
        case coffee_display_capture::kOk:
        case coffee_display_capture::kExisting:
            return COFFEE_DISPLAY_CAPTURE_OK;
        case coffee_display_capture::kInvalidId:
            return COFFEE_DISPLAY_CAPTURE_INVALID_ID;
        case coffee_display_capture::kBusy:
            return COFFEE_DISPLAY_CAPTURE_BUSY;
        case coffee_display_capture::kNotFound:
            return COFFEE_DISPLAY_CAPTURE_NOT_FOUND;
        case coffee_display_capture::kIdMismatch:
            return COFFEE_DISPLAY_CAPTURE_ID_MISMATCH;
        case coffee_display_capture::kNotReady:
            return COFFEE_DISPLAY_CAPTURE_NOT_READY;
        case coffee_display_capture::kInvalidRange:
            return COFFEE_DISPLAY_CAPTURE_INVALID_RANGE;
    }
    return COFFEE_DISPLAY_CAPTURE_UNAVAILABLE;
}

void display_capture_status_copy(const coffee_display_capture::Slot &slot,
                                 coffee_display_capture_status_t *status) {
    memset(status, 0, sizeof(*status));
    coffee_text_copy(status->capture_id, sizeof(status->capture_id), slot.capture_id);
    coffee_text_copy(status->error, sizeof(status->error), slot.error);
    status->width = slot.width;
    status->height = slot.height;
    status->stride_bytes = slot.stride_bytes;
    status->byte_count = slot.byte_count;
    status->presented_generation = slot.presented_generation;
    status->presented_at_us = slot.presented_at_us;
    status->captured_at_us = slot.captured_at_us;
    status->display_geometry_generation = slot.display_geometry_generation;
    status->rotation = slot.rotation;
    status->state = slot.state;
    status->display_awake = slot.display_awake;
}

void display_capture_service(M5Canvas &canvas, bool display_awake) {
    if (!display_capture_take()) return;
    if (!coffee_display_capture::begin_copy(&s_display_capture_slot)) {
        xSemaphoreGive(s_display_capture_mutex);
        return;
    }
    const uint32_t generation = s_display_presented_generation;
    const uint64_t presented_at_us = s_display_presented_at_us;
    xSemaphoreGive(s_display_capture_mutex);

    // The display task alone allocates and writes the retained frame. The
    // metadata mutex is not held while PSRAM is allocated or 230400 bytes copy.
    if (s_display_capture_slot.pixels == nullptr) {
        s_display_capture_slot.pixels = static_cast<uint8_t *>(heap_caps_malloc(
            COFFEE_DISPLAY_CAPTURE_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    }
    coffee_display_geometry_t geometry;
    portENTER_CRITICAL(&s_lock);
    geometry = display_rotation_locked().geometry;
    portEXIT_CRITICAL(&s_lock);
    bool copied = coffee_display_capture::copy_presented_frame(
        canvas, &s_display_capture_slot, geometry);
    const char *error = s_display_capture_slot.pixels == nullptr ?
        "allocation_failed" :
        geometry.rotation != s_display_capture_slot.rotation ||
        geometry.generation !=
            s_display_capture_slot.display_geometry_generation ?
                "display_rotation_changed" : "unsupported_dimensions";
    const uint64_t captured_at_us = now_us();

    if (!display_capture_take(portMAX_DELAY)) return;
    coffee_display_capture::finish_copy(
        &s_display_capture_slot, copied, generation, presented_at_us,
        captured_at_us, display_awake, error);
    xSemaphoreGive(s_display_capture_mutex);
}

bool display_ui_wake_take(uint64_t *deadline_us) {
    if (deadline_us == nullptr) return false;
    portENTER_CRITICAL(&s_lock);
    const bool pending = coffee_wake_take_locked(deadline_us);
    portEXIT_CRITICAL(&s_lock);
    return pending;
}

bool take_display_button_wake() {
    return __atomic_exchange_n(&s_display_button_wake_pending, 0,
                               __ATOMIC_ACQ_REL) != 0;
}

void display_rotation_state_publish_locked(const CoffeeRotationView &view) {
    s_status.display_rotation = s_snapshot.display_rotation = view.geometry.rotation;
    s_status.display_width = s_snapshot.display_width = view.geometry.width;
    s_status.display_height = s_snapshot.display_height = view.geometry.height;
    s_status.display_geometry_generation = s_snapshot.display_geometry_generation =
        view.geometry.generation;
    s_status.display_rotation_requested = s_snapshot.display_rotation_requested =
        view.requested.rotation;
    s_status.display_rotation_pending = s_snapshot.display_rotation_pending = view.pending;
    s_status.display_rotation_error = s_snapshot.display_rotation_error = view.error;
}

uint32_t display_rotation_complete_apply(
    const CoffeeRotationToken &token, bool succeeded) {
    TaskHandle_t touch_task = nullptr;
    portENTER_CRITICAL(&s_lock);
    const bool completed = coffee_rotation_complete_locked(&token, succeeded);
    const auto view = display_rotation_locked();
    if (completed) {
        display_rotation_state_publish_locked(view);
        if (succeeded) {
            s_status.display_ui_available = 0;
            s_status.display_ui_stale = 1;
            coffee_touch_event_ring_discard_pending(&s_touch_event_ring);
        }
        if (!view.pending) touch_task = s_touch_task;
    }
    portEXIT_CRITICAL(&s_lock);
    if (touch_task != nullptr) xTaskNotifyGive(touch_task);
    return view.geometry.generation;
}

void touch_event_store(const coffee_touch_event_t *event) {
    bool did_commit = false;
    portENTER_CRITICAL(&s_lock);
    coffee_touch_event_t committed = *event;
    const auto geometry = display_rotation_locked().geometry;
    committed.display_rotation = geometry.rotation;
    committed.display_geometry_generation = geometry.generation;
    const bool pushed = coffee_touch_event_ring_push(
        &s_touch_event_ring, &committed);
    did_commit = pushed;
    s_status.touch_events_overwritten = s_touch_event_ring.overwritten;
    portEXIT_CRITICAL(&s_lock);
    if (did_commit) coffee_data_plane_control_owner_wake_ui();
}

extern "C" int coffee_touch_service(uint8_t command, coffee_touch_turn_t *turn) {
    switch (command) {
    case COFFEE_TOUCH_IO_OPEN:
        coffee_startup_diagnostics_worker("touch_task_enter", "touch", "enter", nullptr);
        turn->tick = xTaskGetTickCount();
        break;
    case COFFEE_TOUCH_IO_WAIT:
    case COFFEE_TOUCH_IO_PAUSE: {
        if (command == COFFEE_TOUCH_IO_WAIT) {
            TickType_t last = turn->tick;
            vTaskDelayUntil(&last, pdMS_TO_TICKS(20));
            turn->tick = last;
        }
        portENTER_CRITICAL(&s_lock);
        const uint8_t state = coffee_rotation_poll_locked();
        portEXIT_CRITICAL(&s_lock);
        if (command == COFFEE_TOUCH_IO_WAIT) return state;
        const bool paused = state == COFFEE_TOUCH_IO_PAUSED;
        if (paused) (void)ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(20));
        return paused;
    }
    case COFFEE_TOUCH_IO_SAMPLE: {
        M5.update();
        auto &event = turn->event;
        event.center_button = M5.BtnB.wasPressed();
        turn->awake = __atomic_load_n(&s_display_touch_awake, __ATOMIC_ACQUIRE) != 0;
        event.touch_count = M5.Touch.getCount();
        if (!event.touch_count) break;
        // M5GFX already rotates these coordinates, including points off
        // the LCD. BtnB on CoreS3 is synthesized from the same touch.
        const auto detail = M5.Touch.getDetail(0);
        event.x = detail.x;
        event.y = detail.y;
        event.distance_x = detail.distanceX();
        event.distance_y = detail.distanceY();
        event.pressed = detail.isPressed();
        event.was_pressed = detail.wasPressed();
        event.was_released = detail.wasReleased();
        event.was_clicked = detail.wasClicked();
        break;
    }
    case COFFEE_TOUCH_IO_FIRST:
        coffee_startup_diagnostics_worker(
            "touch_first_sample_returned", "touch", "ok", nullptr);
        break;
    case COFFEE_TOUCH_IO_WAKE:
        __atomic_store_n(&s_display_button_wake_pending, 1, __ATOMIC_RELEASE);
        break;
    case COFFEE_TOUCH_IO_COMMIT:
        turn->event.at_us = now_us();
        touch_event_store(&turn->event);
        break;
    default: return -1;
    }
    return 0;
}

const coffee_touch_driver_t touch_driver = {coffee_touch_service};

void display_sound_sample(coffee_display_timing::Audio &audio,
                          const coffee_brew_runtime_snapshot_t &runtime,
                          bool brew_visible) {
    if (!audio.ready) return;
    portENTER_CRITICAL(&s_lock);
    const auto observation = s_brew_observations.sound_locked(s_status);
    audio.timer = s_snapshot.timer_state;
    audio.received = s_snapshot.sample_rx_us;
    audio.known = observation.known;
    audio.epoch = observation.lifecycle_epoch;
    audio.extraction = observation.normal_brew_start_us;
    audio.steam_known = s_snapshot.steam_mode_known;
    audio.steam = s_snapshot.steam_mode;
    audio.source = s_snapshot.steam_mode_source;
    portEXIT_CRITICAL(&s_lock);
    const auto &request = runtime.native_request;
    audio.admission = brew_visible && request.valid ? request.admission_us : 0;
    audio.now = now_us();
    audio.playing = audio.active && M5.Speaker.isPlaying();
}

static void display_speaker_apply(coffee_display_timing::Audio &a) {
    if (a.adjust) M5.Speaker.setVolume(a.volume);
    if (a.stop) {
        M5.Speaker.end();
        a.active = false;
    }
    if (a.start) {
        a.active = M5.Speaker.begin();
        // A failed begin may leave the amp or I2S partially configured.
        if (!a.active) M5.Speaker.end();
    }
    if (a.active && a.cue)
        coffee_shot_sounds::play(M5.Speaker, static_cast<coffee_shot_sounds::Cue>(a.cue));
}

#include "display_render.hpp"

// Only the display task receives this PSRAM allocation. The driver
// borrows the canvas, speakers and detached layout for one operation.
struct DisplayTaskState {
    DisplayRenderState render;
    struct {
        coffee_ota_upload_status_t status;
        coffee_canvas_t surface;
    } update;
    M5Canvas canvas{&M5.Display};
    TickType_t last_frame = 0;
    uint64_t cycle_started = 0, render_done = 0, finished = 0;
    uint64_t previous_cycle = 0, previous_present = 0;
    DisplayTaskState() = default;
    DisplayTaskState(const DisplayTaskState &) = delete;
    DisplayTaskState &operator=(const DisplayTaskState &) = delete;
};

static __attribute__((noinline)) DisplayTaskState *display_open(
    coffee_display_timing::Audio &audio) {
    coffee_startup_diagnostics_worker(
        "display_task_enter", "display", "enter", nullptr);
    uint8_t initial_rotation = COFFEE_DISPLAY_DEFAULT_ROTATION;
    portENTER_CRITICAL(&s_lock);
    initial_rotation = display_rotation_locked().requested.rotation;
    portEXIT_CRITICAL(&s_lock);
    M5.Display.setRotation(initial_rotation);
    const int initial_width = M5.Display.width();
    const int initial_height = M5.Display.height();
    portENTER_CRITICAL(&s_lock);
    const bool opened = coffee_rotation_open_locked(initial_rotation, initial_width, initial_height);
    display_rotation_state_publish_locked(display_rotation_locked());
    portEXIT_CRITICAL(&s_lock);
    if (!opened) {
        coffee_startup_diagnostics_worker(
            "display_rotation_init_failed", "display", "degraded",
            "rotation dimensions did not match CoreS3 panel");
        vTaskDelete(nullptr);
        return nullptr;
    }
    void *storage = heap_caps_calloc(1, sizeof(DisplayTaskState),
                                     MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (storage == nullptr) {
        coffee_startup_diagnostics_worker("display_model_create_failed", "display",
            "degraded", "display state allocation failed");
        vTaskDelete(nullptr);
        return nullptr;
    }
    auto *task = new (storage) DisplayTaskState;
    auto *render_state = &task->render;
    auto &canvas = task->canvas;
    coffee_display_model_init(&render_state->model);
    s_display_context.graph_mask = 31;
    canvas.setColorDepth(16);
    if (canvas.createSprite(M5.Display.width(), M5.Display.height()) == nullptr) {
        task->~DisplayTaskState();
        free(storage);
        coffee_startup_diagnostics_worker(
            "display_canvas_create_failed", "display", "degraded",
            "display sprite allocation failed");
        portENTER_CRITICAL(&s_lock);
        s_display_task_ready = false;
        ++s_status.display_errors;
        portEXIT_CRITICAL(&s_lock);
        vTaskDelete(nullptr);
        return nullptr;
    }
    coffee_startup_diagnostics_worker(
        "display_canvas_ready", "display", "ok", nullptr);
    auto speaker_config = M5.Speaker.config();
    speaker_config.sample_rate = coffee_shot_sounds::kOutputSampleRate;
    speaker_config.dma_buf_count = coffee_shot_sounds::kDmaBufferCount;
    speaker_config.dma_buf_len = coffee_shot_sounds::kDmaBufferLength;
    M5.Speaker.config(speaker_config);
    const bool speaker_ready = audio.ready = M5.Speaker.isEnabled();
    if (speaker_ready) M5.Speaker.setVolume(audio.volume);
    coffee_startup_diagnostics_worker("shot_sound_ready", "display",
        speaker_ready ? "ok" : "degraded",
        speaker_ready ? "speaker initialization deferred until first cue" :
                        "speaker unavailable");
    portENTER_CRITICAL(&s_lock);
    s_display_task_ready = true;
    portEXIT_CRITICAL(&s_lock);
    if (display_capture_take(portMAX_DELAY)) {
        s_display_capture_available = true;
        s_display_has_presented = false;
        s_display_presented_generation = 0;
        s_display_presented_at_us = 0;
        xSemaphoreGive(s_display_capture_mutex);
    }
    task->last_frame = xTaskGetTickCount();
    portENTER_CRITICAL(&s_lock);
    s_status.display_awake = 1;
    portEXIT_CRITICAL(&s_lock);
    return task;
}

extern "C" void *coffee_panel_service(void *workspace,
                                       coffee_display_timing::Exchange *turn) {
    using coffee_display_timing::Operation;
    using coffee_display_timing::PowerReason;
    if (!workspace) return display_open(turn->audio);
    auto *task = static_cast<DisplayTaskState *>(workspace);
    auto *render_state = &task->render;
    auto &canvas = task->canvas;
    auto &layout = render_state->layout;
    auto &input = turn->input;
    switch (turn->operation) {
    case Operation::Open:
        return nullptr;
    case Operation::Refresh: {
        vTaskDelayUntil(&task->last_frame, pdMS_TO_TICKS(200));
        const uint64_t cycle_started = task->cycle_started = now_us();
        portENTER_CRITICAL(&s_lock);
        ++s_display_profile.cycles;
        if (task->previous_cycle) {
            unsigned bucket = (cycle_started - task->previous_cycle) / 5000;
            ++s_display_profile.cycle_intervals[bucket < 64 ? bucket : 63];
        }
        portEXIT_CRITICAL(&s_lock);
        task->previous_cycle = cycle_started;
        display_refresh_model(*render_state);
        display_sound_sample(turn->audio, render_state->input,
                             render_state->frame.view == COFFEE_DISPLAY_BREW);
        break;
    }
    case Operation::Speaker:
        display_speaker_apply(turn->audio);
        break;
    case Operation::Inspect: {
        portENTER_CRITICAL(&s_lock);
        const auto view = display_rotation_locked();
        turn->orientation.touch = s_touch_task_ready;
        portEXIT_CRITICAL(&s_lock);
        turn->result = view.pending;
        turn->orientation.paused = view.paused;
        turn->orientation.generation = view.requested.generation;
        turn->orientation.requested = view.requested.rotation;
        break;
    }
    case Operation::LockUi:
        turn->result = !s_display_ui_mutex || xSemaphoreTake(s_display_ui_mutex, 0) == pdTRUE;
        break;
    case Operation::UnlockUi:
        if (s_display_ui_mutex) xSemaphoreGive(s_display_ui_mutex);
        break;
    case Operation::Begin: {
        const CoffeeRotationToken token{turn->orientation.generation, turn->orientation.requested};
        portENTER_CRITICAL(&s_lock);
        turn->result = coffee_rotation_begin_locked(&token, s_touch_task_ready);
        turn->orientation.previous = display_rotation_locked().geometry.rotation;
        portEXIT_CRITICAL(&s_lock);
        break;
    }
    case Operation::Configure:
    case Operation::Restore:
        canvas.deleteSprite();
        M5.Display.setRotation(turn->operation == Operation::Configure ?
            turn->orientation.requested : turn->orientation.previous);
        turn->orientation.width = M5.Display.width();
        turn->orientation.height = M5.Display.height();
        canvas.setColorDepth(16);
        break;
    case Operation::Allocate:
        turn->result = canvas.createSprite(turn->orientation.width,
            turn->orientation.height) != nullptr;
        break;
    case Operation::Clear:
        canvas.fillScreen(kDisplayBackground);
        if (s_display_ui) s_display_ui->published.count = 0;
        break;
    case Operation::Commit:
    case Operation::Reject: {
        const CoffeeRotationToken token{turn->orientation.generation, turn->orientation.requested};
        turn->orientation.generation = display_rotation_complete_apply(
            token, turn->operation == Operation::Commit);
        break;
    }
    case Operation::Invalidate:
        if (display_capture_take(pdMS_TO_TICKS(20))) {
            s_display_has_presented = false;
            s_display_presented_generation = 0;
            s_display_presented_at_us = 0;
            (void)coffee_display_capture::invalidate_pending_for_rotation(
                &s_display_capture_slot, turn->orientation.generation);
            xSemaphoreGive(s_display_capture_mutex);
        }
        break;
    case Operation::PushBlank:
        M5.Display.startWrite();
        canvas.pushSprite(0, 0);
        M5.Display.endWrite();
        M5.Display.waitDisplay();
        coffee_data_plane_control_owner_wake_ui();
        break;
    case Operation::Inputs: {
        if (!s_touch_task_ready) M5.update();
        const bool button_wake = s_touch_task_ready ? take_display_button_wake() :
                                                      M5.BtnB.wasPressed();
        uint64_t requested_wake_deadline_us = 0;
        const bool wake_pending = display_ui_wake_take(&requested_wake_deadline_us);
        const coffee_display_timing::Snapshot timing = display_timing_snapshot();
        turn->update = nullptr;
        auto &update = task->update;
        memset(&update.status, 0, sizeof(update.status));
        if (coffee_data_plane_ota_status(nullptr, &update.status)) {
            update.surface = display_surface(canvas);
            turn->update = &update;
        }
        bool ui_stale = coffee_display_timing::coffee_display_ui_stale(timing.ui_available);
        input = {
            timing.now_us, timing.uart_activity_us,
            wake_pending ? requested_wake_deadline_us : 0,
            timing.ui_generation, kDisplayIdleMs,
            button_wake, false, input.awake, ui_stale,
        };
        break;
    }
    case Operation::Clock:
        turn->utc = time(nullptr);
        break;
    case Operation::Power: {
        portENTER_CRITICAL(&s_lock);
        if (turn->manual) ++s_status.display_manual_wakes;
        coffee_text_copy(s_status.display_power_reason,
            sizeof(s_status.display_power_reason), coffee_display_timing::reason_name(turn->reason));
        portEXIT_CRITICAL(&s_lock);
        if (turn->reason == PowerReason::Idle) {
            if (input.awake) {
                M5.Display.sleep();
                __atomic_store_n(&s_display_touch_awake, 0, __ATOMIC_RELEASE);
                portENTER_CRITICAL(&s_lock);
                s_status.display_awake = 0;
                ++s_status.display_sleep_transitions;
                s_status.display_last_sleep_us = now_us();
                const uint64_t uart_age_ms = coffee_display_timing::age_us(
                    input.uart, input.now) / 1000ULL;
                s_status.display_last_sleep_uart_age_ms =
                    input.uart == 0 || uart_age_ms > UINT32_MAX ?
                        UINT32_MAX : static_cast<uint32_t>(uart_age_ms);
                portEXIT_CRITICAL(&s_lock);
            }
            portENTER_CRITICAL(&s_lock);
            ++s_status.display_stale_skipped;
            portEXIT_CRITICAL(&s_lock);
        }
        break;
    }
    case Operation::Compare:
        turn->unchanged = render_state->machine.graph_sequence == render_state->graph_sequence &&
            memcmp(&render_state->frame, &render_state->previous_frame, sizeof(render_state->frame)) == 0;
        break;
    case Operation::Acquire:
        turn->acquired = display_ui_snapshot(layout);
        if (turn->acquired) {
            turn->signature = display_render_pass(nullptr,
                layout.commands, layout.count, &layout.graph, *render_state);
            turn->generation = layout.generation;
        }
        break;
    case Operation::Remember:
        render_state->previous_frame = render_state->frame;
        render_state->graph_sequence = render_state->machine.graph_sequence;
        break;
    case Operation::Skip:
        portENTER_CRITICAL(&s_lock);
        ++s_status.display_skipped;
        portEXIT_CRITICAL(&s_lock);
        break;
    case Operation::Layout: {
        const auto timing = display_timing_snapshot();
        input.stale = coffee_display_timing::coffee_display_ui_stale(timing.ui_available);
        display_render_pass(&canvas, layout.commands, layout.count, &layout.graph, *render_state);
        if (input.stale) canvas.drawCircle(canvas.width() - 90, 23, 3, kDisplayAmber);
        break;
    }
    case Operation::Present:
        task->render_done = now_us();
        if (!input.awake) {
            // Compose a complete frame before waking the panel. A failed UI
            // acquisition must not expose an uninitialized canvas.
            M5.Display.wakeup();
            __atomic_store_n(&s_display_touch_awake, 1, __ATOMIC_RELEASE);
            portENTER_CRITICAL(&s_lock);
            s_status.display_awake = 1;
            ++s_status.display_wake_transitions;
            s_status.display_last_wake_us = now_us();
            portEXIT_CRITICAL(&s_lock);
        }
        M5.Display.startWrite();
        canvas.pushSprite(0, 0);
        M5.Display.endWrite();
        M5.Display.waitDisplay();
        task->finished = now_us();
        break;
    case Operation::Installed:
        coffee_update_present(task->update.status.transaction_id);
        break;
    case Operation::Record: {
        const uint64_t finished = task->finished;
        const uint64_t cycle_started = task->cycle_started;
        const uint64_t render_done = task->render_done;
        uint64_t render_us = render_done - cycle_started;
        uint64_t push_us = finished - render_done;
        portENTER_CRITICAL(&s_lock);
        ++s_status.display_renders;
        ++s_display_profile.presentations;
        s_display_profile.prepare_us += render_us;
        s_display_profile.push_us += push_us;
        unsigned bucket = render_us / 5000;
        ++s_display_profile.prepare_times[bucket < 64 ? bucket : 63];
        bucket = push_us / 5000;
        ++s_display_profile.push_times[bucket < 64 ? bucket : 63];
        if (task->previous_present) {
            bucket = (finished - task->previous_present) / 5000;
            ++s_display_profile.present_intervals[bucket < 64 ? bucket : 63];
        }
        task->previous_present = finished;
        s_status.display_ui_stale = input.stale ? 1 : 0;
        s_status.last_render_us = render_us;
        s_status.last_push_us = push_us;
        if (render_us > s_status.max_render_us) s_status.max_render_us = render_us;
        if (push_us > s_status.max_push_us) s_status.max_push_us = push_us;
        if (finished - cycle_started >= 200000ULL) {
            ++s_status.display_skipped;
            task->last_frame = xTaskGetTickCount();
        }
        portEXIT_CRITICAL(&s_lock);
        if (display_capture_take(portMAX_DELAY)) {
            s_display_has_presented = true;
            ++s_display_presented_generation;
            s_display_presented_at_us = finished;
            xSemaphoreGive(s_display_capture_mutex);
        }
        break;
    }
    case Operation::Capture:
        display_capture_service(canvas, input.awake);
        break;
    }
    return task;
}

static const coffee_display_timing::Driver panel_driver = {coffee_panel_service};

// Called synchronously before native workers start. Python's installed profile
// wins; the legacy NVS value is a read-only fallback and is rechecked after I/O.
const char *load_target_from_nvs() {
    portENTER_CRITICAL(&s_lock);
    const bool python_profile = coffee_target_read(nullptr, nullptr);
    portEXIT_CRITICAL(&s_lock);
    if (python_profile) return "python_profile";
    nvs_handle_t handle;
    if (nvs_open("coffee", NVS_READONLY, &handle) != ESP_OK) {
        return "default_target";
    }
    int32_t target = 940;
    esp_err_t result = nvs_get_i32(handle, "target_tenths", &target);
    nvs_close(handle);
    portENTER_CRITICAL(&s_lock);
    const char *source = coffee_target_fallback(result == ESP_OK ? target : -1);
    portEXIT_CRITICAL(&s_lock);
    return source;
}

bool display_ui_storage_initialize() {
    if (s_display_ui_storage_attempted) return s_display_ui != nullptr;
    s_display_ui_storage_attempted = true;
    auto *storage = heap_caps_calloc(1, sizeof(DisplayMailbox),
                                     MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (storage) s_display_ui = new (storage) DisplayMailbox;
    portENTER_CRITICAL(&s_lock);
    s_status.display_ui_storage_available = s_display_ui != nullptr;
    if (!s_display_ui) ++s_status.display_ui_errors;
    portEXIT_CRITICAL(&s_lock);
    return s_display_ui != nullptr;
}

}  // namespace
