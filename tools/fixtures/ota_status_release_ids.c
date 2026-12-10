#include "data_plane.h"
#include <assert.h>
#include <stdlib.h>
#include <string.h>

typedef const char *mp_obj_t;
#define mp_const_none NULL
#define mp_raise_msg(type, message) abort()
#define mp_obj_new_dict(size) "dict"
#define mp_obj_new_int(value) "integer"
#define mp_obj_new_int_from_uint(value) "integer"
#define mp_obj_new_int_from_ull(value) "integer"
#define dict_store(obj, key, value) store(#key, value)
static coffee_ota_upload_status_t journal;
static bool saw_current, saw_previous;

bool coffee_data_plane_ota_status(const char *id, coffee_ota_upload_status_t *out) {
    *out = journal;
    return true;
}
static void coffee_uart_copy_ota_id(mp_obj_t id, char *out) { strcpy(out, id); }
static mp_obj_t mp_obj_new_str(const char *value, size_t size) {
    assert(strlen(value) == size);
    return value;
}
static const char *ota_upload_state_name(uint8_t state) { return "confirmed"; }
static void store(const char *key, mp_obj_t value) {
    if (strcmp(key, "MP_QSTR_release_id") == 0) {
        assert(value && strcmp(value, journal.release_id) == 0);
        saw_current = true;
    } else if (strcmp(key, "MP_QSTR_previous_release_id") == 0) {
        if (journal.previous_release_id[0])
            assert(value && strcmp(value, journal.previous_release_id) == 0);
        else
            assert(value == mp_const_none);
        saw_previous = true;
    }
}
#include "ota_status.inc"

int main(void) {
    memset(journal.release_id, 'a', 64);
    memset(journal.previous_release_id, 'b', 64);
    coffee_uart_ota_status(mp_const_none);
    assert(saw_current && saw_previous);
    journal.previous_release_id[0] = '\0';
    saw_previous = false;
    coffee_uart_ota_status(mp_const_none);
    assert(saw_previous);
}
