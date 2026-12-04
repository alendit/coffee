import ast
import types
import unittest
from unittest import mock
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "firmware"))
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from firmware.workspace import Workspace
from firmware.machine_data import MachineDataService
from firmware.resource_history import ResourceHistorySampler
from scale_service import ScaleSelectionStorage, ScaleService, ScaleStorageError


DEVICE = {"address": "A1:B2:C3:D4:E5:F6", "address_type": 1}


class MemoryNVS:
    def __init__(self):
        self.values = {}
        self.fail_commit = False

    def get_i32(self, key):
        if key not in self.values or not isinstance(self.values[key], int):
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
        if self.fail_commit:
            self.fail_commit = False
            raise OSError("commit reply lost")


class FakeNative:
    def __init__(self):
        self.calls = []
        self.current = {
            "state": "selectable", "scan_generation": 9,
            "candidates": [{"candidate_id": 0, "scan_generation": 9,
                            "address": DEVICE["address"],
                            "address_type": DEVICE["address_type"]}],
            "tare": {"request_id": 0, "state": "none"},
        }

    def configure(self, address, address_type):
        self.calls.append(("configure", address, address_type))

    def start(self):
        self.calls.append(("start",))
        return {"state": "starting"}

    def scan(self):
        self.calls.append(("scan",))
        return True

    def select(self, candidate_id, scan_generation):
        self.calls.append(("select", candidate_id, scan_generation))
        return self.current["candidates"][candidate_id]

    def status(self):
        self.calls.append(("status",))
        return dict(self.current)

    def link_diagnostics(self):
        self.calls.append(("link_diagnostics",))
        return {"events": [{"kind": "connect"}]}

    def att_trace_arm(self, duration_seconds):
        self.calls.append(("att_trace_arm", duration_seconds))
        return {"armed": True, "capture_id": 17}

    def att_trace_status(self):
        self.calls.append(("att_trace_status",))
        return {"state": "capturing", "record_count": 1}

    def att_trace_page(self, capture_id, cursor):
        self.calls.append(("att_trace_page", capture_id, cursor))
        return {"capture_id": capture_id, "next_cursor": cursor + 1}

    def att_trace_stop(self):
        self.calls.append(("att_trace_stop",))
        return {"stopped": True}

    def tare(self, acknowledge_id):
        tare = self.current["tare"]
        if tare.get("state") in ("verified", "unknown") and \
                acknowledge_id != tare.get("request_id"):
            raise RuntimeError("previous tare not acknowledged")
        self.calls.append(("tare", acknowledge_id))
        return 4


class WorkspaceNative:
    def __getattr__(self, name):
        return lambda *args, **kwargs: {}


class ScaleStorageTests(unittest.TestCase):
    def test_remembered_address_round_trips_and_commit_is_reconciled(self):
        nvs = MemoryNVS()
        storage = ScaleSelectionStorage(lambda: nvs)
        self.assertEqual(storage.load_record(), {"state": "absent"})
        nvs.fail_commit = True
        result = storage.save_record(DEVICE)
        self.assertTrue(result["reconciled"])
        self.assertEqual(storage.load_record(), {"state": "valid", "record": DEVICE})

    def test_invalid_or_malformed_identity_is_not_persisted(self):
        nvs = MemoryNVS()
        storage = ScaleSelectionStorage(lambda: nvs)
        for value in (
            {"address": "not a bluetooth address", "address_type": 0},
            {"address": DEVICE["address"], "address_type": True},
            {"address": DEVICE["address"], "address_type": 2},
        ):
            with self.subTest(value=value):
                with self.assertRaises(ScaleStorageError):
                    storage.save_record(value)
        self.assertEqual(nvs.values, {})


