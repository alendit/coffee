"""Focused witnesses for fixed-key MicroPython dictionary marshalling."""
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import unittest
from tools.native_source import read_native_source


ROOT = Path(__file__).resolve().parents[1]
SOURCE = ROOT / "firmware/native_transport/coffee_uart.c"


def fixed_key_sites(source):
    pattern = re.compile(
        r"\bdict_store\s*\(\s*[A-Za-z_]\w*\s*,\s*MP_QSTR_"
        r"([A-Za-z_]\w*)\s*,"
        r"|\bSTORE_(?:INT|CAPTURE_FAILURE_INT|SHOT_FAILURE_INT)"
        r"\s*\(\s*([A-Za-z_]\w*)\s*,[^)]*\)")
    sites = []
    for match in pattern.finditer(source):
        line_start = source.rfind("\n", 0, match.start()) + 1
        if source[line_start:match.start()].lstrip().startswith("#define"):
            continue
        if match.group(1) is not None:
            sites.append(("direct", match.group(1), None))
        else:
            sites.append(("macro", match.group(2),
                          "field_%d" % len(sites)))
    return sites


def c_function(source, signature):
    search_from = 0
    while True:
        start = source.index(signature, search_from)
        opening = source.index("{", start)
        semicolon = source.find(";", start)
        if semicolon < 0 or opening < semicolon:
            break
        search_from = start + len(signature)
    depth = 0
    for offset in range(opening, len(source)):
        if source[offset] == "{":
            depth += 1
        elif source[offset] == "}":
            depth -= 1
            if depth == 0:
                return source[start:offset + 1]
    raise AssertionError("unterminated C helper: %s" % signature)


