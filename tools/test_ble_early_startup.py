"""Production-linked witnesses for scale initialization during board boot."""

from pathlib import Path
import sys
import tempfile
import types
import unittest
from unittest.mock import patch


ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "firmware"))
sys.path.insert(0, str(ROOT))
import boot_diagnostics
from tools import build_release_bundle
from scale_service import ScaleSelectionStorage, ScaleService


DEVICE = {"address": "A1:B2:C3:D4:E5:F6", "address_type": 1}


class MemoryNVS:
    def __init__(self):
        self.values = {}

    def get_i32(self, key):
        if key not in self.values:
            raise OSError("missing integer")
        return self.values[key]

    def get_blob(self, key, buffer):
        value = self.values.get(key)
        if not isinstance(value, bytes):
            raise OSError("missing blob")
        buffer[:len(value)] = value
        return len(value)

    def set_blob(self, key, value):
        self.values[key] = bytes(value)

    def set_i32(self, key, value):
        self.values[key] = value

    def commit(self):
        pass


class FakeBle:
    def __init__(self, events, start_error=None, startup_deadline_ms=15000,
                 startup_elapsed_ms=0, status_states=None):
        self.events = events
        self.start_error = start_error
        self.startup_deadline_ms = startup_deadline_ms
        self.startup_elapsed_ms = startup_elapsed_ms
        self.status_states = list(status_states or ())
        self.configured = None
        self.configure_calls = []
        self.start_calls = 0
        self.status_calls = 0
        self.started = False
        self.current = {"state": "scanning", "stage": "scan",
                        "connected": False, "tare": {"state": "none"}}

    def configure(self, address, address_type):
        selection = {"address": address, "address_type": address_type}
        if self.started and self.configured != selection:
            raise RuntimeError("BLE owner already started with another selection")
        self.configured = selection
        self.configure_calls.append(dict(selection))
        self.events.append(("ble.configure", address, address_type))

    def start(self):
        self.start_calls += 1
        self.events.append(("ble.start", self.configured))
        if self.start_error is not None:
            raise self.start_error
        self.started = True
        return {"state": "host_sync", "stage": "host_sync",
                "startup_deadline_ms": self.startup_deadline_ms,
                "startup_elapsed_ms": self.startup_elapsed_ms}

    def status(self):
        self.status_calls += 1
        self.events.append(("ble.status", self.status_calls))
        if self.status_states:
            return dict(self.status_states.pop(0))
        return dict(self.current)


class FakeClock:
    def __init__(self, events):
        self.now_ms = 0
        self.events = events

    def ticks_ms(self):
        return self.now_ms

    def ticks_diff(self, later, earlier):
        return later - earlier

    def sleep_ms(self, milliseconds):
        self.events.append(("sleep", milliseconds))
        self.now_ms += milliseconds


class FakeWlan:
    def __init__(self, name, events):
        self.name = name
        self.events = events
        self.active_calls = []
        self.connections = []

    def active(self, value=None):
        if value is not None:
            self.events.append((self.name + ".active", value))
            self.active_calls.append(value)
        return bool(self.active_calls and self.active_calls[-1])

    def config(self, **values):
        self.events.append((self.name + ".config", dict(values)))

    def isconnected(self):
        return False

    def connect(self, *args, **kwargs):
        self.connections.append((args, kwargs))


def run_production_boot(nvs, ble, use_production_logger=False):
    source_path = ROOT / "firmware" / "boot.py"
    source = source_path.read_text(encoding="utf-8")
    events = ble.events
    clock = FakeClock(events)
    ap = FakeWlan("ap", events)
    sta = FakeWlan("sta", events)

    network = types.ModuleType("network")
    network.AP_IF = 1
    network.STA_IF = 0
    network.WLAN = lambda interface: ap if interface == 1 else sta
    machine = types.ModuleType("machine")
    machine.reset_cause = lambda: 1
    m5 = types.ModuleType("M5")
    m5.begin = lambda: events.append(("m5.begin", None))
    diagnostics = boot_diagnostics if use_production_logger else \
        types.ModuleType("boot_diagnostics")
    logs = []

    if not use_production_logger:
        def append(event, **fields):
            events.append(("boot_log", event))
            logs.append((event, fields))

        diagnostics.append = append
        diagnostics.reset_cause_name = lambda _cause, _machine: "soft"
    class FakeSecrets(types.ModuleType):
        def __getattribute__(self, name):
            if name in ("SSID", "WIFI_PASSWORD"):
                events.append(("coffee_secrets.read", name))
            return types.ModuleType.__getattribute__(self, name)

    secrets = FakeSecrets("coffee_secrets")
    secrets.SSID = "CoffeeNet"
    secrets.WIFI_PASSWORD = "unused-test-password"
    esp32 = types.ModuleType("esp32")
    esp32.NVS = lambda namespace: nvs if namespace == "coffee" else None
    coffee_ble = types.ModuleType("coffee_ble")
    coffee_ble.configure = ble.configure
    coffee_ble.start = ble.start
    coffee_ble.status = ble.status
    time_module = types.ModuleType("time")
    time_module.ticks_ms = clock.ticks_ms
    time_module.ticks_diff = clock.ticks_diff
    time_module.sleep_ms = clock.sleep_ms
    modules = {
        "M5": m5,
        "boot_diagnostics": diagnostics,
        "coffee_ble": coffee_ble,
        "coffee_secrets": secrets,
        "esp32": esp32,
        "machine": machine,
        "network": network,
        "time": time_module,
    }
    with patch.dict(sys.modules, modules):
        namespace = {"__name__": "boot"}
        exec(compile(source, str(source_path), "exec"), namespace)
    return events, logs, ap, sta


