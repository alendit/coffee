"""Boot against the release's actual LittleFS image, without a Python VM."""

import hashlib
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

from tools.rust_host import rust_link_args
from tools.native_source import extract_function, read_native_source


ROOT = Path(__file__).resolve().parents[1]
NATIVE = ROOT / "firmware/native_transport"


def session_object(path, *, replay=False):
    source = read_native_source("coffee_uart.c")
    # Compile the actual owner state and transitions with a synchronous
    # scheduler. The same control core frames bytes on both sides of reset.
    command = source.index("} coffee_generated_command_t;")
    types = source[source.rindex("typedef struct {", 0, command):
                   source.index("static coffee_uart_state_t coffee_uart =")]
    functions = (
        "static bool control_session_matches_locked(const char *session_id) {",
        "static void control_sync_owned_mask_locked(void) {",
        "static void control_sync_owned_mask(void) {",
        "static void control_revoke_all(",
        "static void start_stop_input_run(",
        "static void coffee_uart_soft_reset_revoke_stop_input(",
        "static bool generated_command_running(",
        "static bool generated_commands_settled_locked(",
        "static bool control_commands_settled(uint8_t mask) {",
        "static bool coffee_uart_startup_prime_generated_command_allowed(",
        "void coffee_uart_startup_prime_preempt(void) {",
    )
    if replay:
        functions += (
            "static void control_claim_pending_sync_mask_locked(void) {",
            "static bool control_claim_pending_begin(",
            "static bool control_claim_pending_end(",
            "void *coffee_signal_take(",
            "void coffee_signal_give(",
            "bool coffee_signal_begin(",
            "bool coffee_signal_settle(",
            "bool coffee_signal_end(",
        )
    control = (NATIVE / "coffee_uart_control_native.inc.h").read_text()
    types += control[control.index("typedef enum {"):control.index("/* Called with control_lock held.")]
    functions += ("static coffee_uart_control_native_error_t coffee_uart_control_open_native(",
                  "static bool coffee_uart_retry(")
    (path / "state.h").write_text(types)
    (path / "owner.h").write_text("\n".join(
            extract_function(source, signature) for signature in functions))
    output = path / "session.o"
    subprocess.run([
        "cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-I", path, "-I", NATIVE,
        *(["-DCOFFEE_SHOT_REPLAY", "-fsanitize=address", "-g"] if replay else []),
        "-c", ROOT / "tools/native_transport/test_machine_session.c",
        "-o", output], check=True)
    return output


def replay_objects(path):
    yield session_object(path, replay=True)
    for source in (NATIVE / "brew_runtime.c", NATIVE / "ota_journal.c",
                   ROOT / "tools/native_transport/machine_host.c"):
        obj = path / source.with_suffix(".o").name
        subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror",
                        "-fsanitize=address", "-fno-omit-frame-pointer", "-g",
                        "-I", ROOT / "tools/native_transport", "-I", NATIVE,
                        "-DCOFFEE_SHOT_REPLAY", "-DCOFFEE_BREW_RUNTIME_HOST_TEST", "-DCOFFEE_JOURNAL_MAP",
                        "-c", source, "-o", obj], check=True)
        yield obj


class MachineBootTests(unittest.TestCase):
    def test_vm_restart_during_frame(self):
        with tempfile.TemporaryDirectory() as work:
            path = Path(work)
            executable = path / "session"
            subprocess.run(["cc", session_object(path), *rust_link_args(feature="history-host,pump-host", discard_unused=True),
                            "-o", executable], check=True)
            subprocess.run([executable], check=True, timeout=5)

    @unittest.skipUnless(os.getenv("COFFEE_DIAG_BUILD_PATH"), "requires a firmware build")
    def test_native_profile_from_release_flash(self):
        image = (Path(os.environ["COFFEE_DIAG_BUILD_PATH"]) / "fs-user.bin").read_bytes()
        profile = (ROOT / "firmware/hardware.json").read_bytes()
        self.assertIn(profile, image)
        mpy = Path(os.environ["MICROPYTHON_SOURCE"])
        components = Path(os.environ["COFFEE_IDF_SOURCE"]) / "components"
        tls = components / "mbedtls/mbedtls"
        with tempfile.TemporaryDirectory() as work:
            root = Path(work)
            (root / "esp_partition.h").write_text(r'''
#include <stddef.h>
typedef struct { size_t size; } esp_partition_t;
#define ESP_PARTITION_TYPE_DATA 1
#define ESP_PARTITION_SUBTYPE_ANY 0xff
#define ESP_OK 0
const esp_partition_t *esp_partition_find_first(int, int, const char *);
int esp_partition_read(const esp_partition_t *, size_t, void *, size_t);
''')
            (root / "main.c").write_text(r'''
#include "esp_partition.h"
#include "machine_profile.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
static esp_partition_t vfs;
static unsigned char flash[0x4e000];
const esp_partition_t *esp_partition_find_first(int type, int subtype, const char *name) {
    assert(type == ESP_PARTITION_TYPE_DATA && !strcmp(name, "vfs"));
    return vfs.size ? &vfs : NULL;
}
int esp_partition_read(const esp_partition_t *p, size_t off, void *out, size_t size) {
    if (off + size > p->size) return -1;
    memcpy(out, flash + off, size);
    return ESP_OK;
}
int main(void) {
    vfs.size = fread(flash, 1, sizeof(flash), stdin);
    coffee_uart_config_t ports[2];
    char revision[65];
    if (!coffee_machine_profile_load(ports, revision)) return 1;
    printf("%s %d %d %d %d %d %d %d %d", revision,
        ports[0].rx, ports[0].tx, ports[1].rx, ports[1].tx,
        ports[0].invert_rx, ports[1].invert_tx, ports[0].baudrate, ports[1].parity);
}
''')
            binary = root / "boot"
            subprocess.run([
                "cc", "-std=c11", "-I", root, "-I", NATIVE, "-I", mpy,
                "-I", tls / "include", "-DLFS2_NO_MALLOC",
                "-DLFS2_NO_DEBUG", "-DLFS2_NO_WARN", "-DLFS2_NO_ERROR",
                root / "main.c", NATIVE / "machine_profile.c", *rust_link_args(),
                mpy / "lib/littlefs/lfs2.c", mpy / "lib/littlefs/lfs2_util.c",
                tls / "library/sha256.c", tls / "library/platform_util.c",
                "-o", binary], check=True)

            def boot(data, accepted):
                result = subprocess.run([binary], input=data, capture_output=True, timeout=5)
                self.assertEqual(result.returncode, 0 if accepted else 1, result.stderr)
                return result.stdout.decode()

            self.assertEqual(boot(image, True),
                             hashlib.sha256(profile).hexdigest() + " 8 17 10 9 1 1 9600 -1")
            boot(b"", False)
            boot(bytes(len(image)), False)
            # Change only the file's data block, retaining the release metadata.
            for old, new in ((b'"machine_io_enabled": true', b'"machine_io_enabled":false'),
                             (b'"rx": 8', b'"rx": 5'), (b'"tx": 9', b'"tx": 8'),
                             (b'"id": 1', b'"id": 0'), (b'"sda": 2', b'"sda": 9'),
                             (b'"baudrate": 9600', b'"baudrate": 0000'),
                             (b'"baudrate": 9600', b'"baudrate": 96e2'),
                             (b'"rx": 8', b'"rx":08'),
                             (b'"mode": "bench"', b'"mode": "other"')):
                with self.subTest(field=old):
                    self.assertIn(old, profile)
                    self.assertEqual(len(old), len(new))
                    boot(image.replace(profile, profile.replace(old, new)), False)