class NativeQstrMarshallingTests(unittest.TestCase):
    def test_compiled_helpers_preserve_key_and_value_semantics(self):
        compiler = shutil.which("cc") or shutil.which("clang")
        self.assertIsNotNone(compiler, "a C compiler is required")
        source = read_native_source(SOURCE)
        sites = fixed_key_sites(source)
        self.assertTrue(sites, "the production fixed-key path must reach the witness")
        keys = [site[1] for site in sites]
        fake_dict_capacity = len(keys) + 1
        unique_keys = sorted(set(keys))
        qstr_ids = {name: index + 1 for index, name in enumerate(unique_keys)}
        defines = "\n".join(
            "#define MP_QSTR_%s %d" % (name, qstr_ids[name])
            for name in unique_keys)
        qstr_cases = "\n".join(
            'case %d: return "%s";' % (qstr_ids[name], name)
            for name in unique_keys)
        members = sorted({site[2] for site in sites if site[0] == "macro"})
        status_fields = " ".join("uint64_t %s;" % name for name in members)
        macro_definition = next(
            line for line in source.splitlines()
            if line.startswith("#define STORE_INT("))
        stores = []
        for index, (kind, name, member) in enumerate(sites):
            value = index + 100
            if kind == "direct":
                stores.append("    dict_store(result, MP_QSTR_%s, %d);" %
                              (name, value))
            else:
                stores.append("    status.%s = %d; STORE_INT(%s, %s);" %
                              (member, value, name, member))
        stores = "\n".join(stores)
        checks = "\n".join(
            "    if (fixed.keys[%d] != MP_OBJ_NEW_QSTR(MP_QSTR_%s) || "
            "fixed.values[%d] != %d || strcmp(qstr_text((qstr)"
            "(fixed.keys[%d] >> 3)), \"%s\") != 0) return %d;" %
            (index, name, index, index + 100, index, name, index + 1)
            for index, name in enumerate(keys))
        harness = r'''
#include <stdint.h>
#include <stddef.h>
#include <string.h>
typedef uintptr_t mp_obj_t;
typedef unsigned int qstr;
typedef struct { mp_obj_t keys[FAKE_DICT_CAPACITY]; mp_obj_t values[FAKE_DICT_CAPACITY]; size_t count; } fake_dict_t;
typedef struct { STATUS_FIELDS } status_t;
#define MP_OBJ_NEW_QSTR(value) ((((mp_obj_t)(value)) << 3) | 2U)
static const char *qstr_text(qstr value) {
    switch (value) { QSTR_CASES default: return NULL; }
}
static mp_obj_t mp_obj_new_int_from_ull(uint64_t value) { return (mp_obj_t)value; }
static char dynamic_text[64];
static size_t dynamic_string_allocations;
static mp_obj_t mp_obj_new_str(const char *text, size_t length) {
    dynamic_string_allocations++;
    if (length >= sizeof(dynamic_text)) return 0;
    memcpy(dynamic_text, text, length);
    dynamic_text[length] = '\0';
    return (mp_obj_t)0x2000;
}
static void mp_obj_dict_store(mp_obj_t object, mp_obj_t key, mp_obj_t value) {
    fake_dict_t *dict = (fake_dict_t *)object;
    if (dict->count >= FAKE_DICT_CAPACITY) return;
    dict->keys[dict->count] = key;
    dict->values[dict->count] = value;
    dict->count++;
}
QSTR_DEFINES
QSTR_HELPERS
STORE_INT_DEFINITION
int main(void) {
    fake_dict_t fixed = {0};
    mp_obj_t result = (mp_obj_t)&fixed;
    status_t status = {0};
    STORES
    if (dynamic_string_allocations != 0) return 249;
    if (fixed.count != FIXED_COUNT) return 250;
    CHECKS
    for (size_t i = 0; i < fixed.count; i++) {
        qstr key = (qstr)(fixed.keys[i] >> 3);
        if (qstr_text(key) == NULL) return 251;
    }
    fake_dict_t dynamic = {0};
    dict_store_dynamic_key((mp_obj_t)&dynamic, "signal_from_descriptor", 77);
    if (dynamic.count != 1 || dynamic.keys[0] != (mp_obj_t)0x2000 ||
        dynamic.values[0] != 77 ||
        dynamic_string_allocations != 1 ||
        strcmp(dynamic_text, "signal_from_descriptor") != 0) return 252;
    return 0;
}
'''
        helper_text = c_function(
            source, "static void dict_store(mp_obj_t dict, qstr key, mp_obj_t value)")
        dynamic_helper = c_function(
            source, "static void dict_store_dynamic_key(mp_obj_t dict, "
                    "const char *key, mp_obj_t value)")
        harness = (harness.replace("QSTR_CASES", qstr_cases)
                   .replace("QSTR_DEFINES", defines)
                   .replace("QSTR_HELPERS", helper_text + "\n" + dynamic_helper)
                   .replace("STORE_INT_DEFINITION", macro_definition)
                   .replace("STATUS_FIELDS", status_fields)
                   .replace("STORES", stores)
                   .replace("CHECKS", checks)
                   .replace("FAKE_DICT_CAPACITY", str(fake_dict_capacity))
                   .replace("FIXED_COUNT", str(len(keys)))
                   .replace("#include <string.h>", "#include <string.h>"))
        # Insert expected qstr names in the switch using the generated case list.
        with tempfile.TemporaryDirectory(prefix="coffee-qstr-marshalling-") as directory:
            c_file = Path(directory) / "witness.c"
            binary = Path(directory) / "witness"
            c_file.write_text(harness)
            built = subprocess.run(
                [compiler, "-std=c99", "-Wall", "-Wextra", "-Werror",
                 str(c_file), "-o", str(binary)],
                text=True, capture_output=True, check=False)
            self.assertEqual(built.returncode, 0, built.stdout + built.stderr)
            completed = subprocess.run([str(binary)], capture_output=True,
                                       check=False)
            self.assertEqual(completed.returncode, 0,
                             completed.stdout.decode(errors="replace") +
                             completed.stderr.decode(errors="replace"))


if __name__ == "__main__":
    unittest.main()
