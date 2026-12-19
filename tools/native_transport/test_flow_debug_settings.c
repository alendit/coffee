#include "data_plane.h"
#include <stdlib.h>
#include <assert.h>
#include <setjmp.h>
#include <stdio.h>
#include <string.h>

typedef int esp_err_t;
typedef int nvs_handle_t;
typedef uintptr_t mp_obj_t;
typedef int qstr;
#define ESP_OK 0
#define ESP_ERR_NVS_NOT_FOUND 0x1102
#define ESP_ERR_INVALID_ARG 0x102
#define ESP_ERR_NO_MEM 0x101
#define NVS_READONLY 0
#define NVS_READWRITE 1
#define NVS_NS_NAME_MAX_SIZE 16
#define mp_const_true 1
#define mp_const_false 2
#define mp_const_none 3
#define MP_ERROR_TEXT(x) x
enum {
    MP_QSTR_enabled, MP_QSTR_active, MP_QSTR_active_shot_id,
    MP_QSTR_decision_capacity, MP_QSTR_command_capacity, MP_QSTR_dropped_shots,
    MP_QSTR_dropped_decisions, MP_QSTR_dropped_commands, MP_QSTR_storage_errors,
    MP_QSTR_storage_error, MP_QSTR_error,
};
static const int mp_type_OSError = 1, mp_type_RuntimeError = 2;
static bool stored, pending, fail_commit, fail_allocate, locked;
static uint8_t persisted;
static int read_error, reported_error;
static bool result_enabled, result_error;
static unsigned commits, reads, allocations, handles;
static jmp_buf failure;

static esp_err_t nvs_open(const char *name, int mode, nvs_handle_t *handle) {
    assert(!locked && !handles && !strcmp(name, "coffee_flow_dbg"));
    if (mode == NVS_READONLY) {
        ++reads;
        if (!stored) return ESP_ERR_NVS_NOT_FOUND;
    }
    ++handles;
    *handle = mode;
    return ESP_OK;
}
static esp_err_t nvs_get_u8(nvs_handle_t handle, const char *key, uint8_t *value) {
    assert(handle == NVS_READONLY && strcmp(key, "enabled") == 0);
    if (read_error) return read_error;
    *value = persisted;
    return ESP_OK;
}
static esp_err_t nvs_set_u8(nvs_handle_t handle, const char *key, uint8_t value) {
    assert(handle == NVS_READWRITE && strcmp(key, "enabled") == 0);
    pending = value != 0;
    return ESP_OK;
}
static esp_err_t nvs_commit(nvs_handle_t handle) {
    assert(handle == NVS_READWRITE);
    ++commits;
    if (fail_commit) return 99;
    stored = true;
    persisted = pending;
    return ESP_OK;
}
static void nvs_close(nvs_handle_t handle) {
    (void)handle;
    assert(!locked && handles == 1);
    --handles;
}
static const char *esp_err_to_name(int error) {
    reported_error = error;
    return "test error";
}
void coffee_slot_lock(bool enter) {
    assert(locked != enter && !handles);
    locked = enter;
}
void *coffee_capture_allocate(size_t bytes) {
    assert(!locked && !handles && bytes);
    ++allocations;
    return fail_allocate ? NULL : calloc(1, bytes);
}
void coffee_capture_free(void *pool) {
    assert(!locked && !handles);
    free(pool);
}
static void mp_raise_TypeError(const char *message) {
    assert(!locked && !handles && strstr(message, "boolean"));
    longjmp(failure, 1);
}
static void mp_raise_msg(const int *type, const char *message) {
    assert(!locked && !handles && type == &mp_type_OSError && strstr(message, "PSRAM"));
    longjmp(failure, 2);
}
static void mp_raise_msg_varg(const int *type, const char *message, const char *error) {
    assert(!locked && !handles && type == &mp_type_OSError);
    assert(strstr(message, "flow debug setting") && !strcmp(error, "test error"));
    longjmp(failure, 3);
}
static mp_obj_t mp_obj_new_dict(int count) { (void)count; return 4; }
static mp_obj_t mp_obj_new_str(const char *text, size_t size) {
    (void)text; (void)size; return 5;
}
static mp_obj_t mp_obj_new_int_from_uint(unsigned value) { return value + 10; }
static void dict_store(mp_obj_t result, qstr key, mp_obj_t value) {
    (void)result;
    if (key == MP_QSTR_enabled) result_enabled = value == mp_const_true;
    if (key == MP_QSTR_decision_capacity)
        assert(value == 10 + COFFEE_PUMP_FLOW_DEBUG_DECISIONS_PER_SLOT);
    if (key == MP_QSTR_error) result_error = value != mp_const_none;
}

#include "flow_debug_settings_bridge.inc"

static void expect_status(bool enabled, int error) {
    reported_error = 0;
    coffee_uart_flow_debug_capture_settings(0, NULL);
    assert(result_enabled == enabled && result_error == (error != 0));
    assert(reported_error == error && reads == 1 && !handles && !locked);
}

static void expect_failure(mp_obj_t value, int expected) {
    switch (setjmp(failure)) {
        case 0:
            coffee_uart_flow_debug_capture_settings(1, &value);
            assert(false);
            break;
        case 1: assert(expected == 1); break;
        case 2: assert(expected == 2); break;
        case 3: assert(expected == 3); break;
        default: assert(false);
    }
    assert(!handles && !locked);
}

int main(int argc, char **argv) {
    assert(argc == 2);
    const char *scenario = argv[1];
    stored = strcmp(scenario, "missing") != 0;
    const bool enabled = !strcmp(scenario, "enabled");
    fail_allocate = !strcmp(scenario, "out-of-memory");
    persisted = enabled || fail_allocate;
    int error = fail_allocate ? ESP_ERR_NO_MEM : ESP_OK;
    if (!strcmp(scenario, "no-key")) read_error = ESP_ERR_NVS_NOT_FOUND;
    if (!strcmp(scenario, "read-error")) error = read_error = 98;
    if (!strcmp(scenario, "corrupt")) {
        persisted = 2;
        error = ESP_ERR_INVALID_ARG;
    }
    assert(coffee_flow_restore() == error);
    expect_status(enabled, error);
    assert(coffee_flow_restore() == error && reads == 1 && commits == 0);
    assert(allocations == (unsigned)(enabled || fail_allocate));

    expect_failure(99, 1);
    if (!enabled) {
        fail_allocate = true;
        expect_failure(mp_const_true, 2);
        expect_status(false, error);
        fail_allocate = false;
    }
    assert(commits == 0);
    uint8_t original = persisted;
    mp_obj_t next = enabled ? mp_const_false : mp_const_true;
    fail_commit = true;
    expect_failure(next, 3);
    assert(reported_error == 99 && persisted == original && commits == 1);
    expect_status(enabled, 99);
    unsigned allocated = allocations;
    fail_commit = false;
    coffee_uart_flow_debug_capture_settings(1, &next);
    assert(result_enabled != enabled && persisted == !enabled && commits == 2);
    expect_status(!enabled, ESP_OK);
    assert(allocations == allocated);
}
