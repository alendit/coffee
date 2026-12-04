"""Boot the bounded typed controller API and supervise native owners."""
import gc
import os

# UIFlow's boot loader sets a small allocation threshold. Use a larger bounded
# threshold for the application so routine controller/UI allocations do not
# trigger frequent whole-heap scans; normal GC remains enabled.
_gc_threshold = getattr(gc, "threshold", None)
if callable(_gc_threshold):
    _gc_threshold(512 * 1024)
del _gc_threshold

try:
    import uasyncio as asyncio
except ImportError:
    import asyncio
import machine
import network
import time
import ubinascii
try:
    import _thread
except ImportError:
    _thread = None

from boot_diagnostics import append as boot_log
from connection import serve, server_ready
from hardware_profile import decode_profile, profile_revision
from http_stream_transport import install_http_stream_transport
from native_transport import (CONTROL_OWNER_WAKE_UI, NativeTransport,
                              NativeTransportError)
from coffee_control import ControlService
from brew_temperature import (BrewTemperatureService,
                              register_active_management_service)
from brew_temperature_ui import BrewTemperatureUI
from scale_service import ScaleService
from task_view import TaskView
import display_dimensions as _display_dimensions
from wake_service import WakeService
from machine_power import MachinePowerService
from workspace import Workspace
from resource_history import ResourceHistorySampler
from ota_health import healthy_for_confirmation
import release_cache


PROFILE_PATH = "/flash/hardware.json"
MAX_PROFILE_BYTES = 4096
CONTROL_WORKER_STACK_BYTES = 10 * 1024
_LAST_ERROR = None
_LAST_START_MS = 0
_TRANSPORT = None
_CONTROL = None
_MACHINE_DATA = None
_BREW_TEMP = None
_PREFERENCES = None
_BREW_TEMP_UI = None
_UI_WAKE_FLAG = None
_BREW_TEMP_ERROR = None
_SCALE = None
_TASK_VIEW = None
_WAKE = None
_POWER = None
_LAST_CONTROL_CYCLE_START_US = None
_LAST_BREW_TEMP_UI_STEP_MS = None
_CONTROL_ERROR = None
_WORKSPACE = None
_PROFILE = None
_PROFILE_REVISION = None
_RUNTIME_ID = None
_RESOURCE_BOOT_ID = None
_RELEASE_ID = None
_FIRMWARE_VERSION = None
_WLAN = None
_CLOCK_SYNC_NATIVE = None
_CLOCK_SYNC_LINK = None
_CLOCK_SYNC_LAST_ATTEMPT_MS = None
_CLOCK_SYNC_ERROR = None
_SSID = ""
_WIFI_PASSWORD = ""
_LAST_WIFI_START = -10000
_WIFI_CONNECT_ATTEMPTS = 0
_WIFI_SELECTED_BSSID = None
_WIFI_SELECTED_BSSID_START_MS = -10000
_WIFI_ERROR = None
_DISPLAY_UI = None
_DISPLAY_UI_ERROR = None
_ESP32_TASK_INFO = None
_RESOURCE_HISTORY_SAMPLER = None
_RESOURCE_HISTORY_STORAGE_READY = False
_RESOURCE_HISTORY_DISABLED = False
_RELEASE_CACHE_STATUS = {
    "state": "not_run", "reason": None, "deleted_count": 0,
    "failed_count": 0, "attempts": 0, "retry_on_next_boot": False,
}
_CONFIRMATION_STATUS_SAMPLE_MS = 1000
_CONFIRMATION_STALL_LOG_MS = (30000, 120000)
_MAX_CONFIRMATION_PROGRESS_LOGS = 12
_WIFI_RETRY_INTERVAL_MS = 10000
_WIFI_BSSID_SETTLE_MS = 30000
_CLOCK_SYNC_RETRY_INTERVAL_MS = 10000
_CLOCK_SYNC_STATUS_RUNNING = 1
_CLOCK_SYNC_STATUS_SYNCHRONIZED = 2


