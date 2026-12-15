#include "transport_core.h"
#include "control_core.h"
#include <assert.h>
#include <setjmp.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

typedef int esp_err_t;
typedef int nvs_handle_t;
typedef uintptr_t mp_obj_t;
typedef int qstr;
#define ESP_OK 0
#define ESP_ERR_NVS_NOT_FOUND 1
#define ESP_ERR_INVALID_ARG 2
#define NVS_READONLY 0
#define NVS_READWRITE 1
#define MALLOC_CAP_SPIRAM 1
#define MALLOC_CAP_8BIT 2
#define mp_const_true 1
#define mp_const_false 2
#define mp_const_none 3
static const int mp_type_OSError;
#define MP_QSTR_enabled 1
#define MP_QSTR_error 2
#define MP_ERROR_TEXT(x) x
static bool capture_locked, stored, saved_enabled, fail_commit, dict_enabled;
static unsigned telemetry_records, allocations, commits;
static coffee_capture_record_t last_telemetry;
static jmp_buf failure;
static struct {
    coffee_capture_ring_t *storage_records;
    uint32_t storage_queue_high_water, capture_sequence;
} coffee_uart;
static void capture_lock(void) { assert(!capture_locked); capture_locked = true; }
static void capture_unlock(void) { assert(capture_locked); capture_locked = false; }
static void *heap_caps_calloc(size_t n, size_t size, int caps) {
    assert(!capture_locked && caps == 3); allocations++; return calloc(n, size);
}
static void heap_caps_free(void *p) { assert(!capture_locked); free(p); }
static esp_err_t nvs_open(const char *name, int mode, nvs_handle_t *h) {
    assert(!capture_locked && strcmp(name, "coffee_capture") == 0);
    *h = mode;
    return !stored && mode == NVS_READONLY ? ESP_ERR_NVS_NOT_FOUND : ESP_OK;
}
static esp_err_t nvs_get_u8(nvs_handle_t h, const char *key, uint8_t *value) {
    assert(!capture_locked && h == NVS_READONLY && strcmp(key,"enabled") == 0);
    *value = saved_enabled; return ESP_OK;
}
static bool pending_enabled;
static esp_err_t nvs_set_u8(nvs_handle_t h, const char *key, uint8_t value) {
    assert(!capture_locked && h == NVS_READWRITE && strcmp(key,"enabled") == 0);
    pending_enabled = value != 0; return ESP_OK;
}
static esp_err_t nvs_commit(nvs_handle_t h) {
    assert(!capture_locked && h == NVS_READWRITE); commits++;
    if (fail_commit) return 99;
    stored = true; saved_enabled = pending_enabled; return ESP_OK;
}
static void nvs_close(nvs_handle_t h) { (void)h; assert(!capture_locked); }
static const char *esp_err_to_name(int e) { (void)e; return "test error"; }
static void mp_raise_TypeError(const char *s) { (void)s; longjmp(failure, 1); }
static void mp_raise_msg(const int *t, const char *s) { (void)t; (void)s; longjmp(failure, 1); }
static void mp_raise_msg_varg(const int *t, const char *s, const char *e) {
    (void)t; (void)s; (void)e; longjmp(failure, 1);
}
static mp_obj_t mp_obj_new_dict(int n) { (void)n; assert(!capture_locked); return 4; }
static mp_obj_t mp_obj_new_str(const char *s, size_t n) { (void)s; (void)n; return 5; }
static void dict_store(mp_obj_t d, qstr key, mp_obj_t v) {
    (void)d; assert(!capture_locked);
    if (key == MP_QSTR_enabled) dict_enabled = v == mp_const_true;
}
static void coffee_data_plane_capture(const coffee_capture_record_t *r) {
    assert(!capture_locked); telemetry_records++; last_telemetry = *r;
}

#include "uart_capture_bridge.inc"