class ScaleWorkspaceServiceTests(unittest.TestCase):
    def test_constructor_restores_selection_without_starting_ble(self):
        nvs = MemoryNVS()
        storage = ScaleSelectionStorage(lambda: nvs)
        storage.save_record(DEVICE)
        native = FakeNative()
        service = ScaleService(native, storage)
        self.assertEqual(native.calls, [("configure", DEVICE["address"], 1)])
        self.assertEqual(service.status()["remembered_device"], DEVICE)
        self.assertNotIn(("start",), native.calls)

    def test_activation_and_scan_are_explicit(self):
        native = FakeNative()
        service = ScaleService(native, ScaleSelectionStorage(lambda: MemoryNVS()))
        self.assertEqual(native.calls, [])
        self.assertEqual(service.start(), {"state": "starting"})
        self.assertTrue(service.scan())
        self.assertEqual(native.calls, [("start",), ("scan",)])

    def test_typed_action_identity_reconciles_without_replaying_native_call(self):
        native = FakeNative()
        service = ScaleService(native, ScaleSelectionStorage(lambda: MemoryNVS()),
                               runtime_id="runtime-test")
        first = service.action("runtime-test", "client-a", "request-a", "start")
        duplicate = service.action("runtime-test", "client-a", "request-a", "start")
        self.assertEqual(first["state"], "completed")
        self.assertTrue(duplicate["duplicate"])
        self.assertEqual(native.calls, [("start",)])
        self.assertEqual(service.reconcile_action(
            "runtime-test", "client-a", "request-a"), first)
        self.assertEqual(service.reconcile_action(
            "runtime-test", "client-b", "request-a")["state"], "not_found")
        with self.assertRaisesRegex(Exception, "another action"):
            service.action("runtime-test", "client-a", "request-a", "scan")

    def test_selection_requires_the_current_candidate_and_scan_generation(self):
        native = FakeNative()
        service = ScaleService(native, ScaleSelectionStorage(lambda: MemoryNVS()),
                               runtime_id="runtime-test")
        with self.assertRaisesRegex(Exception, "no longer available"):
            service.action("runtime-test", "client-a", "request-a", "select",
                           0, 8)
        self.assertFalse(any(call[0] == "select" for call in native.calls))
        receipt = service.action("runtime-test", "client-a", "request-b", "select",
                                 0, 9)
        self.assertEqual(receipt["action"], "select")
        self.assertEqual(native.calls[-1], ("select", 0, 9))

    def test_action_adapter_rejects_non_scale_operations_before_native_calls(self):
        native = FakeNative()
        service = ScaleService(native, ScaleSelectionStorage(lambda: MemoryNVS()),
                               runtime_id="runtime-test")
        with self.assertRaisesRegex(Exception, "unsupported"):
            service.action("runtime-test", "client-a", "request-a", "workspace")
        self.assertEqual(native.calls, [])

    def test_ambiguous_native_exception_is_reconciled_without_retry(self):
        class AmbiguousNative(FakeNative):
            def tare(self, acknowledge_id):
                self.calls.append(("tare", acknowledge_id))
                raise OSError("reply lost after native submission")

        native = AmbiguousNative()
        service = ScaleService(native, ScaleSelectionStorage(lambda: MemoryNVS()),
                               runtime_id="runtime-test")
        first = service.action("runtime-test", "client-a", "request-a", "tare")
        again = service.action("runtime-test", "client-a", "request-a", "tare")
        self.assertEqual(first["state"], "unknown")
        self.assertTrue(again["duplicate"])
        self.assertEqual(native.calls, [("tare", 0)])
        self.assertEqual(service.reconcile_action(
            "runtime-test", "client-a", "request-a"), first)

    def test_selection_is_exact_candidate_and_persisted(self):
        nvs = MemoryNVS()
        storage = ScaleSelectionStorage(lambda: nvs)
        native = FakeNative()
        service = ScaleService(native, storage)
        result = service.select(0, 9)
        self.assertEqual(result["selected_device"], DEVICE)
        self.assertTrue(result["persisted"])
        self.assertEqual(native.calls, [("select", 0, 9)])
        self.assertEqual(storage.load_record(), {"state": "valid", "record": DEVICE})
        with self.assertRaises(IndexError):
            service.select(1, 9)

    def test_tare_requires_visible_terminal_disposition_before_next_request(self):
        native = FakeNative()
        service = ScaleService(native, ScaleSelectionStorage(lambda: MemoryNVS()))
        self.assertEqual(service.tare(), 4)
        native.current["tare"] = {"request_id": 4, "state": "unknown"}
        with self.assertRaisesRegex(RuntimeError, "not acknowledged"):
            service.tare()
        service.status()
        self.assertEqual(service.tare(), 4)
        self.assertEqual([call for call in native.calls if call[0] == "tare"],
                         [("tare", 0), ("tare", 4)])

    def test_missing_native_owner_is_visible_and_never_activated(self):
        service = ScaleService(None, error="ModuleNotFoundError")
        state = service.status()
        self.assertEqual(state["state"], "unavailable")
        self.assertEqual(state["error"], "ModuleNotFoundError")
        self.assertEqual(service.att_trace_arm(45), {
            "available": False, "reason": "native_owner_unavailable"})
        with self.assertRaisesRegex(RuntimeError, "unavailable"):
            service.start()

    def test_routine_status_and_explicit_diagnostics_are_separate(self):
        native = FakeNative()
        native.current["link_diagnostics"] = {"count": 2, "overwritten": 0}
        service = ScaleService(native,
                               ScaleSelectionStorage(lambda: MemoryNVS()))
        state = service.status()
        self.assertEqual(state["link_diagnostics"], {
            "count": 2, "overwritten": 0})
        self.assertNotIn("events", state["link_diagnostics"])
        self.assertEqual(service.link_diagnostics(), {
            "events": [{"kind": "connect"}]})
        self.assertEqual(service.att_trace_arm(45), {
            "armed": True, "capture_id": 17})
        self.assertEqual(service.att_trace_status(), {
            "state": "capturing", "record_count": 1})
        self.assertEqual(service.att_trace_page(17), {
            "capture_id": 17, "next_cursor": 1})
        self.assertEqual(service.att_trace_stop(), {"stopped": True})
        self.assertEqual(native.calls, [
            ("status",), ("link_diagnostics",), ("att_trace_arm", 45),
            ("att_trace_status",), ("att_trace_page", 17, 0),
            ("att_trace_stop",),
        ])

    def test_default_off_native_build_reports_diagnostics_unavailable(self):
        class DefaultBuildNative:
            def configure(self, address, address_type):
                self.configured = (address, address_type)

        service = ScaleService(DefaultBuildNative(),
                               ScaleSelectionStorage(lambda: MemoryNVS()))
        self.assertEqual(service.att_trace_arm(45), {
            "available": False, "reason": "diagnostics_build_disabled"})
        self.assertEqual(service.att_trace_page(1, 0), {
            "available": False, "reason": "diagnostics_build_disabled"})

    def test_scale_area_is_published_with_callable_and_source(self):
        scale_native = FakeNative()
        service = ScaleService(scale_native,
                               ScaleSelectionStorage(lambda: MemoryNVS()))
        workspace = Workspace("runtime", WorkspaceNative(), lambda: {}, {}, "rev",
                              scale_service=service)
        area = workspace.framework.area("scale")
        api = area.describe()
        self.assertEqual(api["id"], "scale")
        self.assertEqual([item["name"] for item in api["operations"]],
                         ["status", "start", "scan", "select", "tare",
                          "link_diagnostics", "att_trace_arm",
                          "att_trace_status", "att_trace_page",
                          "att_trace_stop"])
        api_section = area.describe("api")
        self.assertEqual(api_section["id"], "scale")
        self.assertIn("api", api_section["describe_sections"])
        self.assertIn("att_trace_page",
                      [item["name"] for item in api_section["operations"]])
        page_doc = area.describe("att_trace_page")
        self.assertIn("at_end", page_doc["summary"])
        self.assertIn("frozen capture", page_doc["summary"])
        self.assertIn("controlled reboot", api["constraints"][-1])
        self.assertIn("scale_service.py", workspace.framework.describe("source_refs"))
        self.assertEqual(area.start(), {"state": "starting"})
        self.assertEqual(scale_native.calls, [("start",)])
        source = workspace.framework.source("scale_service.py", 0, 64)
        self.assertEqual(source["source_ref"], "scale_service.py")


