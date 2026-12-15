"""Run pinned NimBLE ATT requests and GATT MTU exchange with server off/on."""

import json
import os
from pathlib import Path
import shlex
import shutil
import subprocess
import sys
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
PINNED_IDF = Path(os.environ.get(
    "COFFEE_DIAG_IDF_PATH",
    "/private/tmp/coffee-bookoo-native-build-20261021/esp-idf"))
PINNED_BUILD = Path(os.environ.get(
    "COFFEE_DIAG_BUILD_PATH",
    "/private/tmp/coffee-cores3-build/build-coffee-atomic"))
ATT_DISPATCH = (
    PINNED_IDF / "components/bt/host/nimble/nimble/nimble/host/src/ble_att.c")
ATT_SERVER = (
    PINNED_IDF / "components/bt/host/nimble/nimble/nimble/host/src/ble_att_svr.c")
ATT_CLIENT = (
    PINNED_IDF / "components/bt/host/nimble/nimble/nimble/host/src/ble_att_clt.c")
ATT_GATTC = (
    PINNED_IDF / "components/bt/host/nimble/nimble/nimble/host/src/ble_gattc.c")
ATT_CMD = (
    PINNED_IDF / "components/bt/host/nimble/nimble/nimble/host/src/ble_att_cmd.c")
COMPILE_DB = PINNED_BUILD / "compile_commands.json"
FIXTURE = ROOT / "tools/test_nimble_att_server_host.c"


def _host_compile_flags(compiler_command, config_dir):
    tokens = shlex.split(compiler_command)
    flags = []
    index = 1
    while index < len(tokens):
        token = tokens[index]
        if token in ("-c", "-o", "-MF", "-MT", "-MQ"):
            index += 2 if token != "-c" else 1
            continue
        if token.startswith("-DCOFFEE_BLE_ATT_RX_DIAG="):
            index += 1
            continue
        if token.startswith("-I") and "npl/freertos/include" in token:
            index += 1
            continue
        if token.startswith("-I") and "components/newlib/platform_include" in token:
            index += 1
            continue
        if token.startswith("-I") and token.endswith("/build-coffee-atomic/config"):
            index += 1
            continue
        if token.startswith(("-I", "-D", "-U")) or token.startswith("-std="):
            flags.append(token)
        index += 1

    flags.insert(0, f"-I{config_dir}")
    flags.append(
        "-I" + str(PINNED_IDF /
                    "components/bt/host/nimble/nimble/porting/npl/linux/include"))
    flags.append(
        "-I" + str(PINNED_IDF /
                    "components/bt/host/nimble/nimble/nimble/host/src"))
    if sys.platform == "darwin":
        # Supply a timer ID for the NimBLE port on macOS.
        flags.extend(("-D_DARWIN_C_SOURCE", "-Dtimer_t=uint64_t"))
    # IDF 5.5.5 added device log calls to ATT error paths. This host
    # executable links the protocol handlers without the ESP log runtime.
    flags.extend(("-include", "stdint.h", "-include", "esp_err.h",
                  "-DLOG_LOCAL_LEVEL=0",
                  "-DMYNEWT_VAL_BLE_STATIC_TO_DYNAMIC=0",
                  "-DMYNEWT_VAL_BLE_ATT_SVR_MAX_PREP_ENTRIES=0",
                  "-DMYNEWT_VAL_MP_RUNTIME_ALLOC=0",
                  "-ffunction-sections", "-fdata-sections"))
    return flags


