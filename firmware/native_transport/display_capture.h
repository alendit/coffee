#pragma once
#include "data_plane.h"

// Capture status is a detached snapshot. Only the display task may lend
// its canvas to the synchronous service. Locked calls hold the capture mutex.
static_assert(sizeof(coffee_display_capture_status_t) == 112 &&
              offsetof(coffee_display_capture_status_t, presented_at_us) == 88 &&
              offsetof(coffee_display_capture_status_t, state) == 109 &&
              sizeof(coffee_display_capture_result_t) == 4, "capture ABI");
static_assert(COFFEE_DISPLAY_CAPTURE_BYTES == 230400 &&
              COFFEE_DISPLAY_CAPTURE_READ_MAX == 4096 &&
              COFFEE_DISPLAY_CAPTURE_ID_BYTES == 33, "capture limits");
extern "C" {
#ifndef ESP_PLATFORM
void coffee_display_capture_open_locked(bool ready);
void coffee_display_capture_present(uint64_t time_us);
void coffee_display_capture_rotate(uint32_t generation);
#endif
void coffee_display_capture_service(void *canvas, bool awake);
}
