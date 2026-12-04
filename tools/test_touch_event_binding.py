"""Exercise the production machine/touch event MicroPython result bindings."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest
from tools.native_source import read_native_source


ROOT = Path(__file__).resolve().parents[1]
NATIVE = ROOT / "firmware" / "native_transport"
SOURCE = NATIVE / "coffee_uart.c"


def c_function(source, signature):
    start = source.index(signature)
    opening = source.index("{", start)
    depth = 0
    for position in range(opening, len(source)):
        if source[position] == "{":
            depth += 1
        elif source[position] == "}":
            depth -= 1
            if depth == 0:
                return source[start:position + 1]
    raise AssertionError("unterminated production binding: " + signature)


class TouchEventBindingTests(unittest.TestCase):
    def test_empty_touch_batch_carries_geometry_but_machine_batch_does_not(self):
        compiler = shutil.which("cc") or shutil.which("clang")
        self.assertIsNotNone(compiler, "a C compiler is required")
        source = read_native_source(SOURCE)
        machine_binding = c_function(
            source, "static mp_obj_t coffee_uart_machine_events(size_t n_args,")
        touch_binding = c_function(
            source, "static mp_obj_t coffee_uart_touch_events(size_t n_args,")
        witness = r'''
#include "transport_core.h"
#include "touch_event_ring.h"
#include <assert.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

typedef uintptr_t mp_obj_t;
typedef intptr_t mp_int_t;
typedef unsigned int qstr;
enum {
    MP_QSTR_newest_sequence = 1, MP_QSTR_lost, MP_QSTR_records,
    MP_QSTR_display_rotation, MP_QSTR_display_width, MP_QSTR_display_height,
    MP_QSTR_display_geometry_generation, MP_QSTR_sequence, MP_QSTR_at_us,
    MP_QSTR_x, MP_QSTR_y, MP_QSTR_distance_x, MP_QSTR_distance_y,
    MP_QSTR_touch_count, MP_QSTR_pressed, MP_QSTR_was_pressed,
    MP_QSTR_was_released, MP_QSTR_was_clicked, MP_QSTR_center_button
};
#define MP_ERROR_TEXT(text) (text)
#define mp_const_true ((mp_obj_t)UINTPTR_MAX)
#define mp_const_false ((mp_obj_t)(UINTPTR_MAX - 1U))
#define m_new(type, count) ((type *)calloc((count), sizeof(type)))
#define m_del(type, pointer, count) do { (void)(count); free(pointer); } while (0)

typedef struct { qstr keys[16]; mp_obj_t values[16]; size_t count; } FakeDict;
static FakeDict dictionaries[4];
static size_t dictionary_count;
static mp_obj_t last_item;
static int mp_type_RuntimeError;

static mp_obj_t mp_obj_new_dict(size_t initial) {
    (void)initial;
    assert(dictionary_count < 4);
    return (mp_obj_t)(uintptr_t)&dictionaries[dictionary_count++];
}
static mp_obj_t mp_obj_new_list(size_t initial, mp_obj_t *items) {
    (void)initial; (void)items; return (mp_obj_t)0x100;
}
static void mp_obj_list_append(mp_obj_t list, mp_obj_t item) {
    (void)list;
    last_item = item;
}
static mp_obj_t mp_obj_new_int(mp_int_t value) { return (mp_obj_t)value; }
static mp_obj_t mp_obj_new_int_from_uint(uint32_t value) {
    return (mp_obj_t)value;
}
static mp_obj_t mp_obj_new_int_from_ull(uint64_t value) {
    return (mp_obj_t)value;
}
static mp_obj_t mp_obj_new_bool(bool value) { return (mp_obj_t)value; }
static mp_int_t mp_obj_get_int(mp_obj_t value) { return (mp_int_t)value; }
static mp_int_t control_integer(mp_obj_t value, mp_int_t minimum,
                                mp_int_t maximum, const char *message) {
    (void)minimum; (void)maximum; (void)message;
    return (mp_int_t)value;
}
static void mp_raise_TypeError(const char *message) { (void)message; abort(); }
static void mp_raise_ValueError(const char *message) { (void)message; abort(); }
static void mp_raise_msg(const void *type, const char *message) {
    (void)type; (void)message; abort();
}
static void dict_store(mp_obj_t object, qstr key, mp_obj_t value) {
    FakeDict *dict = (FakeDict *)(uintptr_t)object;
    assert(dict->count < 16);
    dict->keys[dict->count] = key;
    dict->values[dict->count++] = value;
}
static mp_obj_t coffee_machine_event_source_object(
    const coffee_machine_event_t *event) {
    (void)event; return (mp_obj_t)0;
}
static bool coffee_data_plane_machine_events(
    uint32_t after_sequence, uint8_t limit,
    coffee_machine_event_batch_t *batch) {
    (void)after_sequence; (void)limit;
    memset(batch, 0, sizeof(*batch));
    batch->newest_sequence = 7;
    batch->lost = 2;
    return true;
}
static bool coffee_data_plane_touch_events(
    uint32_t after_sequence, uint8_t limit,
    coffee_touch_event_batch_t *batch) {
    (void)after_sequence; (void)limit;
    memset(batch, 0, sizeof(*batch));
    batch->newest_sequence = 7;
    batch->lost = 2;
    batch->display_rotation = 3;
    batch->display_width = 240;
    batch->display_height = 320;
    batch->display_geometry_generation = 9;
    if (after_sequence == 7) {
        batch->count = 1;
        batch->newest_sequence = 8;
        batch->events[0].sequence = 8;
        batch->events[0].x = -17;
        batch->events[0].y = 146;
        batch->events[0].center_button = true;
    }
    return true;
}
static bool has_value(const FakeDict *dict, qstr key, mp_obj_t *value) {
    for (size_t i = 0; i < dict->count; ++i) {
        if (dict->keys[i] == key) {
            if (value != NULL) *value = dict->values[i];
            return true;
        }
    }
    return false;
}

MACHINE_BINDING

TOUCH_BINDING

int main(void) {
    mp_obj_t args[2] = {(mp_obj_t)0, (mp_obj_t)1};
    mp_obj_t machine_object = coffee_uart_machine_events(2, args);
    FakeDict *machine = (FakeDict *)(uintptr_t)machine_object;
    assert(has_value(machine, MP_QSTR_newest_sequence, NULL));
    assert(has_value(machine, MP_QSTR_lost, NULL));
    assert(has_value(machine, MP_QSTR_records, NULL));
    assert(!has_value(machine, MP_QSTR_display_rotation, NULL));
    assert(!has_value(machine, MP_QSTR_display_width, NULL));
    assert(!has_value(machine, MP_QSTR_display_height, NULL));
    assert(!has_value(machine, MP_QSTR_display_geometry_generation, NULL));

    mp_obj_t touch_object = coffee_uart_touch_events(2, args);
    FakeDict *touch = (FakeDict *)(uintptr_t)touch_object;
    mp_obj_t value = 0;
    assert(has_value(touch, MP_QSTR_display_rotation, &value) && value == 3);
    assert(has_value(touch, MP_QSTR_display_width, &value) && value == 240);
    assert(has_value(touch, MP_QSTR_display_height, &value) && value == 320);
    assert(has_value(touch, MP_QSTR_display_geometry_generation, &value) &&
           value == 9);
    assert(has_value(touch, MP_QSTR_records, NULL));
    assert(dictionaries[1].count == 7);

    args[0] = 7;
    coffee_uart_touch_events(2, args);
    FakeDict *strip = (FakeDict *)(uintptr_t)last_item;
    assert(has_value(strip, MP_QSTR_x, &value) && (mp_int_t)value == -17);
    assert(has_value(strip, MP_QSTR_center_button, &value) && value == 1);
    return 0;
}
'''
        witness = witness.replace("MACHINE_BINDING", machine_binding).replace(
            "TOUCH_BINDING", touch_binding)
        with tempfile.TemporaryDirectory(prefix="coffee-touch-binding-") as directory:
            c_file = Path(directory) / "witness.c"
            binary = Path(directory) / "witness"
            c_file.write_text(witness, encoding="utf-8")
            built = subprocess.run([
                compiler, "-std=c99", "-Wall", "-Wextra", "-Werror",
                "-I", str(NATIVE), str(c_file), "-o", str(binary)],
                text=True, capture_output=True, check=False)
            self.assertEqual(built.returncode, 0, built.stdout + built.stderr)
            completed = subprocess.run([str(binary)], capture_output=True,
                                       check=False)
            self.assertEqual(completed.returncode, 0,
                             completed.stdout.decode(errors="replace") +
                             completed.stderr.decode(errors="replace"))


if __name__ == "__main__":
    unittest.main()
