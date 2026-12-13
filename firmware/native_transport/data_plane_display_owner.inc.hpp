bool display_capture_take(TickType_t timeout = 0) {
    return s_display_capture_mutex != nullptr &&
        xSemaphoreTake(s_display_capture_mutex, timeout) == pdTRUE;
}

bool display_capture_runtime_matches(const char *expected_runtime) {
    if (expected_runtime == nullptr || strlen(expected_runtime) == 0 ||
        strlen(expected_runtime) >= sizeof(s_runtime_id)) {
        return false;
    }
    portENTER_CRITICAL(&s_lock);
    bool matches = strcmp(expected_runtime, s_runtime_id) == 0;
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
    geometry = s_display_geometry;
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
    const bool pending = s_display_ui_wake_pending;
    *deadline_us = pending ? s_display_ui_wake_deadline_us : 0;
    s_display_ui_wake_pending = false;
    s_display_ui_wake_deadline_us = 0;
    portEXIT_CRITICAL(&s_lock);
    return pending;
}

template <typename Canvas>
void display_ota_draw_text(Canvas &canvas, const char *text, int x, int y,
                           int max_width, int line_height,
                           uint8_t max_lines) {
    if (text == nullptr) return;
    char line[80];
    const char *cursor = text;
    for (uint8_t row = 0; row < max_lines && *cursor != '\0'; ++row) {
        while (*cursor == ' ') ++cursor;
        if (*cursor == '\0') break;
        size_t length = 0;
        size_t last_space = 0;
        size_t consumed = 0;
        while (cursor[length] != '\0' && length + 1 < sizeof(line)) {
            if (cursor[length] == '\n') {
                line[length] = '\0';
                consumed = length + 1;
                break;
            }
            line[length] = cursor[length];
            line[length + 1] = '\0';
            if (canvas.textWidth(line) > max_width) {
                if (last_space != 0) {
                    line[last_space] = '\0';
                    consumed = last_space + 1;
                } else if (length != 0) {
                    line[length] = '\0';
                    consumed = length;
                } else {
                    line[1] = '\0';
                    consumed = 1;
                }
                break;
            }
            if (cursor[length] == ' ') last_space = length;
            ++length;
        }
        if (consumed == 0) {
            line[length] = '\0';
            consumed = length;
        }
        if (consumed == 0) break;
        canvas.drawString(line, x, y + row * line_height);
        cursor += consumed;
    }
}

void display_ota_overlay(M5Canvas &canvas,
                         const coffee_ota_upload_status_t &status,
                         const coffee_ota_display::View &view) {
    canvas.fillSprite(kDisplayBackground);
    canvas.setTextWrap(false);
    canvas.setTextColor(kDisplayText, kDisplayBackground);
    canvas.setFont(&fonts::DejaVu18);
    canvas.drawString("Firmware update", 12, 24);

    const bool failed = view.phase == coffee_ota_display::Phase::Failed;
    canvas.setTextColor(failed ? kDisplayError : kDisplayAccent,
                        kDisplayBackground);
    canvas.setFont(&fonts::DejaVu12);
    display_ota_draw_text(canvas,
        coffee_ota_display::phase_label(view.phase), 12, 70,
        canvas.width() - 24, 14, 2);

    canvas.setFont(&fonts::DejaVu9);
    canvas.setTextColor(kDisplayMuted, kDisplayBackground);
    const char *detail = nullptr;
    if (view.phase == coffee_ota_display::Phase::Installing) {
        display_ota_draw_text(canvas,
            "Checking and flashing; device will restart", 12, 102,
            canvas.width() - 24, 12, 2);
    } else if (view.phase == coffee_ota_display::Phase::Confirming) {
        display_ota_draw_text(canvas,
            "Waiting for a healthy boot confirmation", 12, 102,
            canvas.width() - 24, 12, 2);
    } else if (view.phase == coffee_ota_display::Phase::ConfirmingRestore) {
        display_ota_draw_text(canvas, "Checking the restored firmware", 12,
            102, canvas.width() - 24, 12, 2);
    }

    if (view.has_progress) {
        const int32_t bar_x = 12;
        const int32_t bar_y = 164;
        const int32_t bar_width = canvas.width() - 24;
        const int32_t bar_height = 16;
        canvas.drawRect(bar_x, bar_y, bar_width, bar_height, kDisplayLine);
        const int32_t inner_width = bar_width > 4 ? bar_width - 4 : 0;
        const int32_t filled_width = static_cast<int32_t>(
            (static_cast<int64_t>(inner_width) * view.estimated_percent) / 100);
        if (filled_width > 0) {
            canvas.fillRect(bar_x + 2, bar_y + 2, filled_width,
                            bar_height - 4, kDisplayAccent);
        }
        char progress[48];
        {
            coffee_text_t output_text = coffee_text_begin(progress, sizeof(progress));
            coffee_text_append(&output_text, "Overall progress ~");
            coffee_text_unsigned(&output_text, static_cast<unsigned>(view.estimated_percent), 10, 0, 0);
            coffee_text_append(&output_text, "%");
        }
        canvas.setTextColor(kDisplayText, kDisplayBackground);
        canvas.drawString(progress, 12, 188);
    }

    char detail_buffer[80];
    if (view.has_transfer_progress) {
        {
            coffee_text_t output_text = coffee_text_begin(detail_buffer, sizeof(detail_buffer));
            coffee_text_append(&output_text, "Received ");
            coffee_text_unsigned(&output_text, static_cast<unsigned long>(status.received_bytes / 1024U), 10, 0, 0);
            coffee_text_append(&output_text, " / ");
            coffee_text_unsigned(&output_text, static_cast<unsigned long>(status.size_bytes / 1024U), 10, 0, 0);
            coffee_text_append(&output_text, " KiB (");
            coffee_text_unsigned(&output_text, static_cast<unsigned>(view.transfer_percent), 10, 0, 0);
            coffee_text_append(&output_text, "%");
            coffee_text_append(&output_text, ")");
        }
        detail = detail_buffer;
    } else if (failed && status.error[0] != '\0') {
        {
            coffee_text_t output_text = coffee_text_begin(detail_buffer, sizeof(detail_buffer));
            coffee_text_append(&output_text, "Error: ");
            coffee_text_append_n(&output_text, status.error, 63);
        }
        detail = detail_buffer;
        canvas.setTextColor(kDisplayError, kDisplayBackground);
    } else {
        canvas.setTextColor(kDisplayText, kDisplayBackground);
    }
    if (detail != nullptr) {
        display_ota_draw_text(canvas, detail, 12, 216,
                              canvas.width() - 24, 12, 4);
    }
}

