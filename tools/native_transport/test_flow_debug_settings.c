#include "pump_flow_debug.h"
#include <assert.h>
#include <setjmp.h>
#include <stdio.h>
#include <string.h>

typedef int esp_err_t;
typedef int nvs_handle_t;
typedef uintptr_t mp_obj_t;
typedef int qstr;
#define ESP_OK 0
#define ESP_ERR_NVS_NOT_FOUND 1
#define ESP_ERR_INVALID_ARG 2
#define ESP_ERR_NO_MEM 3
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
static bool configured, stored, persisted, pending, fail_commit, fail_allocate;
static bool result_enabled, result_error;
static unsigned commits;
static char stored_namespace[NVS_NS_NAME_MAX_SIZE];
static jmp_buf failure;

static esp_err_t nvs_open(const char *name, int mode, nvs_handle_t *handle) {
    assert(name[0] && strlen(name) < NVS_NS_NAME_MAX_SIZE);
    if (stored_namespace[0]) assert(strcmp(name, stored_namespace) == 0);
    else strcpy(stored_namespace, name);
    *handle = mode;
    return mode == NVS_READONLY && !stored ? ESP_ERR_NVS_NOT_FOUND : ESP_OK;
}
static esp_err_t nvs_get_u8(nvs_handle_t handle, const char *key, uint8_t *value) {
    assert(handle == NVS_READONLY && strcmp(key, "enabled") == 0);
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
static void nvs_close(nvs_handle_t handle) { (void)handle; }
static const char *esp_err_to_name(int error) { (void)error; return "test error"; }
static bool coffee_data_plane_flow_debug_capture_configure(bool enabled) {
    if (enabled && fail_allocate) return false;
    configured = enabled;
    return true;
}
static bool coffee_data_plane_flow_debug_capture_status(
        coffee_pump_flow_debug_status_t *status) {
    memset(status, 0, sizeof(*status));
    status->enabled = configured;
    status->decision_capacity = COFFEE_PUMP_FLOW_DEBUG_DECISIONS_PER_SLOT;
    return true;
}
static void mp_raise_TypeError(const char *message) {
    (void)message; longjmp(failure, 1);
}
static void mp_raise_msg(const int *type, const char *message) {
    (void)type; (void)message; longjmp(failure, 1);
}
static void mp_raise_msg_varg(const int *type, const char *message, const char *error) {
    (void)type; (void)message; (void)error; longjmp(failure, 1);
}
static mp_obj_t mp_obj_new_dict(int count) { (void)count; return 4; }
static mp_obj_t mp_obj_new_str(const char *text, size_t size) {
    (void)text; (void)size; return 5;
}
static mp_obj_t mp_obj_new_int_from_uint(unsigned value) { return value + 10; }
static void dict_store(mp_obj_t result, qstr key, mp_obj_t value) {
    (void)result;
    if (key == MP_QSTR_enabled) result_enabled = value == mp_const_true;
    if (key == MP_QSTR_error) result_error = value != mp_const_none;
}

#include "flow_debug_settings_bridge.inc"

int main(void) {
    coffee_uart_flow_debug_capture_settings(0, NULL);
    assert(!configured && !result_enabled && !result_error && commits == 0);
    mp_obj_t enabled = mp_const_true, disabled = mp_const_false, invalid = 99;
    coffee_uart_flow_debug_capture_settings(1, &enabled);
    assert(configured && persisted && result_enabled && commits == 1);
    configured = false;
    flow_debug_capture_settings_loaded = false;
    coffee_uart_flow_debug_capture_settings(0, NULL);
    assert(configured && result_enabled && commits == 1);
    fail_commit = true;
    if (!setjmp(failure)) {
        coffee_uart_flow_debug_capture_settings(1, &disabled);
        assert(false);
    }
    assert(configured && persisted);
    fail_commit = false;
    coffee_uart_flow_debug_capture_settings(1, &disabled);
    assert(!configured && !persisted && !result_enabled);
    flow_debug_capture_settings_loaded = false;
    coffee_uart_flow_debug_capture_settings(0, NULL);
    assert(!configured && !result_enabled);
    fail_allocate = true;
    unsigned before = commits;
    if (!setjmp(failure)) {
        coffee_uart_flow_debug_capture_settings(1, &enabled);
        assert(false);
    }
    assert(!configured && !persisted && before == commits);
    if (!setjmp(failure)) {
        coffee_uart_flow_debug_capture_settings(1, &invalid);
        assert(false);
    }
    assert(before == commits);
    puts("flow capture settings persist and restore; failures preserve state");
}
