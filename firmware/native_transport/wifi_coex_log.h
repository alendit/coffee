// Include only in the ESP32-S3 Wi-Fi OS adapter. Preserve both IDF log
// callback signatures and bypass formatting during radio startup and display status reads.
#pragma once
#include <stdbool.h>
#include <stdarg.h>
#include "esp_attr.h"
#include "esp_log.h"

bool coffee_radio_starting_here(void);
bool coffee_display_querying_here(void);

static void IRAM_ATTR coffee_wifi_logv(esp_log_level_t level, const char *tag,
                                      const char *format, va_list args) {
    if (!coffee_radio_starting_here() && !coffee_display_querying_here())
        esp_log_writev(level, tag, format, args);
}

static void IRAM_ATTR coffee_wifi_log(esp_log_level_t level, const char *tag,
                                     const char *format, ...) {
    va_list args;
    va_start(args, format);
    coffee_wifi_logv(level, tag, format, args);
    va_end(args);
}

#define esp_log_write coffee_wifi_log
#define esp_log_writev coffee_wifi_logv