class ScaleGraphHistoryTests(unittest.TestCase):
    def test_live_snapshot_tracks_same_bucket_flow_replacement_by_revision(self):
        class Native:
            def snapshot(self):
                return {"monotonic_us": 2500000, "timer_state": "ready"}

            def machine_events(self, _cursor, _limit):
                return {"records": [], "newest_sequence": 0, "lost": 0}

        scale = {"selected_device": DEVICE, "sample_generation": 1,
                 "connection_generation": 1, "sample_sequence": 1,
                 "sample_received_us": 1500000, "reported_flow_cg_s": 50,
                 "connected": True, "sample_valid": True, "sample_fresh": True,
                 "tare": {"request_id": 1}}
        service = MachineDataService(Native())
        self.assertTrue(service.bind_scale_provider(lambda: dict(scale)))

        legacy = service.snapshot()
        self.assertEqual(legacy["scale_flow_history_60s"], [[1500000, 0.5, 1]])
        self.assertNotIn("scale_flow_graph_60s", legacy)

        scale.update(sample_sequence=2, sample_received_us=1900000,
                     reported_flow_cg_s=99)
        live = service.live_snapshot()
        points = live["scale_flow_graph_60s"]
        self.assertEqual(len(points), 1)
        self.assertEqual(points[0][:3], [1900000, 0.99, 2])
        self.assertEqual(points[0][3], 1,
                         "same-bucket replacement keeps a stable client point ID")
        self.assertEqual(points[0][4], live["scale_flow_revision"],
                         "the replacement carries its exact history revision")

        unchanged = service.live_snapshot()
        self.assertEqual(unchanged["scale_flow_revision"], live["scale_flow_revision"])
        self.assertEqual(unchanged["scale_flow_graph_60s"], points,
                         "an unchanged poll does not create a phantom flow update")

        history = service._flow_history
        history._revision = 0x3ffffffe
        history._points = tuple(point[:4] + (history._revision,)
                                for point in history._points)
        scale.update(sample_sequence=3, sample_received_us=2500000,
                     reported_flow_cg_s=55)
        wrapped = service.live_snapshot()
        self.assertEqual(wrapped["scale_flow_epoch"], 2)
        self.assertEqual(wrapped["scale_flow_revision"], 1)
        self.assertTrue(all(point[4] == 0
                            for point in wrapped["scale_flow_graph_60s"]),
                        "revision rollover rebases retained history for the new epoch")


