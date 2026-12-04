"""Behavioral witnesses for main.py Wi-Fi reconnect selection."""

import ast
import asyncio
from pathlib import Path
import sys
import types
import unittest
from unittest.mock import patch


ROOT = Path(__file__).resolve().parents[1]


class StopSupervision(Exception):
    pass


class FakeClock:
    def __init__(self):
        self.now_ms = 1000
        self.stop_after_ms = None
        self.stop_when = None
        self.after_sleep = None


class FakeWlan:
    def __init__(self, clock, scan_result=(), connect_success=False):
        self.clock = clock
        self.scan_result = scan_result
        self.connect_success = connect_success
        self.connected = False
        self.rssi = -60
        self.scan_calls = 0
        self.connections = []
        self.events = []
        self.active_calls = []
        self.config_calls = []

    def isconnected(self):
        return self.connected

    def active(self, value=None):
        if value is not None:
            self.active_calls.append(value)
        return bool(self.active_calls and self.active_calls[-1])

    def config(self, **values):
        self.config_calls.append(dict(values))

    def ifconfig(self):
        return ("192.0.2.1", "255.255.255.0", "192.0.2.254", "192.0.2.254")

    def status(self, key=None):
        if key == "rssi":
            return self.rssi
        return 3 if self.connected else 0

    def scan(self):
        self.events.append("scan")
        self.scan_calls += 1
        if isinstance(self.scan_result, Exception):
            raise self.scan_result
        return self.scan_result

    def connect(self, ssid, password, **kwargs):
        self.events.append("connect")
        bssid = kwargs.get("bssid")
        self.connections.append((self.clock.now_ms, ssid, password, bssid))
        if self.connect_success:
            self.connected = True

    def disconnect(self):
        self.events.append("disconnect")
        self.connected = False


class FakeClockSync:
    def __init__(self, failed_updates=0):
        self.failed_updates = failed_updates
        self.connections = []

    def clock_sync_set_connected(self, connected):
        self.connections.append(bool(connected))
        if connected and self.failed_updates:
            self.failed_updates -= 1
            return 0x103
        return 0

    @staticmethod
    def clock_sync_status():
        return 3


def network_runtime(wlan, clock_sync=None):
    clock = wlan.clock
    source = (ROOT / "firmware/main.py").read_text(encoding="utf-8")
    module = ast.parse(source, filename="firmware/main.py")
    functions = [node for node in module.body
                 if isinstance(node, ast.AsyncFunctionDef) and
                 node.name == "_supervise_network"]
    functions.extend(node for node in module.body
                     if isinstance(node, ast.FunctionDef) and
                     node.name in ("_strongest_wifi_bssid", "_network_state",
                                   "_update_clock_sync"))
    isolated = ast.Module(body=functions, type_ignores=[])
    ast.fix_missing_locations(isolated)

    class FakeAsyncio:
        @staticmethod
        async def sleep_ms(milliseconds):
            clock.now_ms += milliseconds
            if clock.after_sleep is not None:
                clock.after_sleep()
            if clock.stop_when is not None and clock.stop_when():
                raise StopSupervision()
            if clock.stop_after_ms is not None and \
                    clock.now_ms >= clock.stop_after_ms:
                raise StopSupervision()
            await asyncio.sleep(0)

    class FakeTime:
        @staticmethod
        def ticks_ms():
            return clock.now_ms

    namespace = {
        "asyncio": FakeAsyncio,
        "time": FakeTime,
        "_ticks_diff": lambda later, earlier: later - earlier,
        "_SSID": "CoffeeNet",
        "_WIFI_PASSWORD": "secret",
        "_WLAN": wlan,
        "_CLOCK_SYNC_NATIVE": clock_sync,
        "_CLOCK_SYNC_LINK": None,
        "_CLOCK_SYNC_LAST_ATTEMPT_MS": None,
        "_CLOCK_SYNC_ERROR": None,
        "_CLOCK_SYNC_RETRY_INTERVAL_MS": 10000,
        "_CLOCK_SYNC_STATUS_RUNNING": 1,
        "_CLOCK_SYNC_STATUS_SYNCHRONIZED": 2,
        "_LAST_WIFI_START": -10000,
        "_WIFI_CONNECT_ATTEMPTS": 0,
        "_WIFI_SELECTED_BSSID": None,
        "_WIFI_SELECTED_BSSID_START_MS": -10000,
        "_WIFI_ERROR": None,
        "_WIFI_RETRY_INTERVAL_MS": 10000,
        "_WIFI_BSSID_SETTLE_MS": 30000,
    }
    exec(compile(isolated, "firmware/main.py", "exec"), namespace)
    return clock, namespace["_supervise_network"], namespace["_network_state"]