bool take_display_button_wake() {
    portENTER_CRITICAL(&s_lock);
    const bool pressed = s_display_button_wake_pending;
    s_display_button_wake_pending = false;
    portEXIT_CRITICAL(&s_lock);
    return pressed;
}

void display_rotation_state_publish_locked();

void display_geometry_publish(uint8_t rotation, uint16_t width,
                              uint16_t height, uint8_t error) {
    coffee_display_geometry_t expected = {};
    const bool valid = coffee_display_geometry_for_rotation(rotation, &expected) &&
        expected.width == width && expected.height == height;
    portENTER_CRITICAL(&s_lock);
    if (valid) {
        const bool changed = s_display_geometry.rotation != rotation ||
            s_display_geometry.width != width || s_display_geometry.height != height;
        expected.generation = s_display_geometry.generation;
        if (expected.generation == 0 || changed) {
            ++expected.generation;
            if (expected.generation == 0) expected.generation = 1;
        }
        s_display_geometry = expected;
        s_snapshot.display_rotation = rotation;
        s_snapshot.display_rotation_requested =
            s_display_rotation_state.requested_rotation;
        s_snapshot.display_width = width;
        s_snapshot.display_height = height;
        s_snapshot.display_geometry_generation = expected.generation;
        s_status.display_rotation = rotation;
        s_status.display_width = width;
        s_status.display_height = height;
        s_status.display_geometry_generation = expected.generation;
    } else {
        error = COFFEE_DISPLAY_ROTATION_ERROR_CANVAS;
    }
    s_display_rotation_state.error = error;
    display_rotation_state_publish_locked();
    portEXIT_CRITICAL(&s_lock);
}

void display_rotation_state_publish_locked() {
    s_status.display_rotation_requested =
        s_display_rotation_state.requested_rotation;
    s_status.display_rotation_pending = s_display_rotation_state.pending ? 1U : 0U;
    s_status.display_rotation_error = s_display_rotation_state.error;
    s_snapshot.display_rotation_requested =
        s_display_rotation_state.requested_rotation;
    s_snapshot.display_rotation_pending =
        s_display_rotation_state.pending ? 1U : 0U;
    s_snapshot.display_rotation_error = s_display_rotation_state.error;
}

void display_rotation_complete_apply(
    const coffee_display_rotation::ApplyToken &token,
    uint8_t applied_rotation, bool succeeded) {
    TaskHandle_t touch_task = nullptr;
    bool notify_touch = false;
    portENTER_CRITICAL(&s_lock);
    const bool completed = coffee_display_rotation::complete_apply(
        &s_display_rotation_state, token, applied_rotation, succeeded,
        s_touch_task_ready, &notify_touch);
    if (completed) {
        display_rotation_state_publish_locked();
        if (notify_touch) touch_task = s_touch_task;
    }
    portEXIT_CRITICAL(&s_lock);
    if (touch_task != nullptr) xTaskNotifyGive(touch_task);
}

