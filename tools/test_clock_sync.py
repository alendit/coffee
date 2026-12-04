"""Host witness for the production native SNTP lifecycle owner."""

from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]


ESP_ERR_H = r"""
#ifndef ESP_ERR_H
#define ESP_ERR_H
typedef int esp_err_t;
#define ESP_OK 0
#define ESP_FAIL 0x101
#endif
"""

ESP_NETIF_H = r"""
#ifndef ESP_NETIF_H
#define ESP_NETIF_H
#include "esp_err.h"
typedef esp_err_t (*esp_netif_callback_fn)(void *context);
esp_err_t esp_netif_tcpip_exec(esp_netif_callback_fn fn, void *context);
#endif
"""

ESP_NETIF_SNTP_H = r"""
#ifndef ESP_NETIF_SNTP_H
#define ESP_NETIF_SNTP_H
#include <stdbool.h>
#include <stdint.h>
#include <sys/time.h>
#include "esp_netif.h"
typedef void (*esp_sntp_time_cb_t)(struct timeval *tv);
typedef struct {
    const char *server;
    bool start;
    bool wait_for_sync;
    esp_sntp_time_cb_t sync_cb;
} esp_sntp_config_t;
#define ESP_NETIF_SNTP_DEFAULT_CONFIG(value) \
    ((esp_sntp_config_t){.server = (value), .start = true, \
                         .wait_for_sync = true, .sync_cb = 0})
esp_err_t esp_netif_sntp_init(const esp_sntp_config_t *config);
esp_err_t esp_netif_sntp_start(void);
void esp_netif_sntp_deinit(void);
#endif
"""

ESP_SNTP_H = r"""
#ifndef ESP_SNTP_H
#define ESP_SNTP_H
#include <stdint.h>
void esp_sntp_set_sync_interval(uint32_t interval_ms);
#endif
"""

HARNESS_C = r"""
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <sys/time.h>
#include "clock_sync.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "esp_sntp.h"

static unsigned init_calls;
static unsigned start_calls;
static unsigned deinit_calls;
static unsigned interval_calls;
static uint32_t interval_ms;
static unsigned tcpip_calls;
static unsigned ui_wakes;
static bool in_tcpip_context;
static esp_err_t init_result;
static esp_err_t start_result;
static esp_sntp_config_t last_config;

void coffee_data_plane_control_owner_wake_ui(void) {
    assert(coffee_clock_sync_status() & COFFEE_CLOCK_SYNC_STATUS_SYNCHRONIZED);
    ++ui_wakes;
}

esp_err_t esp_netif_sntp_init(const esp_sntp_config_t *config) {
    ++init_calls;
    last_config = *config;
    return init_result;
}
esp_err_t esp_netif_sntp_start(void) {
    ++start_calls;
    return start_result;
}
void esp_netif_sntp_deinit(void) { ++deinit_calls; }
esp_err_t esp_netif_tcpip_exec(esp_netif_callback_fn fn, void *context) {
    ++tcpip_calls;
    bool was_in_tcpip_context = in_tcpip_context;
    in_tcpip_context = true;
    esp_err_t result = fn(context);
    in_tcpip_context = was_in_tcpip_context;
    return result;
}
void esp_sntp_set_sync_interval(uint32_t value) {
    assert(in_tcpip_context);
    ++interval_calls;
    interval_ms = value;
}

int main(void) {
    assert(coffee_clock_sync_set_connected(false) == ESP_OK);
    assert(init_calls == 0 && start_calls == 0 && deinit_calls == 0);
    assert(interval_calls == 0);

    init_result = ESP_FAIL;
    assert(coffee_clock_sync_set_connected(true) == ESP_FAIL);
    assert(init_calls == 1 && start_calls == 0);
    assert(interval_calls == 0 && tcpip_calls == 0);
    assert(strcmp(last_config.server, "pool.ntp.org") == 0);
    assert(!last_config.start && !last_config.wait_for_sync);
    assert(last_config.sync_cb != 0);
    assert(coffee_clock_sync_status() == 0);

    init_result = ESP_OK;
    start_result = ESP_FAIL;
    assert(coffee_clock_sync_set_connected(true) == ESP_FAIL);
    assert(init_calls == 2 && start_calls == 1 && deinit_calls == 1);
    assert(interval_calls == 1 && tcpip_calls == 1);
    assert(interval_ms == 86400000U && coffee_clock_sync_status() == 0);

    start_result = ESP_OK;
    assert(coffee_clock_sync_set_connected(true) == ESP_OK);
    assert(init_calls == 3 && start_calls == 2 && deinit_calls == 1);
    assert(interval_calls == 2 && tcpip_calls == 2);
    assert(coffee_clock_sync_status() == COFFEE_CLOCK_SYNC_STATUS_RUNNING);
    assert(coffee_clock_sync_set_connected(true) == ESP_OK);
    assert(init_calls == 3 && start_calls == 2 && interval_calls == 2);

    struct timeval tv = {0};
    assert(ui_wakes == 0);
    last_config.sync_cb(&tv);
    assert(ui_wakes == 1);
    assert(coffee_clock_sync_status() ==
           (COFFEE_CLOCK_SYNC_STATUS_RUNNING |
            COFFEE_CLOCK_SYNC_STATUS_SYNCHRONIZED));

    assert(coffee_clock_sync_set_connected(false) == ESP_OK);
    assert(deinit_calls == 2);
    assert(coffee_clock_sync_status() == COFFEE_CLOCK_SYNC_STATUS_SYNCHRONIZED);
    assert(coffee_clock_sync_set_connected(false) == ESP_OK);
    assert(deinit_calls == 2);

    assert(coffee_clock_sync_set_connected(true) == ESP_OK);
    assert(init_calls == 4 && start_calls == 3 && interval_calls == 3);
    assert(tcpip_calls == 3);
    assert(interval_ms == 86400000U);
    assert(coffee_clock_sync_status() ==
           (COFFEE_CLOCK_SYNC_STATUS_RUNNING |
            COFFEE_CLOCK_SYNC_STATUS_SYNCHRONIZED));
    return 0;
}
"""


class NativeClockSyncTests(unittest.TestCase):
    def test_idf_native_interval_and_link_lifecycle(self):
        compiler = shutil.which("cc") or shutil.which("clang") or shutil.which("gcc")
        if compiler is None:
            self.skipTest("host C compiler is unavailable")
        with tempfile.TemporaryDirectory(prefix="coffee-clock-sync-") as temp:
            temp_path = Path(temp)
            include = temp_path / "include"
            include.mkdir()
            (include / "esp_err.h").write_text(ESP_ERR_H, encoding="utf-8")
            (include / "esp_netif.h").write_text(ESP_NETIF_H, encoding="utf-8")
            (include / "esp_netif_sntp.h").write_text(
                ESP_NETIF_SNTP_H, encoding="utf-8")
            (include / "esp_sntp.h").write_text(ESP_SNTP_H, encoding="utf-8")
            harness = temp_path / "clock_sync_harness.c"
            harness.write_text(HARNESS_C, encoding="utf-8")
            executable = temp_path / "clock_sync_harness"
            subprocess.run([
                compiler, "-std=c11", "-Wall", "-Wextra", "-Werror",
                "-I", str(include), "-I", str(ROOT / "firmware/native_transport"),
                str(ROOT / "firmware/native_transport/clock_sync.c"),
                str(harness), "-o", str(executable),
            ], check=True, capture_output=True, text=True)
            subprocess.run([str(executable)], check=True, capture_output=True,
                           text=True)


if __name__ == "__main__":
    unittest.main()