def run_until_stopped(supervise):
    try:
        asyncio.run(supervise())
    except StopSupervision:
        pass


class WifiSupervisionTests(unittest.TestCase):
    def test_boot_defers_association_to_main_strongest_ap_policy(self):
        source = (ROOT / "firmware/boot.py").read_text(encoding="utf-8")
        logs = []
        clock = FakeClock()
        ap = FakeWlan(clock)
        sta = FakeWlan(clock)
        network = types.ModuleType("network")
        network.AP_IF = 1
        network.STA_IF = 0
        network.WLAN = lambda interface: ap if interface == 1 else sta
        machine = types.ModuleType("machine")
        machine.reset_cause = lambda: 1
        m5 = types.ModuleType("M5")
        display_calls = []
        m5.begin = lambda: display_calls.append(("begin", None))
        m5.Display = types.SimpleNamespace(
            setRotation=lambda rotation: display_calls.append(("rotation", rotation)))
        diagnostics = types.ModuleType("boot_diagnostics")
        diagnostics.append = lambda event, **fields: logs.append((event, fields))
        diagnostics.reset_cause_name = lambda reset_cause, _machine: "soft"
        secrets = types.ModuleType("coffee_secrets")
        secrets.SSID = "CoffeeNet"
        secrets.WIFI_PASSWORD = "never-print-this"
        modules = {"network": network, "machine": machine, "M5": m5,
                   "boot_diagnostics": diagnostics,
                   "coffee_secrets": secrets}
        with patch.dict(sys.modules, modules):
            namespace = {"__name__": "boot"}
            exec(compile(source, "firmware/boot.py", "exec"), namespace)

        # Boot starts M5 hardware; main.py loads and applies persisted rotation.
        self.assertIn(("begin", None), display_calls)
        self.assertEqual(ap.active_calls, [False])
        self.assertEqual(sta.active_calls, [True])
        self.assertEqual(sta.config_calls, [{"reconnects": -1}])
        self.assertEqual(sta.connections, [])
        self.assertIn("boot.py:wifi-connect-deferred", [event for event, _ in logs])
        self.assertNotIn("never-print-this", repr(logs))

    def test_initial_connect_scans_and_selects_strongest_matching_ap(self):
        clock = FakeClock()
        wlan = FakeWlan(clock, scan_result=(
            (b"CoffeeNet", b"weak", 1, -82, 3, False),
            (b"Neighbor", b"loud", 6, -30, 3, False),
            (b"CoffeeNet", b"strong", 11, -63, 3, False),
        ), connect_success=True)
        clock, supervise, _network_state = network_runtime(wlan)
        clock.stop_after_ms = 13000

        run_until_stopped(supervise)

        self.assertEqual(wlan.scan_calls, 1)
        self.assertEqual(wlan.connections, [(1000, "CoffeeNet", "secret", b"strong")])
        self.assertEqual(wlan.events, ["scan", "connect"])

    def test_connected_link_does_not_trigger_scan_or_reconnect(self):
        clock = FakeClock()
        wlan = FakeWlan(clock, connect_success=True)
        wlan.connected = True
        clock, supervise, _network_state = network_runtime(wlan)
        clock.stop_after_ms = 3000

        run_until_stopped(supervise)

        self.assertEqual(wlan.scan_calls, 0)
        self.assertEqual(wlan.connections, [])
        self.assertEqual(wlan.events, [])

    def test_preconnected_boot_link_reselects_after_link_drop(self):
        clock = FakeClock()
        wlan = FakeWlan(clock, scan_result=(
            (b"CoffeeNet", b"weak", 1, -82, 3, False),
            (b"CoffeeNet", b"strong", 6, -65, 3, False),
        ), connect_success=True)
        wlan.connected = True
        clock, supervise, _network_state = network_runtime(wlan)

        def drop_link_once():
            if clock.now_ms >= 1500:
                wlan.connected = False
                clock.after_sleep = None

        clock.after_sleep = drop_link_once
        clock.stop_when = lambda: len(wlan.connections) == 1 and wlan.connected
        run_until_stopped(supervise)

        self.assertEqual(wlan.scan_calls, 1)
        self.assertEqual(wlan.connections,
                         [(1500, "CoffeeNet", "secret", b"strong")])
        self.assertEqual(wlan.events, ["scan", "connect"])

    def test_selected_bssid_gets_settle_period_before_retry(self):
        clock = FakeClock()
        wlan = FakeWlan(clock, scan_result=(
            (b"CoffeeNet", b"strong", 11, -63, 3, False),
        ))
        clock, supervise, _network_state = network_runtime(wlan)
        clock.stop_when = lambda: len(wlan.connections) == 2

        run_until_stopped(supervise)

        self.assertEqual([call[0] for call in wlan.connections], [1000, 31000])
        self.assertEqual(wlan.scan_calls, 2)
        self.assertEqual([call[3] for call in wlan.connections],
                         [b"strong", b"strong"])
        self.assertEqual(wlan.events, [
            "scan", "connect", "disconnect", "scan", "connect",
        ])

    def test_empty_or_failed_scan_uses_existing_ssid_connect_path(self):
        for scan_result in ((), RuntimeError("scan unavailable")):
            with self.subTest(scan_result=scan_result):
                clock = FakeClock()
                wlan = FakeWlan(clock, scan_result=scan_result,
                                connect_success=True)
                clock, supervise, _network_state = network_runtime(wlan)
                clock.stop_when = lambda: len(wlan.connections) == 1

                run_until_stopped(supervise)

                self.assertEqual(wlan.scan_calls, 1)
                self.assertEqual([call[3] for call in wlan.connections], [None])

    def test_network_state_exposes_current_rssi_only_when_connected(self):
        clock = FakeClock()
        wlan = FakeWlan(clock)
        clock, _supervise, network_state = network_runtime(wlan)
        self.assertIsNone(network_state()["rssi"])
        wlan.connected = True
        wlan.rssi = -82
        state = network_state()
        self.assertEqual(state["address"], "192.0.2.1")
        self.assertEqual(state["rssi"], -82)
        self.assertNotIn("bssid", state)
        self.assertNotIn("password", state)


    def test_clock_sync_restarts_after_wifi_disconnect_and_reconnect(self):
        clock = FakeClock()
        wlan = FakeWlan(clock)
        wlan.connected = True
        native = FakeClockSync()
        clock, supervise, network_state = network_runtime(wlan, native)

        def change_link():
            if clock.now_ms == 1500:
                wlan.connected = False
            elif clock.now_ms == 2500:
                wlan.connected = True
            elif clock.now_ms >= 3500:
                raise StopSupervision()

        clock.after_sleep = change_link
        run_until_stopped(supervise)
        self.assertEqual(native.connections, [True, False, True])
        self.assertEqual(network_state()["clock_sync"], {
            "running": True, "synchronized": True, "last_error": None})

    def test_clock_sync_connection_failure_retries_after_backoff(self):
        clock = FakeClock()
        wlan = FakeWlan(clock)
        wlan.connected = True
        native = FakeClockSync(failed_updates=1)
        clock, supervise, _network_state = network_runtime(wlan, native)
        clock.stop_after_ms = 12000
        run_until_stopped(supervise)
        self.assertEqual(native.connections, [True, True])


if __name__ == "__main__":
    unittest.main()