def _native_driver(native):
    """Expose the supported coffee_uart bindings to NativeTransport."""
    return type("NativeDriver", (), {
        "data_start": staticmethod(native.data_start),
        "control_owner_wake": staticmethod(native.control_owner_wake),
        "control_owner_wait": staticmethod(native.control_owner_wait),
        "asyncio_wake_main_task": staticmethod(native.asyncio_wake_main_task),
        "startup_confirmed": staticmethod(native.startup_confirmed),
        "data_status": staticmethod(native.data_status),
        "storage_failure_diagnostics": staticmethod(getattr(
            native, "storage_failure_diagnostics", lambda: {})),
        "resource_heap_snapshot": staticmethod(native.resource_heap_snapshot),
        "live_data_status": staticmethod(native.live_data_status),
        "enqueue_command": staticmethod(native.enqueue_command),
        "job": staticmethod(native.job),
        "command_status": staticmethod(native.command_status),
        "log_files": staticmethod(native.log_files),
        "uart_capture_settings": staticmethod(native.uart_capture_settings),
        "sound_configure": staticmethod(native.sound_configure),
        "display_sleep_configure": staticmethod(native.display_sleep_configure),
        "flow_debug_capture_settings": staticmethod(native.flow_debug_capture_settings),
        "request_log_range": staticmethod(native.request_log_range),
        "resource_history_submit": staticmethod(native.resource_history_submit),
        "set_target": staticmethod(native.set_target),
        "set_target_profile": staticmethod(native.set_target_profile),
        "set_steam_target_profile": staticmethod(
            native.set_steam_target_profile),
        "snapshot": staticmethod(native.snapshot),
        "touch_events": staticmethod(native.touch_events),
        "display_capture_request": staticmethod(native.display_capture_request),
        "display_capture_status": staticmethod(native.display_capture_status),
        "display_capture_read": staticmethod(native.display_capture_read),
        "display_capture_release": staticmethod(native.display_capture_release),
        "display_ui_validate": staticmethod(native.display_ui_validate),
        "display_ui_publish": staticmethod(native.display_ui_publish),
        "display_model": staticmethod(native.display_model),
        "display_context": staticmethod(native.display_context),
        "display_ui_wake": staticmethod(native.display_ui_wake),
        "display_rotation_initialize": staticmethod(
            native.display_rotation_initialize),
        "display_rotation_request": staticmethod(
            native.display_rotation_request),
        "start": staticmethod(native.start),
        "status": staticmethod(native.status),
        "live_status": staticmethod(native.live_status),
        "stop": staticmethod(native.stop),
        "ota_upload_begin": staticmethod(native.ota_upload_begin),
        "ota_candidate_restore": staticmethod(native.ota_candidate_restore),
        "ota_upload_stream": staticmethod(native.ota_upload_stream),
        "ota_upload_complete": staticmethod(native.ota_upload_complete),
        "ota_status": staticmethod(native.ota_status),
        "ota_activate": staticmethod(native.ota_activate),
        "usb_ota_poc_status": staticmethod(native.usb_ota_poc_status),
        "usb_ota_poc_activate_expected": staticmethod(
            native.usb_ota_poc_activate_expected),
        "usb_ota_poc_http_receive_begin": staticmethod(
            native.usb_ota_poc_http_receive_begin),
        "usb_ota_poc_http_receive_stream": staticmethod(
            native.usb_ota_poc_http_receive_stream),
        "usb_ota_poc_http_receive_complete": staticmethod(
            native.usb_ota_poc_http_receive_complete),
        "usb_ota_poc_http_receive_abort": staticmethod(
            native.usb_ota_poc_http_receive_abort),
        "boot_confirm": staticmethod(native.boot_confirm),
        "boot_confirm_status": staticmethod(native.job),
        "control_open": staticmethod(native.control_open),
        "control_publish": staticmethod(native.control_publish),
        "control_inject": staticmethod(native.control_inject),
        "control_renew": staticmethod(native.control_renew),
        "control_close": staticmethod(native.control_close),
        "control_status": staticmethod(native.control_status),
        "control_receipt": staticmethod(native.control_receipt),
        "control_poll": staticmethod(native.control_poll),
        "control_service": staticmethod(native.control_service),
        "machine_events": staticmethod(native.machine_events),
        "machine_events_filtered": staticmethod(native.machine_events_filtered),
        "protocol_validate_frame": staticmethod(native.protocol_validate_frame),
        "protocol_decode_frame": staticmethod(native.protocol_decode_frame),
        "protocol_decode_signal": staticmethod(native.protocol_decode_signal),
        "protocol_encode_signal": staticmethod(native.protocol_encode_signal),
        "protocol_repair_frame": staticmethod(native.protocol_repair_frame),
        "protocol_make_frame": staticmethod(native.protocol_make_frame),
        "profile_role": staticmethod(native.profile_role),
        "profile_snapshot": staticmethod(native.profile_snapshot),
        "panic_context": staticmethod(native.panic_context),
        "panic_snapshot": staticmethod(native.panic_snapshot),
        "recipe_selected": staticmethod(native.recipe_selected),
        "shot_live_recipe": staticmethod(native.shot_live_recipe),
        "pump_strength_status": staticmethod(native.pump_strength_status),
        "pressure_status": staticmethod(getattr(
            native, "pressure_status", lambda: {})),
        "pump_interface_select": staticmethod(native.pump_interface_select),
        "pump_flow_configure": staticmethod(native.pump_flow_configure),
        "pump_flow_shot_fit": staticmethod(native.pump_flow_shot_fit),
        "pump_flow_learning_commit": staticmethod(native.pump_flow_learning_commit),
        "pump_strength_override": staticmethod(native.pump_strength_override),
        "pump_strength_reset": staticmethod(native.pump_strength_reset),
        "stop_input_snapshot": staticmethod(getattr(
            native, "stop_input_snapshot", lambda: None)),
        "recipe_page": staticmethod(native.recipe_page),
        "recipe_detail": staticmethod(native.recipe_detail),
        "recipe_profile_save": staticmethod(native.recipe_profile_save),
        "recipe_create": staticmethod(native.recipe_create),
        "recipe_revise": staticmethod(native.recipe_revise),
        "recipe_archive": staticmethod(native.recipe_archive),
        "recipe_select": staticmethod(native.recipe_select),
        "shot_page": staticmethod(native.shot_page),
        "shot_statistics_page": staticmethod(native.shot_statistics_page),
        "shot_detail": staticmethod(native.shot_detail),
        "shot_review": staticmethod(getattr(native, "shot_review", None)),
        "shot_samples": staticmethod(native.shot_samples),
        "shot_scale_events": staticmethod(native.shot_scale_events),
        "shot_pressure_events": staticmethod(native.shot_pressure_events),
        "shot_flow_debug_page": staticmethod(native.shot_flow_debug_page),
        "recording_samples": staticmethod(native.recording_samples),
        "recording_scale_events": staticmethod(
            native.recording_scale_events),
        "recording_pressure_events": staticmethod(
            native.recording_pressure_events),
        "job_payload": staticmethod(native.job_payload),
        "stop_learning_update": staticmethod(native.stop_learning_update),
        "stop_learning_reset": staticmethod(native.stop_learning_reset),
        "stop_learning_status": staticmethod(native.stop_learning_status),
        "stop_learning_completion": staticmethod(
            native.stop_learning_completion),
        "temperature_learning_reset": staticmethod(getattr(
            native, "temperature_learning_reset", None)),
        "brew_replace": staticmethod(native.brew_replace),
        "brew_configure": staticmethod(native.brew_configure),
        "brew_steam_configure": staticmethod(native.brew_steam_configure),
        "brew_preheat_configure": staticmethod(native.brew_preheat_configure),
        "brew_arm": staticmethod(native.brew_arm),
        "brew_weight_stop": staticmethod(native.brew_weight_stop),
        "brew_output_stop": staticmethod(native.brew_output_stop),
        "brew_disarm": staticmethod(native.brew_disarm),
        "brew_unload": staticmethod(native.brew_unload),
        "brew_update_begin": staticmethod(native.brew_update_begin),
        "brew_update_end": staticmethod(native.brew_update_end),
        "brew_asset_prepare": staticmethod(native.brew_asset_prepare),
        "brew_asset_begin": staticmethod(native.brew_asset_begin),
        "brew_asset_write": staticmethod(native.brew_asset_write),
        "brew_asset_commit": staticmethod(native.brew_asset_commit),
        "brew_asset_abort": staticmethod(native.brew_asset_abort),
        "brew_revoke": staticmethod(native.brew_revoke),
        "brew_status": staticmethod(native.brew_status),
        "clock_sync_set_connected": staticmethod(
            native.clock_sync_set_connected),
        "clock_sync_status": staticmethod(native.clock_sync_status),
    })()


def _read_small_file(path, limit):
    with open(path, "rb") as source:
        value = source.read(limit + 1)
    if len(value) > limit:
        raise ValueError("%s exceeds the configured size limit" % path)
    return value


def _wake_asyncio_main_task():
    if _TRANSPORT is not None:
        _TRANSPORT._wake_asyncio_main_task()