class EarlyScaleStartupTests(unittest.TestCase):
    def test_release_sources_include_the_updated_board_boot_module(self):
        payload = build_release_bundle.release_sources(
            ROOT, minified_app=b"fixture-app",
            minified_analysis_worker=b"fixture-worker")
        for name in ("boot.py", "main.py"):
            source = (ROOT / "firmware" / name).read_bytes()
            self.assertIn(name, build_release_bundle.BOARD_FILES)
            self.assertEqual(payload["controller/" + name],
                             build_release_bundle.compact_python_indentation(source))

    def test_boot_configures_exact_saved_peer_and_later_service_reuses_owner(self):
        nvs = MemoryNVS()
        ScaleSelectionStorage(lambda: nvs).save_record(DEVICE)
        events = []
        ble = FakeBle(events)

        events, logs, ap, sta = run_production_boot(nvs, ble)

        self.assertEqual(ble.configure_calls, [DEVICE])
        self.assertEqual(ble.start_calls, 1)
        self.assertEqual(ble.status_calls, 1)
        self.assertLess(events.index(("m5.begin", None)),
                        events.index(("sta.active", True)))
        self.assertLess(events.index(("sta.active", True)),
                        events.index(("ble.configure", DEVICE["address"], 1)))
        self.assertLess(events.index(("ble.configure", DEVICE["address"], 1)),
                        events.index(("ble.start", DEVICE)))
        self.assertLess(events.index(("ble.start", DEVICE)),
                        events.index(("coffee_secrets.read", "SSID")))
        self.assertEqual(ap.active_calls, [False])
        self.assertEqual(sta.active_calls, [True])
        self.assertEqual(sta.connections, [])
        self.assertIn(("boot.py:complete", {
            "active": True, "connected": False,
        }), logs)

        service = ScaleService(ble, ScaleSelectionStorage(lambda: nvs),
                               runtime_id="runtime-test")
        self.assertEqual(ble.configure_calls, [DEVICE, DEVICE])
        self.assertEqual(ble.start_calls, 1)
        self.assertEqual(service.status()["remembered_device"], DEVICE)

    def test_successful_start_is_written_with_production_logger_signature(self):
        nvs = MemoryNVS()
        ScaleSelectionStorage(lambda: nvs).save_record(DEVICE)
        events = []
        ble = FakeBle(events)
        previous_paths = (boot_diagnostics.LOG_PATH,
                          boot_diagnostics.PREVIOUS_LOG_PATH)
        with tempfile.TemporaryDirectory() as directory:
            log_path = str(Path(directory) / "boot.log")
            previous_path = str(Path(directory) / "boot.previous.log")
            boot_diagnostics.LOG_PATH = log_path
            boot_diagnostics.PREVIOUS_LOG_PATH = previous_path
            try:
                run_production_boot(nvs, ble, use_production_logger=True)
                contents = boot_diagnostics.tail(log_path).decode("utf-8")
            finally:
                boot_diagnostics.LOG_PATH, boot_diagnostics.PREVIOUS_LOG_PATH = \
                    previous_paths

        self.assertIn("stage=boot.py:scale-start", contents)
        self.assertIn("selection=valid", contents)
        self.assertIn("state=scanning", contents)
        self.assertIn("phase=scan", contents)
        self.assertNotIn("stage=boot.py:scale-start-failed", contents)

    def test_missing_selection_starts_native_scan_without_choosing_a_peer(self):
        nvs = MemoryNVS()
        events = []
        ble = FakeBle(events)

        events, logs, _ap, sta = run_production_boot(nvs, ble)

        self.assertEqual(ble.configure_calls, [])
        self.assertIsNone(ble.configured)
        self.assertEqual(ble.start_calls, 1)
        self.assertEqual(ble.status_calls, 1)
        self.assertFalse(ble.current["connected"])
        self.assertEqual(sta.connections, [])
        self.assertIn(("boot.py:scale-start", {
            "selection": "absent", "state": "scanning", "phase": "scan",
        }), logs)

    def test_stalled_initialization_waits_only_reported_remaining_deadline(self):
        nvs = MemoryNVS()
        events = []
        ble = FakeBle(events, startup_deadline_ms=100, startup_elapsed_ms=75,
                      status_states=[
                          {"state": "host_sync", "stage": "host_sync"},
                          {"state": "host_sync", "stage": "host_sync"},
                          {"state": "scanning", "stage": "scan"},
                      ])

        events, logs, _ap, sta = run_production_boot(nvs, ble)

        sleeps = [duration for event, duration in events if event == "sleep"]
        self.assertEqual(sleeps, [20, 5])
        self.assertEqual(ble.status_calls, 2)
        self.assertEqual(sta.connections, [])
        self.assertIn("boot.py:complete", [event for event, _fields in logs])

    def test_native_start_failure_does_not_stop_controller_boot(self):
        nvs = MemoryNVS()
        events = []
        ble = FakeBle(events, start_error=MemoryError("no internal memory"))

        events, logs, _ap, sta = run_production_boot(nvs, ble)

        self.assertEqual(ble.start_calls, 1)
        self.assertEqual(sta.active_calls, [True])
        self.assertEqual(sta.connections, [])
        self.assertIn(("boot.py:scale-start-failed", {"error": "MemoryError"}),
                      logs)
        self.assertIn("boot.py:complete", [event for event, _fields in logs])

if __name__ == "__main__":
    unittest.main()