bool display_rotation_apply_pending(M5Canvas &canvas) {
    uint8_t rotation = COFFEE_DISPLAY_DEFAULT_ROTATION;
    uint32_t request_generation = 0;
    coffee_display_geometry_t previous = {};
    bool pending = false;
    bool touch_ready = false;
    bool touch_paused = false;
    portENTER_CRITICAL(&s_lock);
    pending = s_display_rotation_state.pending;
    rotation = s_display_rotation_state.requested_rotation;
    request_generation = s_display_rotation_state.request_generation;
    previous = s_display_geometry;
    touch_ready = s_touch_task_ready;
    touch_paused = s_display_rotation_state.touch_paused;
    portEXIT_CRITICAL(&s_lock);
    if (!pending || (touch_ready && !touch_paused)) return false;

    const bool ui_mutex_taken = s_display_ui_mutex == nullptr ||
        xSemaphoreTake(s_display_ui_mutex, 0) == pdTRUE;
    if (!ui_mutex_taken) return false;
    coffee_display_rotation::ApplyToken token = {};
    bool began = false;
    portENTER_CRITICAL(&s_lock);
    previous = s_display_geometry;
    began = coffee_display_rotation::begin_apply(
        &s_display_rotation_state, request_generation, rotation,
        s_touch_task_ready, &token);
    portEXIT_CRITICAL(&s_lock);
    if (!began) {
        if (s_display_ui_mutex != nullptr)
            xSemaphoreGive(s_display_ui_mutex);
        return false;
    }

    canvas.deleteSprite();
    M5.Display.setRotation(rotation);
    const int display_width = M5.Display.width();
    const int display_height = M5.Display.height();
    coffee_display_geometry_t expected = {};
    const bool supported = coffee_display_geometry_for_rotation(
        rotation, &expected) && display_width == expected.width &&
        display_height == expected.height;
    canvas.setColorDepth(16);
    const bool created = supported && canvas.createSprite(
        display_width, display_height) != nullptr;
    if (!created) {
        canvas.deleteSprite();
        M5.Display.setRotation(previous.rotation);
        canvas.setColorDepth(16);
        (void)canvas.createSprite(previous.width, previous.height);
        display_rotation_complete_apply(token, previous.rotation, false);
        if (s_display_ui_mutex != nullptr)
            xSemaphoreGive(s_display_ui_mutex);
        return false;
    }
    display_geometry_publish(rotation, static_cast<uint16_t>(display_width),
                             static_cast<uint16_t>(display_height),
                             COFFEE_DISPLAY_ROTATION_ERROR_NONE);
    canvas.fillScreen(kDisplayBackground);
    s_display_ui_available = false;
    portENTER_CRITICAL(&s_lock);
    s_status.display_ui_available = 0;
    s_status.display_ui_stale = 1;
    coffee_touch_event_ring_discard_pending(&s_touch_event_ring);
    portEXIT_CRITICAL(&s_lock);
    display_rotation_complete_apply(token, rotation, true);
    if (s_display_ui_mutex != nullptr)
        xSemaphoreGive(s_display_ui_mutex);

    if (display_capture_take(pdMS_TO_TICKS(20))) {
        s_display_has_presented = false;
        s_display_presented_generation = 0;
        s_display_presented_at_us = 0;
        (void)coffee_display_capture::invalidate_pending_for_rotation(
            &s_display_capture_slot, s_display_geometry.generation);
        xSemaphoreGive(s_display_capture_mutex);
    }
    M5.Display.startWrite();
    canvas.pushSprite(0, 0);
    M5.Display.endWrite();
    M5.Display.waitDisplay();
    return true;
}

void touch_event_store(const coffee_touch_event_t *event) {
    bool did_commit = false;
    portENTER_CRITICAL(&s_lock);
    coffee_touch_event_t committed = *event;
    committed.display_rotation = s_display_geometry.rotation;
    committed.display_geometry_generation = s_display_geometry.generation;
    const bool pushed = coffee_touch_event_ring_push(
        &s_touch_event_ring, &committed);
    did_commit = pushed;
    s_status.touch_events_overwritten = s_touch_event_ring.overwritten;
    portEXIT_CRITICAL(&s_lock);
    if (did_commit) coffee_data_plane_control_owner_wake_ui();
}

