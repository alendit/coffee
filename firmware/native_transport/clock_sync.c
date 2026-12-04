#include <stdbool.h>
#include <stdatomic.h>
#include <stdint.h>
#include <sys/time.h>

#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "esp_sntp.h"

#include "clock_sync.h"
#include "data_plane.h"

#define COFFEE_SNTP_SYNC_INTERVAL_MS (24U * 60U * 60U * 1000U)

static bool s_initialized;
static bool s_running;
static atomic_bool s_synchronized;

/* IDF's setter is a plain global write; serialize it with lwIP's readers. */
static esp_err_t clock_sync_set_interval_on_tcpip(void *context) {
    const uint32_t interval_ms = *(const uint32_t *)context;
    esp_sntp_set_sync_interval(interval_ms);
    return ESP_OK;
}

static void clock_sync_time_changed(struct timeval *tv) {
    (void)tv;
    atomic_store_explicit(&s_synchronized, true, memory_order_release);
    // Standby can be waiting for a valid wall clock before loading statistics.
    coffee_data_plane_control_owner_wake_ui();
}

esp_err_t coffee_clock_sync_set_connected(bool connected) {
    if (!connected) {
        if (s_initialized) {
            esp_netif_sntp_deinit();
            s_initialized = false;
        }
        s_running = false;
        return ESP_OK;
    }

    if (s_initialized && s_running) {
        return ESP_OK;
    }

    if (!s_initialized) {
        esp_sntp_config_t config =
            ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
        config.start = false;
        config.wait_for_sync = false;
        config.sync_cb = clock_sync_time_changed;

        esp_err_t error = esp_netif_sntp_init(&config);
        if (error != ESP_OK) {
            return error;
        }
        s_initialized = true;
    }

    uint32_t interval_ms = COFFEE_SNTP_SYNC_INTERVAL_MS;
    esp_err_t error = esp_netif_tcpip_exec(
        clock_sync_set_interval_on_tcpip, &interval_ms);
    if (error != ESP_OK) {
        esp_netif_sntp_deinit();
        s_initialized = false;
        s_running = false;
        return error;
    }

    error = esp_netif_sntp_start();
    if (error != ESP_OK) {
        esp_netif_sntp_deinit();
        s_initialized = false;
        s_running = false;
        return error;
    }

    s_running = true;
    return ESP_OK;
}

uint8_t coffee_clock_sync_status(void) {
    uint8_t status = 0;
    if (s_running) {
        status |= COFFEE_CLOCK_SYNC_STATUS_RUNNING;
    }
    if (atomic_load_explicit(&s_synchronized, memory_order_acquire)) {
        status |= COFFEE_CLOCK_SYNC_STATUS_SYNCHRONIZED;
    }
    return status;
}