class MainScaleWiringTests(unittest.TestCase):
    def test_identity_load_binds_scale_providers_and_shares_services(self):
        main_path = Path(__file__).resolve().parents[1] / "firmware" / "main.py"
        tree = ast.parse(main_path.read_text(encoding="utf-8"))
        selected = {"_load_identity", "_state_snapshot", "_live_state_snapshot",
                    "_display_snapshot",
                    "_bind_service_providers",
                    "_pressure_status_snapshot",
                    "_initialize_machine_power_service"}
        functions = [node for node in tree.body
                     if isinstance(node, ast.FunctionDef) and
                     node.name in selected]

        native = FakeNative()
        native.current.update({"state": "ready", "connected": True,
                               "sample_valid": True, "sample_fresh": True})
        native.panic_context = lambda *_args: None

        class FakeMachineData:
            def __init__(self):
                self.scale_status_provider = None
                self.scale_bind_count = 0

            def bind_scale_provider(self, provider):
                self.scale_status_provider = provider
                self.scale_bind_count += 1
                startup_events.append("scale.bind")
                return True

            def snapshot(self):
                return {}

            def live_snapshot(self):
                return {"temperature_c": 92.0}

        class FakeTransport:
            def __init__(self, *_args):
                self.machine_data = FakeMachineData()

            def snapshot(self):
                return {"display_rotation": 1, "display_width": 320,
                        "display_height": 240}

            def start_data_plane(self):
                pass

            def status(self):
                return {"state": "running"}

            def data_status(self):
                return {}

            def pressure_status(self):
                return {"state": "ready"}

            def live_status(self):
                return {"state": "running", "generated_command_available": True}

            def live_data_status(self):
                return {"shot_history_revision": 7,
                        "active_path": None, "shot_live_phase": "idle"}

        class FakeControl:
            def __init__(self, transport):
                self.machine_data = transport.machine_data
                self.output_stop_scale_provider = None
                self.output_stop_bind_count = 0

            def owner_status(self):
                return {"state": "ready"}

            def bind_ui_wakeup(self, _flag):
                pass

            def bind_asyncio_wake_main_task(self, _callback):
                pass

            def bind_flow_calibration_scale_provider(self, provider):
                self.flow_calibration_scale_provider = provider

            def bind_output_stop_scale_provider(self, provider):
                self.output_stop_scale_provider = provider
                self.output_stop_bind_count += 1
                startup_events.append("output_stop.bind")
                return True

            def output_stop_snapshot(self, *_args):
                return {"available": True, "enabled": False}

            def restore_target_flow_settings(self):
                pass

        class FakeTemperature:
            def __init__(self, *_args, **_kwargs):
                pass

            def initial_target_profile(self):
                return None

            def status(self):
                return {"available": True, "enabled": True}

            def start(self):
                pass

        class FakeTemperatureUI:
            def __init__(self, *_args, **_kwargs):
                self._page = "monitor"

            def start(self):
                pass

            def status(self, *_args):
                return {"page": "monitor"}

        startup_events = []

        class FakeWorkspace:
            instances = []

            def __init__(self, *_args, **kwargs):
                self.scale_service = kwargs["scale_service"]
                self.control_service = kwargs["control_service"]
                self.display_ui = kwargs["display_ui"]
                self.brew_temperature = kwargs["brew_temperature"]
                self.__class__.instances.append(self)

            def start(self):
                startup_events.append("workspace.start")

        class FakePower:
            def __init__(self, runtime_id, machine_snapshot, manual_snapshot):
                self.runtime_id = runtime_id
                self.machine_snapshot = machine_snapshot
                self.manual_snapshot = manual_snapshot

            def status(self):
                return {"state": "ready"}

            def note_interaction(self, *_args):
                pass

        class FakeWlan:
            def isconnected(self):
                return True

            def active(self, _value):
                pass

        class FakeWakeService:
            def __init__(self, _runtime_id):
                pass

            def start(self):
                pass

            def status(self):
                return {"configured": False, "state": "idle"}

        class FakeDisplayUI:
            fail = True
            instances = []

            def __init__(self, *_args, **_kwargs):
                if self.fail:
                    raise RuntimeError("display stub")
                self.snapshot_provider = _kwargs["snapshot_provider"]
                self.__class__.instances.append(self)

            def start(self):
                startup_events.append("display.start")

            def refresh_baseline(self):
                startup_events.append("display.refresh")

        release = types.ModuleType("coffee_release")
        release.release_id = lambda: "a" * 64
        release.version = lambda: "test-version"
        uart = types.ModuleType("coffee_uart")
        ble = types.ModuleType("coffee_ble")
        ble.status = native.status
        ble.configure = native.configure
        ble.start = native.start
        ble.scan = native.scan
        ble.select = native.select
        ble.tare = native.tare
        secrets = types.ModuleType("coffee_secrets")
        secrets.SSID = ""
        secrets.WIFI_PASSWORD = ""
        workspace_secrets = types.ModuleType("workspace_secrets")
        workspace_secrets.TOKEN = "f" * 64
        network = types.ModuleType("network")
        network.STA_IF = 0
        network.WLAN = lambda _interface: FakeWlan()
        display = types.ModuleType("display_ui_runtime")
        display.DisplayUIRuntime = FakeDisplayUI

        namespace = {
            "__builtins__": __builtins__, "PROFILE_PATH": "/fake/hardware.json",
            "MAX_PROFILE_BYTES": 4096,
            "CONTROL_WORKER_STACK_BYTES": 10 * 1024,
            "_PROFILE": None, "_PROFILE_REVISION": None, "_RUNTIME_ID": None,
            "_RELEASE_ID": None, "_FIRMWARE_VERSION": None,
            "_TRANSPORT": None, "_CONTROL": None, "_MACHINE_DATA": None,
            "_BREW_TEMP": None, "_BREW_TEMP_UI": None,
            "_BREW_TEMP_ERROR": None, "_SCALE": None, "_WLAN": None,
            "_POWER": None,
            "_SSID": "", "_WIFI_PASSWORD": "", "_WORKSPACE": None,
            "_DISPLAY_UI": None, "_DISPLAY_UI_ERROR": None,
            "_CONTROL_ERROR": None, "_LAST_ERROR": None,
            "_RELEASE_CACHE_STATUS": {},
            "_ASYNC_LOOP_LAG_LAST_MS": 0, "_ASYNC_LOOP_LAG_MAX_MS": 0,
            "_ASYNC_LOOP_LAG_OVERRUNS": 0,
            "_read_small_file": lambda *_args: b"fake profile",
            "_display_geometry": lambda _value: {"rotation": 1},
            "decode_profile": lambda _raw: {"mode": "controller"},
            "profile_revision": lambda _raw: "profile-rev",
            "ubinascii": types.SimpleNamespace(
                hexlify=lambda value: value.hex().encode("ascii")),
            "machine": types.SimpleNamespace(unique_id=lambda: b"\x01"),
            "os": types.SimpleNamespace(urandom=lambda length: b"\x22" * length),
            "asyncio": types.SimpleNamespace(
                ThreadSafeFlag=lambda: types.SimpleNamespace(
                    set=lambda: None, wait=lambda: None)),
            "time": types.SimpleNamespace(ticks_ms=lambda: 123),
            "register_active_management_service": lambda _service: None,
            "boot_log": lambda *_args, **_kwargs: None,
            "_native_driver": lambda _module: native,
            "_wake_asyncio_main_task": lambda: None,
            "NativeTransport": FakeTransport, "ControlService": FakeControl,
            "BrewTemperatureService": FakeTemperature,
            "BrewTemperatureUI": FakeTemperatureUI,
            "WakeService": FakeWakeService,
            "MachinePowerService": FakePower,
            "ScaleService": lambda owner, runtime_id=None, error=None: (
                ScaleService(None, error=error, runtime_id=runtime_id)
                if owner is None else ScaleService(owner,
                    ScaleSelectionStorage(lambda: MemoryNVS()), runtime_id)),
            "Workspace": FakeWorkspace, "network": network,
            "_network_state": lambda: {},
            "_monotonic_us": lambda: 1000,
            "ResourceHistorySampler": ResourceHistorySampler,
            "_ticks_diff": lambda later, earlier: later - earlier,
        }
        exec(compile(ast.Module(body=functions, type_ignores=[]), str(main_path),
                     "exec"), namespace)
        with mock.patch.dict(sys.modules, {
                "coffee_release": release, "coffee_uart": uart,
                "coffee_ble": ble,
                "coffee_secrets": secrets, "workspace_secrets": workspace_secrets,
                "display_ui_runtime": display}):
            namespace["_load_identity"]()
            namespace["_bind_service_providers"]()
            self.assertEqual(namespace["_RESOURCE_BOOT_ID"], "22" * 16)
            state = namespace["_state_snapshot"]()
            live = namespace["_live_state_snapshot"]()

            self.assertEqual(
                namespace["_MACHINE_DATA"].scale_bind_count, 1)
            self.assertEqual(namespace["_CONTROL"].output_stop_bind_count, 1)
            self.assertEqual(namespace["_MACHINE_DATA"].scale_status_provider(),
                             namespace["_SCALE"].status())
            self.assertEqual(namespace["_CONTROL"].output_stop_scale_provider(),
                             namespace["_SCALE"].status())

            FakeDisplayUI.fail = False
            namespace["_load_identity"]()
            namespace["_bind_service_providers"]()
            self.assertEqual(startup_events[-5:], [
                "workspace.start", "display.start", "scale.bind",
                "display.refresh", "output_stop.bind"])
            display_snapshot = FakeDisplayUI.instances[-1].snapshot_provider()
            self.assertEqual(display_snapshot["output_stop"],
                             {"available": True, "enabled": False})

        workspace = FakeWorkspace.instances[-1]
        self.assertIs(namespace["_SCALE"], workspace.scale_service)
        self.assertIs(namespace["_CONTROL"], workspace.control_service)
        self.assertIs(namespace["_DISPLAY_UI"], workspace.display_ui)
        self.assertIs(namespace["_BREW_TEMP"], workspace.brew_temperature)
        self.assertEqual(state["scale"]["state"], "ready")
        self.assertTrue(state["scale"]["sample_valid"])
        self.assertEqual(state["pressure"], {"state": "ready"})
        self.assertEqual(live["machine"]["temperature_c"], 92.0)
        self.assertEqual(live["transport"]["generated_command_available"], True)
        self.assertEqual(live["data_plane"]["shot_live_phase"], "idle")
        self.assertEqual(live["data_plane"]["shot_history_revision"], 7)
        self.assertEqual(live["network"], {"connected": True},
                         "the live state projection reads only the association flag")


if __name__ == "__main__":
    unittest.main()