def _load_identity():
    global _UI_WAKE_FLAG
    global _CLOCK_SYNC_NATIVE
    global _PROFILE, _PROFILE_REVISION, _RUNTIME_ID, _RELEASE_ID, _TRANSPORT, _CONTROL, _MACHINE_DATA, _WLAN, _SCALE, _POWER
    global _SSID, _WIFI_PASSWORD, _WORKSPACE, _DISPLAY_UI, _DISPLAY_UI_ERROR
    global _FIRMWARE_VERSION, _BREW_TEMP, _PREFERENCES
    global _BREW_TEMP_UI, _BREW_TEMP_ERROR
    global _TASK_VIEW, _WAKE
    global _ESP32_TASK_INFO, _RESOURCE_HISTORY_SAMPLER
    global _RESOURCE_HISTORY_STORAGE_READY, _RESOURCE_HISTORY_DISABLED
    global _RESOURCE_BOOT_ID
    register_active_management_service(None)
    boot_log("main:identity:start")
    raw = _read_small_file(PROFILE_PATH, MAX_PROFILE_BYTES)
    _PROFILE = decode_profile(raw)
    _PROFILE_REVISION = profile_revision(raw)
    unique = ubinascii.hexlify(machine.unique_id()).decode()
    _RUNTIME_ID = unique + "-" + str(time.ticks_ms())
    try:
        _RESOURCE_BOOT_ID = ubinascii.hexlify(os.urandom(16)).decode()
    except Exception:
        # Resource CPU intervals must stay separate when a nonce source fails.
        _RESOURCE_BOOT_ID = None
    try:
        import esp32
        _ESP32_TASK_INFO = getattr(esp32, "idf_task_info", None)
    except Exception:
        _ESP32_TASK_INFO = None
    _RESOURCE_HISTORY_SAMPLER = ResourceHistorySampler(_ticks_diff)
    _RESOURCE_HISTORY_STORAGE_READY = False
    _RESOURCE_HISTORY_DISABLED = False
    import coffee_release
    _RELEASE_ID = coffee_release.release_id()
    _FIRMWARE_VERSION = coffee_release.version()
    if not isinstance(_RELEASE_ID, str) or len(_RELEASE_ID) != 64:
        raise ValueError("native release identity is invalid")
    boot_log("main:identity:profile-loaded", firmware_version=_FIRMWARE_VERSION,
             release_id=_RELEASE_ID)
    import coffee_uart
    boot_log("main:identity:native-imported")
    native_driver = _native_driver(coffee_uart)
    _CLOCK_SYNC_NATIVE = native_driver
    native_driver.panic_context(_RELEASE_ID, _RUNTIME_ID, _FIRMWARE_VERSION)
    _TRANSPORT = NativeTransport(_PROFILE, _PROFILE_REVISION, _RUNTIME_ID,
                                 native_driver, raw)
    _CONTROL = ControlService(_TRANSPORT)
    _UI_WAKE_FLAG = asyncio.ThreadSafeFlag()
    _CONTROL.bind_ui_wakeup(_UI_WAKE_FLAG)
    _CONTROL.bind_asyncio_wake_main_task(_wake_asyncio_main_task)
    _MACHINE_DATA = _CONTROL.machine_data
    try:
        _BREW_TEMP = BrewTemperatureService(
            _CONTROL, _TRANSPORT, _MACHINE_DATA, runtime_id=_RUNTIME_ID,
            start_worker=False, native_required=True)
        _PREFERENCES = _BREW_TEMP.preferences
        _BREW_TEMP.bind_ui_wakeup(_UI_WAKE_FLAG)
        _BREW_TEMP.bind_asyncio_wake_main_task(_wake_asyncio_main_task)
        register_active_management_service(_BREW_TEMP)
        target_profile = _BREW_TEMP.initial_target_profile()
        if target_profile is not None:
            try:
                _TRANSPORT.set_target_profile(target_profile)
            except Exception as exc:
                _BREW_TEMP.mark_target_mirror_failure(type(exc).__name__)
                _BREW_TEMP_ERROR = type(exc).__name__
            else:
                _BREW_TEMP_ERROR = None
        else:
            _BREW_TEMP_ERROR = _BREW_TEMP.status().get("storage_error")
        steam_target_profile = _BREW_TEMP.initial_steam_target_profile()
        if steam_target_profile is not None:
            try:
                _TRANSPORT.set_steam_target_profile(steam_target_profile)
            except Exception as exc:
                _BREW_TEMP.mark_steam_target_mirror_failure(
                    type(exc).__name__)
                _BREW_TEMP_ERROR = type(exc).__name__
    except Exception as exc:
        _BREW_TEMP = None
        _PREFERENCES = None
        register_active_management_service(None)
        _BREW_TEMP_ERROR = type(exc).__name__
    initial_display_rotation = 1
    if _PREFERENCES is not None:
        try:
            initial_display_rotation = _PREFERENCES.display_rotation_snapshot().get(
                "rotation", 1)
        except Exception as exc:
            boot_log("main:display-rotation-load-failed",
                     error=type(exc).__name__)
    try:
        _TRANSPORT.display_rotation_initialize(initial_display_rotation)
    except Exception as exc:
        boot_log("main:display-rotation-configure-failed",
                 error=type(exc).__name__)
    boot_log("main:identity:data-plane-starting")
    _TRANSPORT.start_data_plane()
    boot_log("main:identity:data-plane-started")
    try:
        _CONTROL.restore_target_flow_settings()
    except Exception as exc:
        boot_log("main:target-flow-settings-restore-failed",
                 error=type(exc).__name__)
    if _BREW_TEMP is not None:
        try:
            _BREW_TEMP.start()
        except Exception as exc:
            _BREW_TEMP_ERROR = type(exc).__name__
            _BREW_TEMP.fail_safe("service_start_failed")
    _WLAN = network.WLAN(network.STA_IF)
    _WLAN.active(True)
    try:
        from coffee_secrets import SSID, WIFI_PASSWORD
    except ImportError:
        SSID, WIFI_PASSWORD = "", ""
    if not isinstance(SSID, str) or not isinstance(WIFI_PASSWORD, str) or \
            len(SSID) > 32 or len(WIFI_PASSWORD) > 64:
        raise ValueError("Wi-Fi settings are invalid")
    _SSID, _WIFI_PASSWORD = SSID, WIFI_PASSWORD
    try:
        from workspace_secrets import TOKEN
    except Exception:
        TOKEN = ""
    if not isinstance(TOKEN, str) or len(TOKEN) != 64 or \
            any(char not in "0123456789abcdef" for char in TOKEN):
        raise ValueError("controller token is missing or invalid")
    try:
        import coffee_ble
        _SCALE = ScaleService(coffee_ble, runtime_id=_RUNTIME_ID)
    except Exception as exc:
        _SCALE = ScaleService(None, error=type(exc).__name__)
    if _CONTROL is not None:
        _CONTROL.bind_flow_calibration_scale_provider(
            lambda: _SCALE.status() if _SCALE is not None else {})
    _WAKE = WakeService(_RUNTIME_ID)
    _WAKE.start()
    _initialize_machine_power_service()
    _TASK_VIEW = None
    if _BREW_TEMP is not None:
        try:
            _TASK_VIEW = TaskView(_BREW_TEMP, _TRANSPORT, _RUNTIME_ID,
                power=_POWER.request_switch,
                activity=lambda: _POWER.note_interaction(
                    _RUNTIME_ID, "task-view") if _POWER is not None else None)
        except Exception:
            _TASK_VIEW = None
    _BREW_TEMP_UI = None
    if _BREW_TEMP is not None:
        try:
            _BREW_TEMP_UI = BrewTemperatureUI(
                _BREW_TEMP, _TRANSPORT, _RUNTIME_ID,
                wake=lambda: _DISPLAY_UI.wake(10) if _DISPLAY_UI is not None else None,
                task_view=_TASK_VIEW)
            _BREW_TEMP_UI.start()
        except Exception as exc:
            _BREW_TEMP_ERROR = type(exc).__name__
            _BREW_TEMP_UI = None
    try:
        from display_ui_runtime import DisplayUIRuntime
        _DISPLAY_UI = DisplayUIRuntime(
            _TRANSPORT, _RUNTIME_ID, _RELEASE_ID, _FIRMWARE_VERSION,
            wifi_provider=lambda: bool(_WLAN is not None and _WLAN.isconnected()),
            snapshot_provider=_display_snapshot,
            rotation_settings=_PREFERENCES)
        _DISPLAY_UI_ERROR = None
    except Exception as exc:
        # A user UI/storage issue must not stop controller or UART startup.
        _DISPLAY_UI = None
        _DISPLAY_UI_ERROR = type(exc).__name__
    boot_log("main:identity:workspace-starting")
    _WORKSPACE = Workspace(_RUNTIME_ID, _TRANSPORT, _state_snapshot,
                           _PROFILE, _PROFILE_REVISION,
                           display_ui=_DISPLAY_UI, control_service=_CONTROL,
                           machine_data=_MACHINE_DATA,
                           brew_temperature=_BREW_TEMP,
                           preferences=_PREFERENCES,
                           brew_temperature_ui=_BREW_TEMP_UI,
                           scale_service=_SCALE)
    _WORKSPACE.start()
    if _DISPLAY_UI is not None:
        _DISPLAY_UI.start()
    _RESOURCE_HISTORY_SAMPLER.configure(
        {"runtime_id": _RUNTIME_ID, "boot_id": _RESOURCE_BOOT_ID,
         "firmware_version": _FIRMWARE_VERSION, "release_id": _RELEASE_ID,
         "profile_revision": _PROFILE_REVISION,
         "control_stack_bytes": CONTROL_WORKER_STACK_BYTES},
        network_provider=_network_state,
        control_provider=getattr(_CONTROL, "owner_status", None),
        task_profile_provider=getattr(_TRANSPORT,
                                      "resource_task_snapshot", None),
        task_info_provider=_ESP32_TASK_INFO,
        heap_provider=getattr(_TRANSPORT, "resource_heap_snapshot", None),
        wall_time_provider=getattr(time, "time", None),
        monotonic_us_provider=_monotonic_us)
    try:
        diagnostics = _TRANSPORT.data_status()
    except Exception:
        diagnostics = {}
    boot_log("main:identity:workspace-started", ui_error=_DISPLAY_UI_ERROR,
             internal_heap_free=diagnostics.get("internal_heap_free_bytes"),
             internal_heap_largest=diagnostics.get("internal_heap_largest_free_block"))
    return TOKEN