static void record_both(void) {
    const uint8_t bytes[] = {0x81, 0x42};
    (void)record_capture(0, COFFEE_ORIGIN_MIRRORED, bytes, 2, 2,
                         100, 200, 0, true, true, COFFEE_CAPTURE_COMPLETE);
    assert(last_telemetry.length == 2 && last_telemetry.bytes[1] == 0x42);
    coffee_control_event_t event = {0};
    event.direction = 1; event.length = 2; event.original[1] = 0x77;
    event.output_length = 2; event.output[1] = 0x55;
    event.service_owner_count = 1; event.service_owner_ids[0] = 81;
    event.frame_id = 74; event.rx_us = 100;
    (void)record_control_capture(&event, 2, 200, COFFEE_CAPTURE_COMPLETE);
    assert(last_telemetry.length == 2 && last_telemetry.bytes[1] == 0x77);
    assert(last_telemetry.tx_fifo_enqueued == 2 && last_telemetry.tx_fifo_enqueued_us == 200);
    assert(last_telemetry.frame_id == 74 && last_telemetry.rx_read_us == 100);
    assert(last_telemetry.control_owner_count == 1 && last_telemetry.control_owner_ids[0] == 81);
    assert(last_telemetry.output_bytes[1] == 0x55 && last_telemetry.record_type == 1);
    event.service_owner_count = 9;
    unsigned before = telemetry_records;
    record_control_capture(&event, 2, 201, COFFEE_CAPTURE_COMPLETE);
    assert(telemetry_records == before);
}

int main(void) {
    uart_capture_settings_load();
    assert(!uart_capture_enabled && uart_capture_settings_error == ESP_OK);
    record_both();
    assert(telemetry_records == 2 && allocations == 0 && commits == 0);
    assert(coffee_uart.storage_records == NULL);
    coffee_uart_uart_capture_settings(0, NULL);
    assert(!dict_enabled);

    mp_obj_t enabled = mp_const_true;
    coffee_uart_uart_capture_settings(1, &enabled);
    assert(dict_enabled && saved_enabled && allocations == 1);
    record_both();
    assert(telemetry_records == 4 && coffee_uart.storage_records->count == 2);

    fail_commit = true;
    mp_obj_t disabled = mp_const_false;
    if (setjmp(failure) == 0) {
        coffee_uart_uart_capture_settings(1, &disabled);
        assert(!"commit failure must reach caller");
    }
    assert(uart_capture_enabled && coffee_uart.storage_records->count == 2);
    fail_commit = false;
    coffee_uart.storage_records->dropped = 7;
    coffee_uart_uart_capture_settings(1, &disabled);
    assert(!dict_enabled && !saved_enabled && coffee_uart.storage_records->count == 0);
    record_both();
    assert(telemetry_records == 6 && coffee_uart.storage_records->count == 0);
    assert(coffee_uart.storage_records->dropped == 7 && allocations == 1);

    uart_capture_settings_loaded = false; uart_capture_enabled = true;
    uart_capture_settings_load();
    assert(!uart_capture_enabled); // persisted off survives initialization
    coffee_uart_uart_capture_settings(1, &enabled);
    uart_capture_settings_loaded = false; uart_capture_enabled = false;
    uart_capture_settings_load();
    assert(uart_capture_enabled); // persisted on survives initialization
    record_both();
    assert(telemetry_records == 8 && coffee_uart.storage_records->count == 2);
    mp_obj_t invalid = 42;
    if (setjmp(failure) == 0) {
        coffee_uart_uart_capture_settings(1, &invalid);
        assert(!"non-boolean must be rejected");
    }
    coffee_control_event_t injection = {0};
    injection.injection = true; injection.rx_us = 1;
    injection.output_length = 3; injection.output[2] = 0x89;
    record_control_capture(&injection, 1, 202, COFFEE_CAPTURE_TX_STALLED);
    assert(telemetry_records == 9 && last_telemetry.record_type == 2);
    assert(last_telemetry.origin == COFFEE_ORIGIN_GENERATED && last_telemetry.rx_read_us == 0);
    assert(last_telemetry.length == 3 && last_telemetry.bytes[2] == 0x89);
    assert(last_telemetry.tx_fifo_enqueued == 1 && last_telemetry.flags == COFFEE_CAPTURE_TX_STALLED);
    free(coffee_uart.storage_records);
    puts("PASS capture: default off, persistent toggle, failed save, queue discard, telemetry in both modes; no NVS/allocation under capture lock");
}