class NimbleAttServerHostTests(unittest.TestCase):
    def test_peer_mtu_and_primary_service_requests_with_server_off_and_on(self):
        compiler = shutil.which("cc")
        sdkconfig = PINNED_BUILD / "config/sdkconfig.h"
        if compiler is None or not all(path.is_file() for path in (
                ATT_DISPATCH, ATT_SERVER, ATT_CLIENT, ATT_GATTC, ATT_CMD,
                COMPILE_DB, sdkconfig,
                FIXTURE)):
            self.skipTest("pinned NimBLE host sources/build metadata are unavailable")

        commands = json.loads(COMPILE_DB.read_text())
        def compile_command_for(filename):
            return next(entry["command"] for entry in commands
                if Path(entry["file"]).name == filename and
                ("/host/src/" in entry["file"] or
                 "/coffee_nimble_att_rx_diag/" in entry["file"]))

        dispatch_command = compile_command_for("ble_att.c")
        server_command = compile_command_for("ble_att_svr.c")
        client_command = compile_command_for("ble_att_clt.c")
        gattc_command = compile_command_for("ble_gattc.c")
        command_command = compile_command_for("ble_att_cmd.c")

        with tempfile.TemporaryDirectory(prefix="coffee-att-server-host-") as tmp:
            tmp_path = Path(tmp)
            results = {}
            for enabled in (False, True):
                variant = "on" if enabled else "off"
                config_dir = tmp_path / variant / "config"
                config_dir.mkdir(parents=True)
                config_text = sdkconfig.read_text()
                role = "1" if enabled else "0"
                gatts = "1" if enabled else "0"
                config_text += (
                    "\n#undef CONFIG_BT_NIMBLE_ROLE_PERIPHERAL\n"
                    f"#define CONFIG_BT_NIMBLE_ROLE_PERIPHERAL {role}\n"
                    "#undef CONFIG_BT_NIMBLE_GATT_SERVER\n"
                    f"#define CONFIG_BT_NIMBLE_GATT_SERVER {gatts}\n")
                (config_dir / "sdkconfig.h").write_text(config_text)
                if sys.platform == "linux":
                    # Select ESP-IDF's libbsd queue shim for this host test.
                    queue_header = config_dir / "sys/queue.h"
                    queue_header.parent.mkdir()
                    shutil.copyfile(PINNED_IDF / "components/linux/include/sys/queue.h",
                                    queue_header)

                flags = _host_compile_flags(dispatch_command, config_dir)
                self.assertNotIn("COFFEE_BLE_ATT_RX_DIAG", " ".join(flags))
                definitions = [
                    f"-DTEST_NIMBLE_GATTS={gatts}",
                    f'-DNIMBLE_ATT_DISPATCH_SOURCE="{ATT_DISPATCH}"',
                ]
                driver_object = tmp_path / f"driver-{variant}.o"
                executable = tmp_path / f"att-server-{variant}"
                compiled = subprocess.run(
                    [compiler, *flags, *definitions, "-c", str(FIXTURE),
                     "-o", str(driver_object)],
                    text=True, capture_output=True, check=False)
                self.assertEqual(compiled.returncode, 0,
                                 compiled.stdout + compiled.stderr)

                objects = [str(driver_object)]
                if enabled:
                    server_object = tmp_path / "ble_att_svr-on.o"
                    compiled = subprocess.run(
                        [compiler, *_host_compile_flags(server_command, config_dir),
                         "-c", str(ATT_SERVER), "-o", str(server_object)],
                        text=True, capture_output=True, check=False)
                    self.assertEqual(compiled.returncode, 0,
                                     compiled.stdout + compiled.stderr)
                    objects.append(str(server_object))
                    client_object = tmp_path / "ble_att_clt-on.o"
                    compiled = subprocess.run(
                        [compiler, *_host_compile_flags(client_command, config_dir),
                         "-c", str(ATT_CLIENT), "-o", str(client_object)],
                        text=True, capture_output=True, check=False)
                    self.assertEqual(compiled.returncode, 0,
                                     compiled.stdout + compiled.stderr)
                    objects.append(str(client_object))
                    gattc_object = tmp_path / "ble_gattc-on.o"
                    compiled = subprocess.run(
                        [compiler, *_host_compile_flags(gattc_command, config_dir),
                         "-include", str(ROOT / "firmware/native_transport/nimble_gatt_log.h"),
                         "-c", str(ATT_GATTC), "-o", str(gattc_object)],
                        text=True, capture_output=True, check=False)
                    self.assertEqual(compiled.returncode, 0,
                                     compiled.stdout + compiled.stderr)
                    objects.append(str(gattc_object))
                    command_object = tmp_path / "ble_att_cmd-on.o"
                    compiled = subprocess.run(
                        [compiler, *_host_compile_flags(command_command, config_dir),
                         "-Dble_att_tx=ble_att_tx_unused",
                         "-Dble_att_tx_with_conn=ble_att_tx_with_conn_unused",
                         "-c", str(ATT_CMD), "-o", str(command_object)],
                        text=True, capture_output=True, check=False)
                    self.assertEqual(compiled.returncode, 0,
                                     compiled.stdout + compiled.stderr)
                    objects.append(str(command_object))

                linked = subprocess.run(
                    [compiler, "-Wl,-dead_strip" if sys.platform == "darwin"
                     else "-Wl,--gc-sections", *objects,
                     "-o", str(executable)],
                    text=True, capture_output=True, check=False)
                self.assertEqual(linked.returncode, 0,
                                 linked.stdout + linked.stderr)
                ran = subprocess.run([str(executable)], text=True,
                                     capture_output=True, check=False)
                self.assertEqual(ran.returncode, 0,
                                 ran.stdout + ran.stderr)
                results[variant] = ran.stdout.strip()

        self.assertEqual(results["off"],
                         "GATTS=off MTU/group requests return 8 with no TX")
        self.assertEqual(results["on"],
                         "GATTS=on peer MTU 030001 negotiated 247; client "
                         "exchange returns EALREADY without callback; "
                         "group error "
                         "011001000a passed")


if __name__ == "__main__":
    unittest.main()