def _network_state():
    connected = bool(_WLAN is not None and _WLAN.isconnected())
    address = None
    rssi = None
    clock_sync = None
    if connected:
        try:
            address = _WLAN.ifconfig()[0]
        except Exception:
            address = None
        try:
            rssi = _WLAN.status("rssi")
        except Exception:
            rssi = None
    if _CLOCK_SYNC_NATIVE is not None:
        try:
            status = _CLOCK_SYNC_NATIVE.clock_sync_status()
            clock_sync = {
                "running": bool(status & _CLOCK_SYNC_STATUS_RUNNING),
                "synchronized": bool(status & _CLOCK_SYNC_STATUS_SYNCHRONIZED),
                "last_error": _CLOCK_SYNC_ERROR,
            }
        except Exception:
            clock_sync = {"running": False, "synchronized": False,
                          "last_error": "status_unavailable"}
    return {"configured": bool(_SSID), "connected": connected,
            "address": address, "rssi": rssi, "last_error": _WIFI_ERROR,
            "clock_sync": clock_sync}


def _strongest_wifi_bssid():
    try:
        configured_ssid = _SSID.encode()
        strongest_bssid = None
        strongest_rssi = None
        for access_point in _WLAN.scan():
            if len(access_point) < 4 or access_point[0] != configured_ssid:
                continue
            bssid = access_point[1]
            rssi = access_point[3]
            if bssid and (strongest_rssi is None or rssi > strongest_rssi):
                strongest_bssid = bssid
                strongest_rssi = rssi
        return strongest_bssid
    except Exception:
        # An unavailable scan falls back to the existing SSID-based connect.
        return None


def _display_geometry(snapshot):
    rotation = snapshot.get("display_rotation", 1) \
        if isinstance(snapshot, dict) else 1
    if isinstance(rotation, bool) or not isinstance(rotation, int) or \
            not 0 <= rotation <= 3:
        rotation = 1
    width, height = _display_dimensions.dimensions_for_rotation(rotation)
    generation = snapshot.get("display_geometry_generation", 0) \
        if isinstance(snapshot, dict) else 0
    if isinstance(generation, bool) or not isinstance(generation, int) or \
            generation < 0:
        generation = 0
    return {"rotation": rotation, "width": width, "height": height,
            "generation": generation}


def _display_snapshot():
    """Edit-time layout inputs. Live telemetry stays in the native owner."""
    value = _TRANSPORT.snapshot() if _TRANSPORT is not None else {}
    value["display_geometry"] = _display_geometry(value)
    ui = _BREW_TEMP_UI
    if ui is not None and ui._page == "settings":
        state = _BREW_TEMP.status()
        value["brew_temperature"] = state
        value["brew_temperature_ui"] = ui.snapshot(state)
    else:
        value["brew_temperature_ui"] = {"page": "monitor"}
    return value