void touch_task(void *) {
    coffee_startup_diagnostics_checkpoint(
        "touch_task_enter", "touch", "enter", nullptr);
    TickType_t last_update_at = xTaskGetTickCount();
    bool first_sample = true;
    bool suppress_wake_touch_until_release = false;
    bool contact_present = false;
    for (;;) {
        vTaskDelayUntil(&last_update_at, pdMS_TO_TICKS(20));
        bool pause_for_rotation = false;
        portENTER_CRITICAL(&s_lock);
        pause_for_rotation = coffee_display_rotation::poll_touch_pause(
            &s_display_rotation_state);
        portEXIT_CRITICAL(&s_lock);
        if (pause_for_rotation) {
            if (contact_present) suppress_wake_touch_until_release = true;
            while (true) {
                portENTER_CRITICAL(&s_lock);
                const bool still_paused =
                    coffee_display_rotation::poll_touch_pause(
                        &s_display_rotation_state);
                portEXIT_CRITICAL(&s_lock);
                if (!still_paused) break;
                (void)ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(20));
            }
            continue;
        }
        if (!s_display_rotation_initialized) continue;
        M5.update();
        if (first_sample) {
            first_sample = false;
            coffee_startup_diagnostics_checkpoint(
                "touch_first_sample_returned", "touch", "ok", nullptr);
        }
        const bool center_button = M5.BtnB.wasPressed();
        const bool display_awake = __atomic_load_n(
            &s_display_touch_awake, __ATOMIC_ACQUIRE) != 0;
        const auto touch_count = M5.Touch.getCount();
        const auto detail = M5.Touch.getDetail(0);
        contact_present = touch_count != 0;
        const bool was_pressed = contact_present && detail.wasPressed();
        const bool touch_wake = !display_awake && was_pressed;
        if (center_button || touch_wake) {
            portENTER_CRITICAL(&s_lock);
            s_display_button_wake_pending = true;
            portEXIT_CRITICAL(&s_lock);
        }
        if (coffee_touch_wake_suppresses_event(
                display_awake, was_pressed, touch_count,
                &suppress_wake_touch_until_release)) {
            continue;
        }
        if (touch_count > 1 ||
            (contact_present && (detail.isPressed() || detail.wasReleased()))) {
            coffee_touch_event_t event = {};
            event.at_us = now_us();
            // M5GFX already rotates these coordinates, including points off
            // the LCD. BtnB on CoreS3 is synthesized from the same touch.
            event.x = detail.x;
            event.y = detail.y;
            event.distance_x = detail.distanceX();
            event.distance_y = detail.distanceY();
            event.touch_count = touch_count;
            event.pressed = contact_present && detail.isPressed();
            event.was_pressed = was_pressed;
            event.was_released = contact_present && detail.wasReleased();
            event.was_clicked = contact_present && detail.wasClicked();
            event.center_button = center_button;
            touch_event_store(&event);
        }
    }
}

void display_sound_service(coffee_shot_sounds::Observer &observer,
                           coffee_shot_sounds::ModeObserver &mode_observer,
                           const coffee_brew_runtime_snapshot_t &runtime,
                           bool brew_visible,
                           bool speaker_ready, uint8_t &applied_volume,
                           bool &speaker_active,
                           uint64_t &speaker_idle_since_us) {
    if (!speaker_ready) return;
    uint8_t timer;
    uint32_t epoch;
    uint64_t received_us;
    uint64_t normal_brew_start_us = 0;
    bool known;
    bool steam_known;
    bool steam_mode;
    uint8_t steam_source;
    uint8_t volume;
    bool muted;
    portENTER_CRITICAL(&s_lock);
    timer = s_snapshot.timer_state;
    received_us = s_snapshot.sample_rx_us;
    const BrewObservationSound observation =
        s_brew_observations.sound_locked(s_status);
    known = observation.known;
    epoch = observation.lifecycle_epoch;
    steam_known = s_snapshot.steam_mode_known;
    steam_mode = s_snapshot.steam_mode;
    steam_source = s_snapshot.steam_mode_source;
    volume = s_sound_volume;
    muted = s_sound_muted;
    normal_brew_start_us = observation.normal_brew_start_us;
    portEXIT_CRITICAL(&s_lock);
    const auto &request = runtime.native_request;
    const uint64_t admission_us = brew_visible && request.valid ?
        request.admission_us : 0;
    const uint64_t now = now_us();
    const bool sample_fresh = received_us != 0 && received_us <= now &&
        now - received_us <= static_cast<uint64_t>(kFreshMs) * 1000ULL;
    const auto mode_cue = mode_observer.update(
        sample_fresh && timer != COFFEE_MACHINE_TIMER_OFF,
        steam_known, steam_mode, steam_source);
    const auto shot_cue = observer.update(known && sample_fresh, timer, admission_us,
        normal_brew_start_us, epoch);
    const auto cue = mode_cue != coffee_shot_sounds::Cue::None ?
        mode_cue : shot_cue;
    if (volume != applied_volume) {
        M5.Speaker.setVolume(volume);
        applied_volume = volume;
    }
    if (muted || volume == 0) {
        if (speaker_active) {
            M5.Speaker.end();
            speaker_active = false;
        }
        speaker_idle_since_us = 0;
        return;
    }
    if (cue != coffee_shot_sounds::Cue::None) {
        speaker_idle_since_us = 0;
        if (!speaker_active) {
            if (!M5.Speaker.begin()) {
                // begin() may have enabled the amp or allocated a partial I2S
                // channel before failing. end() is the driver's cleanup path.
                M5.Speaker.end();
                return;
            }
            speaker_active = true;
        }
        coffee_shot_sounds::play(M5.Speaker, cue);
        return;
    }

    // isPlaying clears when PCM has entered the DMA buffers. Allow real time
    // for them to drain: overdue display iterations can run back-to-back.
    if (!speaker_active || M5.Speaker.isPlaying()) {
        speaker_idle_since_us = 0;
        return;
    }
    if (speaker_idle_since_us == 0 || now < speaker_idle_since_us) {
        speaker_idle_since_us = now;
        return;
    }
    if (now - speaker_idle_since_us <
        coffee_shot_sounds::kIdleReleaseGraceUs) return;
    M5.Speaker.end();
    speaker_active = false;
    speaker_idle_since_us = 0;
}

