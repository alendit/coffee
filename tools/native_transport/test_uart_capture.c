#include "transport_core.h"
#include "uart_history.h"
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
#define ESP_ERR_NVS_NOT_FOUND 0x1102
#define ESP_ERR_NO_MEM 0x101
#define ESP_ERR_INVALID_ARG 0x102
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
static bool capture_locked, stored, fail_commit, dict_enabled, fail_allocation;
static uint8_t saved_enabled;
static unsigned telemetry_records, allocations, commits;
static coffee_capture_record_t last_telemetry;
static jmp_buf failure;
static void capture_lock(void) { assert(!capture_locked); capture_locked = true; }
static void capture_unlock(void) { assert(capture_locked); capture_locked = false; }
static void *heap_caps_calloc(size_t n, size_t size, int caps) {
    assert(!capture_locked && caps == 3); assert(n == 1 && size == 9736);
    if (fail_allocation) return NULL;
    allocations++;
    return calloc(n, size);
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
static bool data_locked;
void coffee_slot_lock(bool enter) {
    assert(!capture_locked && data_locked != enter);
    data_locked = enter;
}
uint64_t coffee_slot_clock(void) { assert(data_locked); return 1024; }
bool coffee_capture_send(const coffee_capture_record_t *r, bool *sent, uint32_t *depth) {
    assert(!capture_locked && !data_locked);
    assert(r->sequence == ++telemetry_records);
    last_telemetry = *r;
    *sent = true;
    *depth = 1;
    return true;
}
static void check_queue(uint32_t count, uint32_t high_water, uint32_t lost) {
    uint32_t depth, high, dropped;
    coffee_uart_storage_queue_snapshot(&depth, &high, &dropped);
    assert(depth == count && high == high_water && dropped == lost);
}

#include "uart_capture_bridge.inc"

static void record_both(void) {
    const uint8_t bytes[] = {0x81, 0x42};
    (void)coffee_uart_record(0, COFFEE_ORIGIN_MIRRORED, bytes, 2, 2,
                         100, 200, 0, true, true, COFFEE_CAPTURE_COMPLETE);
    assert(last_telemetry.length == 2 && last_telemetry.bytes[1] == 0x42);
    assert(last_telemetry.rx_read_us == 100 && last_telemetry.tx_fifo_enqueued_us == 200);
    assert(last_telemetry.timing_flags == (COFFEE_TIMING_RX | COFFEE_TIMING_TX_LOCK_WAIT |
                                           COFFEE_TIMING_TX_ENQUEUE));
    coffee_control_event_t event = {0};
    event.direction = 1; event.length = 2; event.original[1] = 0x77;
    event.output_length = 2; event.output[1] = 0x55;
    event.service_owner_count = 1; event.service_owner_ids[0] = 81;
    event.frame_id = 74; event.rx_us = 100;
    (void)coffee_uart_record_control(&event, 2, 200, COFFEE_CAPTURE_COMPLETE);
    assert(last_telemetry.length == 2 && last_telemetry.bytes[1] == 0x77);
    assert(last_telemetry.tx_fifo_enqueued == 2 && last_telemetry.tx_fifo_enqueued_us == 200);
    assert(last_telemetry.frame_id == 74 && last_telemetry.rx_read_us == 100);
    assert(last_telemetry.control_owner_count == 1 && last_telemetry.control_owner_ids[0] == 81);
    assert(last_telemetry.output_bytes[1] == 0x55 && last_telemetry.record_type == 1);
    event.service_owner_count = 9;
    unsigned before = telemetry_records;
    coffee_uart_record_control(&event, 2, 201, COFFEE_CAPTURE_COMPLETE);
    assert(telemetry_records == before);
}

int main(int argc, char **argv) {
    assert(argc == 2);
    stored = strcmp(argv[1], "missing") != 0;
    fail_allocation = !strcmp(argv[1], "out-of-memory");
    saved_enabled = !strcmp(argv[1], "corrupt") ? 2 : strcmp(argv[1], "disabled") != 0;
    coffee_history_restore();
    coffee_uart_uart_capture_settings(0, NULL);
    int32_t error = -1;
    assert(coffee_history_settings(&error) == dict_enabled);
    assert(error == (fail_allocation ? ESP_ERR_NO_MEM :
                     stored && saved_enabled == 2 ? ESP_ERR_INVALID_ARG : ESP_OK));
    assert(dict_enabled == (stored && saved_enabled == 1 && !fail_allocation));
    record_both();
    assert(telemetry_records == 2 && !commits);
    check_queue(dict_enabled ? 2 : 0, dict_enabled ? 2 : 0, 0);
    if (dict_enabled) {
        assert(allocations == 1);
        return 0;
    }
    assert(!allocations);
    mp_obj_t enabled = mp_const_true;
    if (fail_allocation) {
        if (setjmp(failure) == 0) {
            coffee_uart_uart_capture_settings(1, &enabled);
            assert(!"allocation failure must reach caller");
        }
        assert(!commits && !allocations);
        fail_allocation = false;
    }
    coffee_uart_uart_capture_settings(1, &enabled);
    assert(dict_enabled && saved_enabled && allocations == 1);
    record_both();
    check_queue(2, 2, 0);
    fail_commit = true;
    mp_obj_t disabled = mp_const_false;
    if (setjmp(failure) == 0) {
        coffee_uart_uart_capture_settings(1, &disabled);
        assert(!"commit failure must reach caller");
    }
    assert(coffee_history_settings(&error) && !error);
    check_queue(2, 2, 0);
    for (unsigned i = 0; i < 16; ++i) record_both();
    check_queue(32, 32, 2);
    fail_commit = false;
    coffee_uart_uart_capture_settings(1, &disabled);
    assert(!dict_enabled && !saved_enabled);
    check_queue(0, 32, 2);
    record_both();
    check_queue(0, 32, 2);
    coffee_uart_uart_capture_settings(1, &enabled);
    record_both();
    check_queue(2, 32, 2);
    assert(telemetry_records == 40 && allocations == 1 && commits == 4);
    mp_obj_t invalid = 42;
    if (setjmp(failure) == 0) {
        coffee_uart_uart_capture_settings(1, &invalid);
        assert(!"non-boolean must be rejected");
    }
    coffee_control_event_t injection = {0};
    injection.injection = true; injection.rx_us = 1;
    injection.output_length = 3; injection.output[2] = 0x89;
    coffee_uart_record_control(&injection, 1, 202, COFFEE_CAPTURE_TX_STALLED);
    assert(telemetry_records == 41 && last_telemetry.record_type == 2);
    assert(last_telemetry.origin == COFFEE_ORIGIN_GENERATED && last_telemetry.rx_read_us == 0);
    assert(last_telemetry.length == 3 && last_telemetry.bytes[2] == 0x89);
    assert(last_telemetry.tx_fifo_enqueued == 1 && last_telemetry.flags == COFFEE_CAPTURE_TX_STALLED);
    assert(coffee_uart_capture_cutoff() == telemetry_records);
    check_queue(3, 32, 2);
}