def _state_snapshot():
    task_view = globals().get("_TASK_VIEW")
    wake_service = globals().get("_WAKE")
    power_service = globals().get("_POWER")
    brew_state = _BREW_TEMP.status() if _BREW_TEMP is not None else {
        "available": False, "enabled": False,
        "reason": _BREW_TEMP_ERROR or "service_unavailable"}
    if _BREW_TEMP_UI is not None:
        brew_ui_state = _BREW_TEMP_UI.status(
            brew_state if _BREW_TEMP is not None else None)
    else:
        brew_ui_state = {"page": "monitor", "touch_available": False}
    try:
        scale_state = _SCALE.status() if _SCALE is not None else {
            "state": "unavailable", "connected": False,
            "sample_valid": False, "sample_fresh": False}
    except Exception as exc:
        scale_state = {"state": "unavailable", "stage": "status",
                       "error": type(exc).__name__, "connected": False,
                       "sample_valid": False, "sample_fresh": False}
    try:
        usb_ota_poc = _TRANSPORT.usb_ota_poc_status()
    except Exception as exc:
        usb_ota_poc = {"lookup": "error", "error": type(exc).__name__}
    return {
        "schema": "coffee-controller-state-v1",
        "runtime_id": _RUNTIME_ID,
        "profile_revision": _PROFILE_REVISION,
        "release_id": _RELEASE_ID,
        "usb_ota_poc": usb_ota_poc,
        "firmware_version": _FIRMWARE_VERSION,
        "machine": _MACHINE_DATA.snapshot(),
        "brew_temperature": brew_state,
        "brew_temperature_ui": brew_ui_state,
        "task_view": task_view.status() \
            if task_view is not None else None,
        "wake": wake_service.status() if wake_service is not None else {
            "configured": False, "state": "unavailable"},
        "machine_power": power_service.status()
            if power_service is not None else {"state": "unavailable"},
        "transport": _TRANSPORT.status(),
        "data_plane": _TRANSPORT.data_status(),
        "scale": scale_state,
        "pressure": _pressure_status_snapshot(),
        "control_service_error": _CONTROL_ERROR,
        "control_worker": _CONTROL.owner_status() if _CONTROL is not None else {
            "state": "unavailable", "error": "service_unavailable"},
        "display_ui": _DISPLAY_UI.status() if _DISPLAY_UI is not None else {
            "available": False, "error": _DISPLAY_UI_ERROR},
        "network": _network_state(),
        "supervision": {"last_error": _LAST_ERROR},
        "release_cache": dict(_RELEASE_CACHE_STATUS),
    }


def _initialize_machine_power_service():
    global _POWER
    _POWER = MachinePowerService(
        _RUNTIME_ID,
        machine_snapshot=lambda: _TRANSPORT.stop_input_snapshot(),
        manual_snapshot=lambda: _CONTROL.manual_snapshot()
            if _CONTROL is not None else {"available": False})
    return _POWER


def _start_machine_power_service():
    power_service = globals().get("_POWER")
    return power_service.start() if power_service is not None else False


def _bind_service_providers():
    scale_status = getattr(_SCALE, "status", None)
    bind_scale = getattr(_MACHINE_DATA, "bind_scale_provider", None)
    if callable(bind_scale) and callable(scale_status):
        try:
            bind_scale(scale_status)
        except Exception:
            pass

    refresh_baseline = getattr(_DISPLAY_UI, "refresh_baseline", None)
    if callable(refresh_baseline):
        try:
            refresh_baseline()
        except Exception:
            pass

    bind_output_stop_scale = getattr(
        _CONTROL, "bind_output_stop_scale_provider", None)
    if callable(bind_output_stop_scale) and callable(scale_status):
        try:
            bind_output_stop_scale(scale_status)
        except Exception:
            pass

    display = _DISPLAY_UI
    if display is not None and not getattr(
            display, "_output_stop_snapshot_bound", False):
        snapshot_provider = getattr(display, "snapshot_provider", None)
        output_stop_status = getattr(_CONTROL, "output_stop_snapshot", None)
        if callable(snapshot_provider) and callable(output_stop_status):
            def _snapshot_with_output_stop(original=snapshot_provider,
                                           control=_CONTROL):
                value = original()
                if isinstance(value, dict):
                    value = dict(value)
                    value["output_stop"] = control.output_stop_snapshot(False)
                return value
            try:
                display.snapshot_provider = _snapshot_with_output_stop
                display._output_stop_snapshot_bound = True
            except Exception:
                pass


async def _serve_controller(token):
    _bind_service_providers()
    return await serve(token, _TRANSPORT, _state_snapshot, _WORKSPACE,
        brew_temperature=_BREW_TEMP,
        live_state_provider=_live_state_snapshot,
        task_view=_TASK_VIEW, wake_service=_WAKE,
        machine_power_service=_POWER,
        preferences_service=_PREFERENCES,
        control_service=_CONTROL, scale_service=_SCALE,
        host="0.0.0.0", port=80, ui_root=None)


def _live_state_snapshot():
    task_view = globals().get("_TASK_VIEW")
    try:
        network_connected = bool(_WLAN is not None and _WLAN.isconnected())
    except Exception:
        network_connected = None
    try:
        scale_state = _SCALE.status() if _SCALE is not None else {
            "state": "unavailable", "connected": False,
            "sample_valid": False, "sample_fresh": False}
    except Exception as exc:
        scale_state = {"state": "unavailable", "stage": "status",
                       "error": type(exc).__name__, "connected": False,
                       "sample_valid": False, "sample_fresh": False}
    return {
        "schema": "coffee-controller-state-v1",
        "runtime_id": _RUNTIME_ID,
        "profile_revision": _PROFILE_REVISION,
        "release_id": _RELEASE_ID,
        "firmware_version": _FIRMWARE_VERSION,
        "machine": _MACHINE_DATA.live_snapshot(),
        "network": {"connected": network_connected},
        "task_view": task_view.status(packed_traces=True) \
            if task_view is not None and _BREW_TEMP is not None else None,
        "machine_power": _POWER.status()
            if _POWER is not None else {"state": "unavailable"},
        "transport": _TRANSPORT.live_status(),
        "data_plane": _TRANSPORT.live_data_status(),
        "scale": scale_state,
        "pressure": _pressure_status_snapshot(),
    }