#include "display_render.hpp"

void display_task(void *) {
    coffee_startup_diagnostics_checkpoint(
        "display_task_enter", "display", "enter", nullptr);
    uint8_t initial_rotation = COFFEE_DISPLAY_DEFAULT_ROTATION;
    portENTER_CRITICAL(&s_lock);
    initial_rotation = s_display_rotation_state.requested_rotation;
    portEXIT_CRITICAL(&s_lock);
    M5.Display.setRotation(initial_rotation);
    const int initial_width = M5.Display.width();
    const int initial_height = M5.Display.height();
    coffee_display_geometry_t initial_geometry = {};
    if (!coffee_display_geometry_for_rotation(initial_rotation,
            &initial_geometry) || initial_width != initial_geometry.width ||
            initial_height != initial_geometry.height) {
        portENTER_CRITICAL(&s_lock);
        s_display_rotation_state.error =
            COFFEE_DISPLAY_ROTATION_ERROR_CANVAS;
        display_rotation_state_publish_locked();
        s_display_rotation_initialized = true;
        portEXIT_CRITICAL(&s_lock);
        coffee_startup_diagnostics_checkpoint(
            "display_rotation_init_failed", "display", "degraded",
            "rotation dimensions did not match CoreS3 panel");
        vTaskDelete(nullptr);
        return;
    }
    display_geometry_publish(initial_rotation,
        static_cast<uint16_t>(initial_width),
        static_cast<uint16_t>(initial_height),
        COFFEE_DISPLAY_ROTATION_ERROR_NONE);
    portENTER_CRITICAL(&s_lock);
    s_display_rotation_initialized = true;
    portEXIT_CRITICAL(&s_lock);
    // Both objects would otherwise occupy the 4 KiB task stack through the
    // entire shot-start refresh, including newlib's UTC formatter.
    struct DisplayTaskState {
        DisplayRenderState render;
        coffee_ota_upload_status_t ota;
        M5Canvas canvas{&M5.Display};
    };
    void *storage = heap_caps_calloc(1, sizeof(DisplayTaskState),
                                     MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (storage == nullptr) {
        coffee_startup_diagnostics_checkpoint("display_model_create_failed", "display",
            "degraded", "display state allocation failed");
        vTaskDelete(nullptr);
        return;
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
        coffee_startup_diagnostics_checkpoint(
            "display_canvas_create_failed", "display", "degraded",
            "display sprite allocation failed");
        portENTER_CRITICAL(&s_lock);
        s_display_task_ready = false;
        ++s_status.display_errors;
        portEXIT_CRITICAL(&s_lock);
        vTaskDelete(nullptr);
        return;
    }
    coffee_startup_diagnostics_checkpoint(
        "display_canvas_ready", "display", "ok", nullptr);
    coffee_shot_sounds::Observer sound_observer;
    coffee_shot_sounds::ModeObserver mode_sound_observer;
    auto speaker_config = M5.Speaker.config();
    speaker_config.sample_rate = coffee_shot_sounds::kOutputSampleRate;
    speaker_config.dma_buf_count = coffee_shot_sounds::kDmaBufferCount;
    speaker_config.dma_buf_len = coffee_shot_sounds::kDmaBufferLength;
    M5.Speaker.config(speaker_config);
    const bool speaker_ready = M5.Speaker.isEnabled();
    uint8_t applied_sound_volume = coffee_shot_sounds::kVolume;
    coffee_data_plane_sound_settings_get(&applied_sound_volume, nullptr);
    if (speaker_ready) M5.Speaker.setVolume(applied_sound_volume);
    coffee_startup_diagnostics_checkpoint("shot_sound_ready", "display",
        speaker_ready ? "ok" : "degraded",
        speaker_ready ? "speaker initialization deferred until first cue" :
                        "speaker unavailable");
    bool speaker_active = false;
    uint64_t speaker_idle_since_us = 0;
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
    TickType_t last_frame_at = xTaskGetTickCount();
    uint32_t last_generation = UINT32_MAX;
    uint64_t manual_awake_until_us = 0;
    coffee_display_timing::ScheduleClock schedule_clock;
    bool display_awake = true;
    bool last_ui_stale = true;
    bool ota_overlay_was_visible = false;
    bool ota_restore_pending = false;
    uint64_t previous_cycle_us = 0, previous_present_us = 0;
    portENTER_CRITICAL(&s_lock);
    s_status.display_awake = 1;
    portEXIT_CRITICAL(&s_lock);
    for (;;) {
        vTaskDelayUntil(&last_frame_at, pdMS_TO_TICKS(200));
        const uint64_t cycle_started = now_us();
        portENTER_CRITICAL(&s_lock);
        ++s_display_profile.cycles;
        if (previous_cycle_us) {
            unsigned bucket = (cycle_started - previous_cycle_us) / 5000;
            ++s_display_profile.cycle_intervals[bucket < 64 ? bucket : 63];
        }
        portEXIT_CRITICAL(&s_lock);
        previous_cycle_us = cycle_started;
        display_refresh_model(*render_state);
        display_sound_service(sound_observer, mode_sound_observer,
                              render_state->input,
                              render_state->frame.view == COFFEE_DISPLAY_BREW,
                              speaker_ready, applied_sound_volume,
                              speaker_active,
                              speaker_idle_since_us);
        if (display_rotation_apply_pending(canvas)) {
            last_generation = UINT32_MAX;
            last_ui_stale = true;
            coffee_data_plane_control_owner_wake_ui();
            continue;
        }
        if (!s_touch_task_ready) M5.update();
        const bool button_wake = s_touch_task_ready ? take_display_button_wake() :
                                                      M5.BtnB.wasPressed();
        uint64_t requested_wake_deadline_us = 0;
        const bool wake_pending = display_ui_wake_take(&requested_wake_deadline_us);
        const coffee_display_timing::Snapshot timing = display_timing_snapshot();
        const bool requested_wake = wake_pending &&
            requested_wake_deadline_us > timing.now_us;
        const bool manual_wake = button_wake || requested_wake;
        if (button_wake) {
            manual_awake_until_us = timing.now_us +
                static_cast<uint64_t>(kDisplayIdleMs) * 1000ULL;
        }
        if (requested_wake &&
            requested_wake_deadline_us > manual_awake_until_us) {
            manual_awake_until_us = requested_wake_deadline_us;
        }
        if (manual_wake) {
            portENTER_CRITICAL(&s_lock);
            ++s_status.display_manual_wakes;
            portEXIT_CRITICAL(&s_lock);
        }
        auto &ota_status = task->ota;
        memset(&ota_status, 0, sizeof(ota_status));
        const bool ota_status_available =
            coffee_data_plane_ota_status(nullptr, &ota_status);
        const coffee_ota_display::View ota_view =
            coffee_ota_display::make_view(
                ota_status_available ? ota_status.state : kOtaIdle,
                ota_status_available ? ota_status.journal_phase : 0,
                ota_status_available ? ota_status.error : nullptr,
                ota_status_available ? ota_status.received_bytes : 0,
                ota_status_available ? ota_status.size_bytes : 0);
        const coffee_ota_display::FramePlan frame_plan =
            coffee_ota_display::make_frame_plan(
                ota_view, ota_overlay_was_visible, ota_restore_pending);
        bool ui_stale = display_ui_stale_at(
            timing.ui_available, timing.ui_publish_us, timing.now_us);
        bool ui_stale_changed = ui_stale != last_ui_stale;
        auto power_reason = coffee_display_timing::power_reason(
            timing, manual_awake_until_us, frame_plan.keep_awake,
            frame_plan.clear_previous_overlay, kDisplayIdleMs);
        if (power_reason == coffee_display_timing::PowerReason::Idle &&
            !schedule_clock.allows_sleep(timing.sleep_settings,
                timing.sleep_settings.enabled && timing.sleep_settings.scheduled ?
                    time(nullptr) : 0)) {
            power_reason = coffee_display_timing::PowerReason::KeptAwake;
        }
        portENTER_CRITICAL(&s_lock);
        coffee_text_copy(s_status.display_power_reason,
            sizeof(s_status.display_power_reason), coffee_display_timing::reason_name(power_reason));
        portEXIT_CRITICAL(&s_lock);
        if (power_reason == coffee_display_timing::PowerReason::Idle) {
            if (display_awake) {
                M5.Display.sleep();
                display_awake = false;
                __atomic_store_n(&s_display_touch_awake, 0, __ATOMIC_RELEASE);
                portENTER_CRITICAL(&s_lock);
                s_status.display_awake = 0;
                ++s_status.display_sleep_transitions;
                s_status.display_last_sleep_us = now_us();
                const uint64_t uart_age_ms = coffee_display_timing::age_us(
                    timing.uart_activity_us, timing.now_us) / 1000ULL;
                s_status.display_last_sleep_uart_age_ms =
                    timing.uart_activity_us == 0 || uart_age_ms > UINT32_MAX ?
                        UINT32_MAX : static_cast<uint32_t>(uart_age_ms);
                portEXIT_CRITICAL(&s_lock);
            }
            portENTER_CRITICAL(&s_lock);
            ++s_status.display_stale_skipped;
            portEXIT_CRITICAL(&s_lock);
            display_capture_service(canvas, display_awake);
            continue;
        }
        bool waking = !display_awake;
        const bool data_changed =
            (memcmp(&render_state->frame, &render_state->previous_frame,
                    sizeof(render_state->frame)) != 0 ||
             render_state->machine.graph_sequence != render_state->graph_sequence);
        if (!frame_plan.force_render && !data_changed && timing.ui_generation == last_generation &&
            !waking && !manual_wake && !ui_stale_changed) {
            portENTER_CRITICAL(&s_lock);
            ++s_status.display_skipped;
            portEXIT_CRITICAL(&s_lock);
            display_capture_service(canvas, display_awake);
            continue;
        }
        const coffee_display_ui_command_t *commands = nullptr;
        const coffee_display_ui_graph_t *graph = nullptr;
        size_t command_count = 0;
        uint32_t rendered_generation = 0;
        uint32_t rendered_geometry_generation = 0;
        const bool ui_acquired = frame_plan.acquire_ui &&
            coffee_data_plane_display_ui_acquire_for_geometry(
                &commands, &command_count, &graph, &rendered_generation,
                &rendered_geometry_generation);
        (void)rendered_geometry_generation;
        if (!ui_acquired && !frame_plan.draw_overlay) {
            // Keep the last complete frame during a busy mailbox, including
            // OTA restoration. Never replace it with an intermediate blank.
            ota_restore_pending = frame_plan.clear_previous_overlay;
            display_capture_service(canvas, display_awake);
            continue;
        }
        if (ui_acquired) {
            // Retain the immutable layout locally. The editor never shares a
            // lock with drawing or the display bus transfer.
            if (render_state->layout_generation != rendered_generation) {
                memcpy(render_state->commands, commands, command_count * sizeof(*commands));
                if (graph != nullptr) render_state->graph = *graph;
                render_state->layout_generation = rendered_generation;
            }
            coffee_data_plane_display_ui_release();
            commands = render_state->commands;
            graph = &render_state->graph;
            const uint64_t signature = display_frame_signature(commands, command_count, graph, *render_state);
            if (!frame_plan.force_render && !waking && !manual_wake && !ui_stale_changed &&
                render_state->signature == signature) {
                last_generation = rendered_generation;
                render_state->previous_frame = render_state->frame;
                render_state->graph_sequence = render_state->machine.graph_sequence;
                portENTER_CRITICAL(&s_lock);
                ++s_status.display_skipped;
                portEXIT_CRITICAL(&s_lock);
                display_capture_service(canvas, display_awake);
                continue;
            }
            render_state->signature = signature;
        }
        if (frame_plan.draw_overlay) {
            display_ota_overlay(canvas, ota_status, ota_view);
        } else if (ui_acquired) {
            // Layouts do not expire; sensor freshness belongs to native fields.
            const auto acquired_timing = display_timing_snapshot();
            ui_stale = display_ui_stale_at(
                acquired_timing.ui_available, acquired_timing.ui_publish_us,
                acquired_timing.now_us);
            display_retained_apply(canvas, commands, command_count, graph, *render_state);
            if (ui_stale) {
                // This native health marker makes a frozen temperature visibly stale.
                canvas.drawCircle(canvas.width() - 90, 23, 3, kDisplayAmber);
            }
        }
        if (ui_acquired) {
            last_generation = rendered_generation;
            last_ui_stale = ui_stale;
            render_state->previous_frame = render_state->frame;
            render_state->graph_sequence = render_state->machine.graph_sequence;
        }
        uint64_t render_done = now_us();
        if (waking) {
            // Compose a complete frame before waking the panel. A failed UI
            // acquisition must not expose an uninitialized canvas.
            M5.Display.wakeup();
            display_awake = true;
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
        uint64_t finished = now_us();
        ota_overlay_was_visible = frame_plan.draw_overlay;
        ota_restore_pending = frame_plan.clear_previous_overlay &&
                              !ui_acquired;
        if (ota_view.phase == coffee_ota_display::Phase::Installing) {
            record_ota_rebooting_frame(ota_status.transaction_id);
        }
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
        if (previous_present_us) {
            bucket = (finished - previous_present_us) / 5000;
            ++s_display_profile.present_intervals[bucket < 64 ? bucket : 63];
        }
        previous_present_us = finished;
        s_status.display_ui_stale = ui_stale ? 1 : 0;
        s_status.last_render_us = render_us;
        s_status.last_push_us = push_us;
        if (render_us > s_status.max_render_us) s_status.max_render_us = render_us;
        if (push_us > s_status.max_push_us) s_status.max_push_us = push_us;
        if (finished - cycle_started >= 200000ULL) {
            ++s_status.display_skipped;
            last_frame_at = xTaskGetTickCount();
        }
        portEXIT_CRITICAL(&s_lock);
        if (display_capture_take(portMAX_DELAY)) {
            s_display_has_presented = true;
            ++s_display_presented_generation;
            s_display_presented_at_us = finished;
            xSemaphoreGive(s_display_capture_mutex);
        }
        display_capture_service(canvas, display_awake);
    }
}

// Called synchronously before native workers start. Python's installed profile
// wins; the legacy NVS value is a read-only fallback and is rechecked after I/O.
const char *load_target_from_nvs() {
    portENTER_CRITICAL(&s_lock);
    const bool python_profile = s_target_profile_configured;
    portEXIT_CRITICAL(&s_lock);
    if (python_profile) return "python_profile";
    nvs_handle_t handle;
    if (nvs_open("coffee", NVS_READONLY, &handle) != ESP_OK) {
        return "default_target";
    }
    int32_t target = 940;
    esp_err_t result = nvs_get_i32(handle, "target_tenths", &target);
    nvs_close(handle);
    if (result != ESP_OK || target < 0 || target > 1500) {
        return "default_target";
    }
    portENTER_CRITICAL(&s_lock);
    const bool python_profile_installed = s_target_profile_configured;
    if (!python_profile_installed) {
        s_target_c = static_cast<float>(target) / 10.0f;
    }
    portEXIT_CRITICAL(&s_lock);
    return python_profile_installed ? "python_profile" : "legacy_nvs";
}

bool display_ui_storage_initialize() {
    if (s_display_ui_storage_attempted) {
        return s_display_ui_storage_available;
    }
    s_display_ui_storage_attempted = true;
    const size_t command_slots =
        static_cast<size_t>(COFFEE_DISPLAY_UI_MAX_COMMANDS) * 3U;
    const size_t command_bytes =
        command_slots * sizeof(coffee_display_ui_command_t);
    const size_t graph_bytes = 3U * sizeof(coffee_display_ui_graph_t);
    s_display_ui_storage = static_cast<coffee_display_ui_command_t *>(
        heap_caps_calloc(1U, command_bytes + graph_bytes,
                         MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (s_display_ui_storage == nullptr) {
        portENTER_CRITICAL(&s_lock);
        s_status.display_ui_storage_available = 0;
        ++s_status.display_ui_errors;
        portEXIT_CRITICAL(&s_lock);
        return false;
    }
    s_display_ui_parse_buffer = s_display_ui_storage;
    s_display_ui_commands[0] = s_display_ui_storage +
        COFFEE_DISPLAY_UI_MAX_COMMANDS;
    s_display_ui_commands[1] = s_display_ui_storage +
        (2U * COFFEE_DISPLAY_UI_MAX_COMMANDS);
    s_display_ui_graph_storage = reinterpret_cast<coffee_display_ui_graph_t *>(
        reinterpret_cast<uint8_t *>(s_display_ui_storage) + command_bytes);
    s_display_ui_graph_parse_buffer = s_display_ui_graph_storage;
    s_display_ui_graph_commands[0] = s_display_ui_graph_storage + 1U;
    s_display_ui_graph_commands[1] = s_display_ui_graph_storage + 2U;
    s_display_ui_storage_available = true;
    portENTER_CRITICAL(&s_lock);
    s_status.display_ui_storage_available = 1;
    portEXIT_CRITICAL(&s_lock);
    return true;
}

}  // namespace