def _pressure_status_snapshot():
    transport = globals().get("_TRANSPORT")
    try:
        return transport.pressure_status() if transport is not None else {
            "state": "unavailable", "bus_available": False,
            "connected": False, "sample_valid": False,
            "sample_fresh": False, "quality_flags": 0}
    except Exception as exc:
        return {"state": "unavailable", "stage": "status",
                "error": type(exc).__name__, "bus_available": False,
                "connected": False, "sample_valid": False,
                "sample_fresh": False, "quality_flags": 0}


def _ticks_diff(later, earlier):
    return time.ticks_diff(later, earlier) if hasattr(time, "ticks_diff") else later - earlier


def _monotonic_us():
    return time.ticks_us() if hasattr(time, "ticks_us") else \
        time.monotonic_ns() // 1000


def _maybe_record_resource_history(machine_snapshot, scale_status):
    global _RESOURCE_HISTORY_STORAGE_READY, _RESOURCE_HISTORY_DISABLED
    sampler = _RESOURCE_HISTORY_SAMPLER
    if sampler is None or _RESOURCE_HISTORY_DISABLED or _TRANSPORT is None:
        return
    now_ms = time.ticks_ms()
    reason = sampler.due(now_ms, _RESOURCE_HISTORY_STORAGE_READY, scale_status)
    if reason is None:
        return
    started_us = _monotonic_us()
    sampler.attempted(now_ms, reason)
    try:
        diagnostics = _TRANSPORT.data_status()
    except Exception:
        _RESOURCE_HISTORY_STORAGE_READY = False
        sampler.attempted(now_ms, "storage_probe")
        return
    if diagnostics.get("storage_state") != "ready":
        _RESOURCE_HISTORY_STORAGE_READY = False
        sampler.attempted(now_ms, "storage_probe")
        return
    _RESOURCE_HISTORY_STORAGE_READY = True
    if diagnostics.get("resource_history_state") != 1:
        _RESOURCE_HISTORY_DISABLED = True
        return
    if reason == "storage_probe":
        reason = sampler.due(now_ms, True, scale_status)
        if reason is None:
            return
    try:
        line = sampler.build_line(
            diagnostics, machine_snapshot, scale_status, reason,
            machine_on=getattr(_TASK_VIEW, "_machine_on", None))
        _TRANSPORT.resource_history_submit(line)
    except Exception:
        sampler.finish_producer(max(0, _monotonic_us() - started_us))
        return
    sampler.finish_producer(max(0, _monotonic_us() - started_us))
    sampler.admitted(now_ms, reason, scale_status)


async def _supervise_transport():
    global _LAST_ERROR, _LAST_START_MS
    auto_start = _PROFILE.get("mode") == "bench" and \
        _PROFILE.get("machine_io_enabled") is True
    while True:
        if auto_start:
            try:
                status = _TRANSPORT.status()
                now = time.ticks_ms()
                if status.get("state") in ("stopped", "fault") and \
                        _ticks_diff(now, _LAST_START_MS) >= 5000:
                    _LAST_START_MS = now
                    _TRANSPORT.start(_PROFILE_REVISION)
                    _LAST_ERROR = None
                elif status.get("state") == "starting":
                    pass
            except NativeTransportError as exc:
                _LAST_ERROR = {"code": exc.code, "message": exc.message}
        await asyncio.sleep_ms(500)


def _update_clock_sync(connected):
    global _CLOCK_SYNC_LINK, _CLOCK_SYNC_LAST_ATTEMPT_MS, _CLOCK_SYNC_ERROR
    if _CLOCK_SYNC_NATIVE is None:
        return
    connected = bool(connected)
    if connected == _CLOCK_SYNC_LINK:
        return
    now = time.ticks_ms()
    if connected and _CLOCK_SYNC_LAST_ATTEMPT_MS is not None and \
            _ticks_diff(now, _CLOCK_SYNC_LAST_ATTEMPT_MS) < \
            _CLOCK_SYNC_RETRY_INTERVAL_MS:
        return
    _CLOCK_SYNC_LAST_ATTEMPT_MS = now
    try:
        error = _CLOCK_SYNC_NATIVE.clock_sync_set_connected(connected)
    except Exception as exc:
        error = type(exc).__name__
    if error:
        _CLOCK_SYNC_ERROR = error
        return
    _CLOCK_SYNC_LINK = connected
    _CLOCK_SYNC_ERROR = None
    if not connected:
        _CLOCK_SYNC_LAST_ATTEMPT_MS = None


async def _supervise_network():
    global _LAST_WIFI_START, _WIFI_ERROR, _WIFI_CONNECT_ATTEMPTS
    global _WIFI_SELECTED_BSSID, _WIFI_SELECTED_BSSID_START_MS
    if not _SSID:
        return
    while True:
        connected = bool(_WLAN is not None and _WLAN.isconnected())
        _update_clock_sync(connected)
        if connected:
            _WIFI_SELECTED_BSSID = None
        elif _WLAN is not None:
            now = time.ticks_ms()
            settle_selected = _WIFI_SELECTED_BSSID is not None and \
                _ticks_diff(now, _WIFI_SELECTED_BSSID_START_MS) < \
                _WIFI_BSSID_SETTLE_MS
            if not settle_selected and _ticks_diff(now, _LAST_WIFI_START) >= \
                    _WIFI_RETRY_INTERVAL_MS:
                _LAST_WIFI_START = now
                bssid = None
                if _WIFI_CONNECT_ATTEMPTS:
                    try:
                        _WLAN.disconnect()
                    except Exception as exc:
                        _WIFI_ERROR = type(exc).__name__
                    else:
                        bssid = _strongest_wifi_bssid()
                else:
                    # boot.py leaves the station active but deliberately
                    # unassociated so the first selection uses this same scan.
                    bssid = _strongest_wifi_bssid()
                _WIFI_CONNECT_ATTEMPTS += 1
                try:
                    if bssid is None:
                        _WLAN.connect(_SSID, _WIFI_PASSWORD)
                        _WIFI_SELECTED_BSSID = None
                    else:
                        _WLAN.connect(_SSID, _WIFI_PASSWORD, bssid=bssid)
                        _WIFI_SELECTED_BSSID = bssid
                        _WIFI_SELECTED_BSSID_START_MS = now
                    _WIFI_ERROR = None
                except OSError as exc:
                    _WIFI_SELECTED_BSSID = None
                    _WIFI_ERROR = type(exc).__name__
        await asyncio.sleep_ms(500)


def _control_worker_main():
    global _CONTROL_ERROR
    global _LAST_CONTROL_CYCLE_START_US
    _LAST_CONTROL_CYCLE_START_US = None
    skip_control_step = False
    try:
        _CONTROL.owner_started()
        register_profile_role = getattr(_TRANSPORT, "profile_role", None)
        try:
            if callable(register_profile_role):
                register_profile_role("control")
        except Exception:
            pass
        while True:
            started_us = _monotonic_us()
            previous_start_us = _LAST_CONTROL_CYCLE_START_US
            cycle_gap_us = None if previous_start_us is None else max(0,
                _ticks_diff(started_us, previous_start_us))
            _LAST_CONTROL_CYCLE_START_US = started_us
            release_started_us = started_us
            release_processed = _CONTROL.process_owner_release()
            release_finished_us = _monotonic_us()
            release_us = max(0, _ticks_diff(release_finished_us,
                                            release_started_us))
            request_started_us = release_finished_us
            request_kind = _CONTROL.process_owner_request()
            request_finished_us = _monotonic_us()
            request_us = max(0, _ticks_diff(request_finished_us,
                                            request_started_us))
            control_started_us = request_finished_us
            if request_kind == "step":
                # A workspace-requested step runs inside the request drain.
                # Attribute its elapsed time to the same control-step metric.
                control_step_us = request_us
                request_us = 0
            elif skip_control_step and not release_processed and \
                    not request_kind:
                control_step_us = 0
            else:
                _CONTROL.step(16)
                control_finished_us = _monotonic_us()
                control_step_us = max(0, _ticks_diff(control_finished_us,
                                                     control_started_us))
            skip_control_step = False
            now_ms = time.ticks_ms()
            brew_temperature_us = 0
            finished_us = _monotonic_us()
            duration_us = max(0, _ticks_diff(finished_us, started_us))
            _CONTROL.record_owner_step(now_ms, duration_us,
                duration_us > 5000,
                (release_us, request_us, control_step_us,
                 brew_temperature_us), cycle_gap_us)
            _CONTROL_ERROR = None
            if _CONTROL._wait_for_owner_work():
                skip_control_step = _CONTROL._owner_last_wake_reasons == \
                    CONTROL_OWNER_WAKE_UI
                _LAST_CONTROL_CYCLE_START_US = None
                continue
    except Exception as exc:
        _CONTROL_ERROR = type(exc).__name__
        _CONTROL.owner_failed(exc)


def _start_control_worker():
    global _CONTROL_ERROR
    if _CONTROL is None:
        _CONTROL_ERROR = "control_service_unavailable"
        return False
    state = _CONTROL.owner_status().get("state")
    if state in ("starting", "ready"):
        return True
    if state != "stopped" or _thread is None or not _CONTROL.owner_starting():
        error = RuntimeError("control worker thread is unavailable")
        _CONTROL_ERROR = type(error).__name__
        _CONTROL.owner_failed(error)
        return False
    try:
        # Manual commands and an eight-step callback used 6,660 bytes on the
        # device. Keep room for that peak and MicroPython's 1 KiB guard.
        previous_stack_size = _thread.stack_size(CONTROL_WORKER_STACK_BYTES)
        try:
            _thread.start_new_thread(_control_worker_main, ())
        finally:
            _thread.stack_size(previous_stack_size)
        return True
    except Exception as exc:
        _CONTROL_ERROR = type(exc).__name__
        _CONTROL.owner_failed(exc)
        return False


async def _service_touch_ui():
    wake_flag = _UI_WAKE_FLAG
    if wake_flag is None:
        return
    while True:
        more_touch = False
        resource_deadline = None
        try:
            if _BREW_TEMP_UI is not None:
                _BREW_TEMP_UI.step(return_status=False)
                more_touch = _BREW_TEMP_UI.has_pending_touch_backlog()
            if _DISPLAY_UI is not None:
                _DISPLAY_UI.service()
            if _RESOURCE_HISTORY_SAMPLER is not None and not _RESOURCE_HISTORY_DISABLED:
                scale = _SCALE.status() if _SCALE is not None else {}
                now_ms = time.ticks_ms()
                if _RESOURCE_HISTORY_SAMPLER.due(now_ms, _RESOURCE_HISTORY_STORAGE_READY, scale) is not None:
                    _maybe_record_resource_history(_TRANSPORT.snapshot(), scale)
                resource_deadline = _RESOURCE_HISTORY_SAMPLER.next_deadline_ms(
                    time.ticks_ms(), _RESOURCE_HISTORY_STORAGE_READY, scale)
        except Exception:
            pass
        if more_touch:
            continue
        timeout_ms = _BREW_TEMP_UI.next_deadline_ms() \
            if _BREW_TEMP_UI is not None else None
        if resource_deadline is not None:
            timeout_ms = resource_deadline if timeout_ms is None else min(timeout_ms, resource_deadline)
        if timeout_ms is None:
            await wake_flag.wait()
            continue
        try:
            await asyncio.wait_for_ms(wake_flag.wait(), timeout_ms)
        except Exception as exc:
            if type(exc).__name__ != "TimeoutError":
                raise


async def _cleanup_confirmed_release_cache():
    global _RELEASE_CACHE_STATUS
    _RELEASE_CACHE_STATUS = {
        "state": "running", "reason": None, "deleted_count": 0,
        "failed_count": 0, "attempts": 0, "retry_on_next_boot": False,
    }
    attempts = 0
    try:
        poc_status = _TRANSPORT.usb_ota_poc_status()
    except Exception as exc:
        outcome = {"state": "failed", "reason": type(exc).__name__,
                   "deleted": [], "failed": []}
        attempts = 1
    else:
        lookup = poc_status.get("lookup") if isinstance(poc_status, dict) else None
        if lookup == "present":
            outcome = None
            for attempt in range(2):
                attempts = attempt + 1
                try:
                    outcome = release_cache.retain_poc_confirmed_releases(
                        _RELEASE_ID, poc_status)
                except Exception as exc:
                    outcome = {"state": "failed", "reason": type(exc).__name__,
                               "deleted": [], "failed": []}
                if outcome.get("state") not in ("failed", "partial") or \
                        attempt != 0:
                    break
                await asyncio.sleep_ms(250)
        elif lookup == "absent":
            # Keep the original journal-backed retention path for devices that
            # have not provisioned the dual-slot POC record.
            outcome = None
            for attempt in range(2):
                attempts = attempt + 1
                try:
                    status = _TRANSPORT.ota_status()
                    outcome = release_cache.retain_confirmed_releases(
                        _RELEASE_ID,
                        status.get("release_id"),
                        status.get("previous_release_id"),
                        status.get("journal_phase"))
                except Exception as exc:
                    outcome = {"state": "failed", "reason": type(exc).__name__,
                               "deleted": [], "failed": []}
                if outcome.get("state") not in ("failed", "partial") or \
                        attempt != 0:
                    break
                await asyncio.sleep_ms(250)
        else:
            outcome = {"state": "skipped", "reason": "poc_status_unknown",
                       "deleted": [], "failed": []}
            attempts = 1

    _RELEASE_CACHE_STATUS = {
        "state": outcome.get("state"),
        "reason": outcome.get("reason"),
        "deleted_count": len(outcome.get("deleted", ())),
        "failed_count": len(outcome.get("failed", ())),
        "attempts": attempts,
        "retry_on_next_boot": outcome.get("state") in ("failed", "partial"),
    }


async def _confirm_pending_image():
    global _LAST_ERROR
    stable_since = None
    last_gate = None
    last_error = None
    boot_log("main:confirmation:start")
    while True:
        try:
            transport = _TRANSPORT.status()
            data_plane = _TRANSPORT.data_status()
            workspace = _WORKSPACE.status()
            gate = (server_ready(), workspace.get("state"),
                    workspace.get("last_error"), transport.get("state"),
                    data_plane.get("storage_state"), data_plane.get("storage_error"))
            if gate != last_gate:
                boot_log("main:confirmation:gate", gate=gate,
                         internal_heap_free=data_plane.get("internal_heap_free_bytes"))
                last_gate = gate
            if healthy_for_confirmation(
                    server_ready(), workspace, transport, data_plane,
                    _PROFILE.get("machine_io_enabled") is True):
                now = time.ticks_ms()
                if stable_since is None:
                    stable_since = now
                elif _ticks_diff(now, stable_since) >= 5000:
                    confirmation = _TRANSPORT.confirm_boot(_RELEASE_ID)
                    job_id = confirmation["job_id"]
                    boot_log("main:confirmation:queued", job_id=job_id)
                    confirmation_started = time.ticks_ms()
                    last_status_sample = None
                    last_progress_signature = None
                    progress_logs = 0
                    stall_30_logged = False
                    stall_120_logged = False
                    while True:
                        result = _TRANSPORT.boot_confirmation_status(job_id)
                        sample_now = time.ticks_ms()
                        elapsed_ms = _ticks_diff(sample_now, confirmation_started)
                        if last_status_sample is None or _ticks_diff(
                                sample_now, last_status_sample) >= \
                                _CONFIRMATION_STATUS_SAMPLE_MS:
                            last_status_sample = sample_now
                            data_plane = None
                            telemetry_error = None
                            try:
                                data_plane = _TRANSPORT.data_status()
                            except Exception as diagnostic_exc:
                                telemetry_error = type(diagnostic_exc).__name__
                            operation = (
                                str(data_plane.get("storage_operation") or "idle")[:48]
                                if data_plane is not None else "unavailable")
                            job_state = str(result.get("state", "unknown"))[:16]
                            signature = (operation, job_state, telemetry_error)
                            if signature != last_progress_signature:
                                if progress_logs < _MAX_CONFIRMATION_PROGRESS_LOGS:
                                    boot_log(
                                        "main:confirmation:progress",
                                        job_id=job_id, elapsed_ms=elapsed_ms,
                                        operation=operation, job_state=job_state,
                                        storage_stack_min_free_bytes=(
                                            data_plane.get(
                                                "storage_stack_min_free_bytes")
                                            if data_plane is not None else None),
                                        internal_heap_free_bytes=(
                                            data_plane.get("internal_heap_free_bytes")
                                            if data_plane is not None else None),
                                        internal_heap_largest_free_block=(
                                            data_plane.get(
                                                "internal_heap_largest_free_block")
                                            if data_plane is not None else None),
                                        telemetry_error=telemetry_error)
                                    progress_logs += 1
                                last_progress_signature = signature
                            for stall_after_ms in _CONFIRMATION_STALL_LOG_MS:
                                already_logged = (
                                    stall_30_logged if stall_after_ms == 30000 else
                                    stall_120_logged)
                                if elapsed_ms < stall_after_ms or already_logged:
                                    continue
                                boot_log(
                                    "main:confirmation:stall",
                                    job_id=job_id, elapsed_ms=elapsed_ms,
                                    stall_after_ms=stall_after_ms,
                                    operation=operation, job_state=job_state,
                                    storage_stack_min_free_bytes=(
                                        data_plane.get(
                                            "storage_stack_min_free_bytes")
                                        if data_plane is not None else None),
                                    internal_heap_free_bytes=(
                                        data_plane.get("internal_heap_free_bytes")
                                        if data_plane is not None else None),
                                    internal_heap_largest_free_block=(
                                        data_plane.get(
                                            "internal_heap_largest_free_block")
                                        if data_plane is not None else None),
                                    telemetry_error=telemetry_error)
                                if stall_after_ms == 30000:
                                    stall_30_logged = True
                                else:
                                    stall_120_logged = True
                        if result.get("state") == "completed":
                            _TRANSPORT.startup_confirmed()
                            boot_log("main:confirmation:complete", release_id=_RELEASE_ID)
                            await _cleanup_confirmed_release_cache()
                            return
                        if result.get("state") == "failed":
                            raise NativeTransportError(
                                "ota_confirmation_failed",
                                result.get("error", "native confirmation failed"))
                        await asyncio.sleep_ms(100)
            else:
                stable_since = None
        except Exception as exc:
            _LAST_ERROR = {"code": "ota_health_check_failed",
                           "message": str(exc)[:120]}
            error = (type(exc).__name__, str(exc)[:120])
            if error != last_error:
                boot_log("main:confirmation:error", error_type=error[0], message=error[1])
                last_error = error
            stable_since = None
        await asyncio.sleep_ms(250)


async def _run():
    global _LAST_ERROR
    boot_log("main:run:start")
    token = _load_identity()
    boot_log("main:run:identity-loaded")
    _start_control_worker()
    _start_machine_power_service()
    install_http_stream_transport()
    boot_log("main:run:http-installed")
    asyncio.create_task(_supervise_transport())
    asyncio.create_task(_supervise_network())
    asyncio.create_task(_service_touch_ui())
    boot_log("main:run:supervisors-started")
    while True:
        try:
            await _serve_controller(token)
            boot_log("main:run:http-ready")
            asyncio.create_task(_confirm_pending_image())
            break
        except Exception as exc:
            _LAST_ERROR = {"code": "http_start_failed", "message": str(exc)[:120]}
            boot_log("main:run:http-failed", error_type=type(exc).__name__,
                     message=str(exc)[:120])
            await asyncio.sleep_ms(2000)
    while True:
        await asyncio.sleep_ms(1000)


boot_log("main:module-import", reset_cause=machine.reset_cause())
try:
    asyncio.run(_run())
except Exception as exc:
    boot_log("main:fatal", message=str(exc)[:120])
    raise
