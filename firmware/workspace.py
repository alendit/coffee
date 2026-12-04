"""Queued, bounded workspace code mode for the CoreS3 controller."""
import json
try:
    import time as _sleep_time
except ImportError:
    _sleep_time = None

_sleep_ms_impl = getattr(_sleep_time, "sleep_ms", None) \
    if _sleep_time is not None else None
try:
    import _thread
except ImportError:
    _thread = None

try:
    from .source_catalog import workspace_controller_files
    from . import release_assets as _release_assets
    from . import workspace_framework as framework_module
    from .workspace_framework import PublishedArea, WorkspaceFramework
    from .coffee_control import describe_limits as control_limits
except ImportError:
    from source_catalog import workspace_controller_files
    import release_assets as _release_assets
    import workspace_framework as framework_module
    from workspace_framework import PublishedArea, WorkspaceFramework
    from coffee_control import describe_limits as control_limits


LIMITS = {
    "code_bytes": 4096,
    "request_body_bytes": 32768,
    "output_characters": 2048,
    "value_repr_characters": 512,
    "inspect_characters": 512,
    "queue_depth": 4,
    "retained_jobs": 8,
    "request_journal": 16,
    "retained_handles": 8,
    "contexts": 1,
}


class WorkspaceError(Exception):
    def __init__(self, code, message):
        self.code = code
        self.message = message

    def __str__(self):
        return self.message


def _valid_id(value, limit=96):
    if not isinstance(value, str) or not value or len(value) > limit:
        return False
    for char in value:
        number = ord(char)
        if not (48 <= number <= 57 or 65 <= number <= 90 or
                97 <= number <= 122 or char in "_-:"):
            return False
    return True


def _bounded_repr(value, limit):
    try:
        rendered = repr(value)
    except BaseException as exc:
        rendered = "<repr failed: %s>" % type(exc).__name__
    if len(rendered) <= limit:
        return rendered, False
    return rendered[:limit], True


class _Output:
    __slots__ = ("parts", "length", "truncated")

    def __init__(self):
        self.parts = []
        self.length = 0
        self.truncated = False

    def write(self, value):
        text = str(value)
        remaining = LIMITS["output_characters"] - self.length
        if remaining > 0 and len(self.parts) < 64:
            piece = text[:remaining]
            self.parts.append(piece)
            self.length += len(piece)
        if len(text) > remaining or len(self.parts) >= 64:
            self.truncated = True

    def value(self):
        return "".join(self.parts)


def _source_text(path):
    if _release_assets.available():
        return _release_assets.source_bytes(
            path.rsplit("/", 1)[-1], framework_module.MAX_SOURCE_BYTES).decode("utf-8")
    with open(path, "r") as source:
        return source.read(framework_module.MAX_SOURCE_BYTES + 1)


class Workspace:
    """A single interpreter worker with bounded jobs and volatile receipts."""

    def __init__(self, runtime_id, native, state_provider, profile,
                 profile_revision, workspace_id="controller", display_ui=None,
                 control_service=None, machine_data=None,
                 brew_temperature=None, brew_temperature_ui=None,
                 scale_service=None, preferences=None):
        self.workspace_id = workspace_id
        self.runtime_id = runtime_id
        self.native = native
        self.state_provider = state_provider
        self.profile = profile
        self.profile_revision = profile_revision
        self.display_ui = display_ui
        self.control_service = control_service
        self.machine_data = machine_data if machine_data is not None else \
            getattr(control_service, "machine_data", None)
        self.brew_temperature = brew_temperature
        self.brew_temperature_ui = brew_temperature_ui
        self.scale_service = scale_service
        self.preferences = preferences
        self.limits = dict(LIMITS)
        if _thread is None:
            raise WorkspaceError("thread_unavailable", "MicroPython thread support is required")
        self._lock = _thread.allocate_lock()
        self._queue = []
        self._jobs = []
        self._journal = []
        self._handles = []
        self._contexts = {"default": {"__name__": "coffee_workspace"}}
        self._next_job_id = 1
        self._next_handle_id = 1
        self._worker_started = False
        self._worker_state = "stopped"
        self._worker_error = None
        self._queue_high_water = 0
        self._requests_dropped = 0
        self.framework = self._build_framework()
        self._contexts["default"]["workspace"] = self.framework

    def target_flow_status(self):
        status = dict(self.native.pump_strength_status())
        control_status = getattr(self.control_service,
                                 "pump_flow_snapshot", None)
        persistence = None
        if callable(control_status):
            try:
                persistence = control_status(False)
            except Exception as exc:
                persistence = {"settings_persistence_state": "unavailable",
                    "settings_persistence_error": getattr(
                        exc, "code", "target_flow_status_unavailable")}
        if not isinstance(persistence, dict):
            persistence = {"settings_persistence":
                "stored across restarts; defaults used when no record exists",
                "settings_persistence_state": "unavailable",
                "settings_persistence_storage_state": "unavailable",
                "settings_persistence_error":
                    "target_flow_settings_service_unavailable"}
        for name in ("settings_persistence",
                     "settings_persistence_state",
                     "settings_persistence_storage_state",
                     "settings_persistence_error",
                     "settings_restore_error"):
            if name in persistence:
                status[name] = persistence[name]
        return status

    def configure_target_flow(self, settings, expected_revision):
        """Apply target-flow settings through the revision-fenced durable API."""
        update = getattr(self.control_service, "pump_flow_update", None)
        if not callable(update):
            raise WorkspaceError("pump_flow_unavailable",
                                 "target-flow settings service is unavailable")
        try:
            request_id = "workspace-flow-%d" % expected_revision
        except Exception:
            request_id = "workspace-flow-invalid"
        return update(self.runtime_id, "workspace",
                      request_id, expected_revision, settings)

    def display_rotation_status(self):
        preferences = self.preferences
        read_status = getattr(preferences, "display_rotation_status", None)
        if not callable(read_status):
            raise WorkspaceError("display_settings_unavailable",
                                 "display rotation settings are unavailable")
        return read_status()

    def display_rotation_request(self, request_id, rotation,
                                 expected_revision, runtime_id):
        preferences = self.preferences
        request = getattr(preferences, "display_rotation_request", None)
        if not callable(request):
            raise WorkspaceError("display_settings_unavailable",
                                 "display rotation settings are unavailable")
        return request(request_id, rotation, expected_revision, runtime_id)

    def _build_framework(self):
        workspace_source = globals().get("__file__", "/flash/workspace.py")
        framework_source = getattr(framework_module, "__file__",
                                   "/flash/workspace_framework.py")
        release_controller = workspace_source.rsplit("/", 1)[0]
        profile_view = json.loads(json.dumps(self.profile))
        source_readers = {
            "workspace.py": lambda: _source_text(workspace_source),
            "workspace_framework.py": lambda: _source_text(framework_source),
        }
        for name in workspace_controller_files():
            if name not in source_readers:
                source_readers[name] = lambda name=name: _source_text(
                    release_controller + "/" + name)
        display_ui_manager = getattr(self, "display_ui", None)
        machine = PublishedArea(
            "machine", "Machine state", "Shared prepared telemetry, original/output views and ordered subscriptions.",
            objects={"profile": profile_view},
            object_docs={"profile": {"name": "profile", "description":
                                     "Validated configured machine interfaces."}},
            operations={
                "snapshot": {"signature": "()", "summary":
                             "Return the newest prepared state; no control claim is needed.",
                             "callable": self.machine_snapshot},
                "events": {"signature": "(after_sequence=0, limit=16)",
                           "summary": "Read ordered original and selected frames from an independent bounded cursor.",
                           "callable": self.machine_events},
                "subscribe": {"signature": "(after_sequence=None, callback=None, signals=None, kinds=None, view='original', directions=None)",
                              "summary": "Register a bounded frame/signal/change/edge callback dispatched by control.step().",
                              "callable": self.machine_subscribe},
                "signals": {"signature": "()", "summary":
                            "Describe supported signals, evidence and reader limits.",
                            "callable": self.machine_describe}},
            examples=["workspace.area('machine').snapshot()",
                      "workspace.area('machine').events(after_sequence=0, limit=16)",
                      "workspace.area('machine').subscribe(callback=on_event, signals=['brew_button'], kinds=['rising'], view='original')"],
            constraints=["Snapshots are latest-value reads and never renew a controller lease.",
                         "Ordered readers use independent cursors; overwritten records and telemetry gaps are explicit.",
                         "Subscriptions default to the current tail; callbacks run only through control.step()."],
            source_refs=["workspace.py", "native_transport.py", "machine_data.py",
                         "native_transport_core.py",
                         "native_transport_profile.py",
                         "native_transport_events.py", "connection_state.py",
                         "connection_routes_machine.py", "lcc_protocol.py"])
        configuration = PublishedArea(
            "configuration", "Brew temperature settings",
            "Shared persisted temperature settings and heater-control preferences.",
            operations={
                "current": {"signature": "()", "summary":
                            "Read settings revision, runtime control status, and values.",
                            "callable": self.config_get},
                "set_target": {"signature": "(temperature_c)", "summary":
                               "Compatibility target update; returns the native mirror job.",
                               "callable": self.config_set_target},
                "update": {"signature": "(settings, expected_revision, request_id, runtime_id, enabled=None, steam_enabled=None, preheat_enabled=None)",
                           "summary": "Persist validated settings and optional independent brew, steam and preheat enable preferences.",
                           "callable": self.config_update},
                "set_enabled": {"signature": "(enabled, expected_revision, request_id, runtime_id)", "summary":
                                "Idempotently arm or disable runtime control without persisting enablement.",
                                "callable": self.config_set_enabled},
                "config_job": {"signature": "(config_job_id)", "summary":
                               "Read a settings persistence and target-mirror receipt.",
                               "callable": self.config_job},
                "job": {"signature": "(job_id)", "summary":
                        "Read an asynchronous native target-mirror job receipt.",
                        "callable": self.native.job},
            }, examples=["workspace.area('configuration').current()"],
            constraints=["Updates require the current revision and a unique request id.",
                          "Enable preferences persist separately from numeric settings; absent steam and preheat preferences default off.",
                          "The compatibility set_target call remains available."],
            source_refs=["connection.py", "native_transport.py",
                         "connection_core.py", "connection_routes_config.py",
                         "connection_waits.py", "native_transport_core.py",
                         "native_transport_profile.py", "brew_temperature.py",
                         "brew_temperature_config.py", "brew_temperature_storage.py",
                         "controller_preferences.py", "brew_temperature_settings.py",
                         "brew_temperature_worker.py",
                         "brew_temperature_lifecycle.py", "brew_temperature_control.py",
                         "brew_temperature_runtime.py", "brew_temperature_display.py",
                         "brew_temperature_ui.py"])
        health = PublishedArea(
            "health", "Health", "Native worker, transport, and supervision status.",
            operations={
                "snapshot": {"signature": "()", "summary":
                             "Return bounded controller health.",
                             "callable": self.health_snapshot},
                "runtime_profile": {"signature": "()", "summary":
                                     "Measure per-task CPU shares since the previous profile sample.",
                                     "callable": self.native.runtime_profile_snapshot},
            },
            examples=["workspace.area('health').snapshot()",
                      "workspace.area('health').runtime_profile()"],
            constraints=[
                "The first profile sample establishes a baseline; task creation or deletion marks an interval incomplete.",
                "CPU shares include idle tasks, are normalized across both cores, and charge interrupt time to the interrupted task.",
                "UART timing measures RX-read to TX FIFO enqueue and excludes wire time."],
            source_refs=["connection.py", "connection_core.py",
                         "connection_routes_config.py", "native_transport.py",
                         "native_transport_core.py", "native_transport_profile.py",
                         "coffee_control_owner_queue.py", "workspace.py"])
        logs = PublishedArea(
            "logs", "Capture logs", "Bounded capture catalog and ranged reads.",
            operations={
                "uart_capture_settings": {"signature": "(enabled=None)", "summary":
                                          "Read or persist raw UART logging; default off. Telemetry and shot recording remain active.",
                                          "callable": self.native.uart_capture_settings},
                "flow_debug_capture_settings": {"signature": "(enabled=None)", "summary":
                                          "Read or persist shot-linked flow controller diagnostics; default off.",
                                          "callable": self.native.flow_debug_capture_settings},
                "list_files": {"signature": "()", "summary":
                               "Enumerate retained capture logs.",
                               "callable": self.native.log_files},
                "request_range": {"signature": "(filename, offset, length)",
                                  "summary": "Queue a bounded ranged read.",
                                  "callable": self.native.request_log_range},
                "job": {"signature": "(job_id)", "summary":
                        "Read a ranged-read job receipt.",
                        "callable": self.native.job},
            }, examples=["workspace.area('logs').list_files()"],
            constraints=["Range reads are limited to 4096 bytes per request."],
            source_refs=["native_transport.py", "native_transport_core.py",
                         "native_transport_ota.py", "connection_routes_ops.py"])
        commands = PublishedArea(
            "commands", "Generated commands", "Queued generated UART commands.",
            operations={
                "enqueue": {"signature": "(direction, payload)", "summary":
                            "Queue one validated generated command.",
                            "callable": self.native.enqueue_command},
                "receipt": {"signature": "(command_id)", "summary":
                            "Read an asynchronous command receipt.",
                            "callable": self.native.command_status},
            }, examples=[
                "workspace.area('commands').enqueue('lcc_to_gicar', b'\\x81\\x00')"],
            constraints=["Payloads contain 1..64 bytes and require a running native owner."],
            source_refs=["native_transport.py", "native_transport_core.py",
                         "native_transport_display.py", "connection_routes_ops.py"])
        display_operations = {
            "ui_wake": {"signature": "(expected_runtime, seconds=10)",
                        "summary": "Keep the display awake for 1..30 seconds.",
                        "callable": self.native.display_ui_wake},
            "request": {"signature": "(capture_id, expected_runtime)",
                        "summary": "Queue or reconcile one display capture.",
                        "callable": self.native.display_capture_request},
            "status": {"signature": "(capture_id, expected_runtime)",
                       "summary": "Read the exact capture state and metadata.",
                       "callable": self.native.display_capture_status},
            "read": {"signature": "(capture_id, expected_runtime, offset, length)",
                     "summary": "Read one bounded immutable RGB888 byte range.",
                     "callable": self.native.display_capture_read},
            "release": {"signature": "(capture_id, expected_runtime)",
                        "summary": "Release only the named capture slot.",
                        "callable": self.native.display_capture_release},
        }
        display_examples = [
            "workspace.area('display').ui_wake(runtime_id, 10)",
            "workspace.area('display').request(capture_id, runtime_id)",
            "workspace.area('display').status(capture_id, runtime_id)",
            "workspace.area('display').read(capture_id, runtime_id, 0, 4096)",
            "workspace.area('display').release(capture_id, runtime_id)"]
        display_constraints = [
            ("Wake is explicit, checks expected_runtime, lasts 1..30 seconds, and "
             "does not affect UART; the display may sleep again afterward."),
            "Capture IDs are 32 lowercase hex digits and every operation checks expected_runtime.",
            "One slot remains busy until released; capture is the last pushed framebuffer, not panel readback.",
            "Frame format is RGB888 at the captured 240x320 or 320x240 geometry; reads contain 1..4096 bytes and do not mix frames.",
            "A screenshot request never wakes a sleeping display; use ui_wake explicitly first.",
            "Before the first presented frame the screenshot request fails."]
        display_source_refs = ["workspace.py", "native_transport.py",
                               "native_transport_core.py",
                               "native_transport_display.py", "connection.py",
                               "connection_core.py", "connection_routes_config.py",
                               "display_ui.py", "display_ui_runtime.py",
                               "brew_temperature_display.py", "controller_preferences.py"]
        if display_ui_manager is not None:
            display_operations.update({
                "ui_status": {"signature": "()", "summary":
                              "Read active/baseline UI source and native freshness.",
                              "callable": display_ui_manager.status},
                "ui_source": {"signature": "(source, offset=0, limit=512)",
                              "summary": "Read a bounded active, baseline, or saved source slice.",
                              "callable": display_ui_manager.source},
                "edit_begin": {"signature": "(transfer_id, expected_runtime, expected_active_revision, size_bytes, sha256)",
                               "summary": "Begin or reconcile one staged UI source transfer.",
                               "callable": display_ui_manager.replace_begin},
                "edit_write": {"signature": "(transfer_id, expected_runtime, offset, chunk)",
                               "summary": "Write the next bounded source chunk.",
                               "callable": display_ui_manager.replace_write},
                "edit_status": {"signature": "(transfer_id, expected_runtime)",
                                "summary": "Read a staged transfer's acknowledged offset.",
                                "callable": display_ui_manager.edit_status},
                "edit_preview": {"signature": "(transfer_id, expected_runtime, expected_active_revision)",
                                 "summary": "Compile, compose, and validate without persistence or activation.",
                                 "callable": display_ui_manager.replace_preview},
                "edit_commit": {"signature": "(transfer_id, expected_runtime, expected_active_revision)",
                                "summary": "Persist an accepted source and activate it by revision CAS.",
                                "callable": display_ui_manager.replace_commit},
                "edit_abort": {"signature": "(transfer_id, expected_runtime)",
                               "summary": "Discard the exact staged transfer.",
                               "callable": display_ui_manager.replace_abort},
                "ui_reset": {"signature": "(expected_runtime, expected_active_revision)",
                             "summary": "Select the shipped baseline and disable saved overrides.",
                             "callable": display_ui_manager.reset},
            })
            display_examples.extend([
                "workspace.area('display').ui_status()",
                "workspace.area('display').ui_source('active', 0, 512)",
                "workspace.area('display').edit_begin(transfer_id, runtime_id, active_revision, size_bytes, sha256)",
                "workspace.area('display').edit_write(transfer_id, runtime_id, offset, source_chunk)",
                "workspace.area('display').edit_preview(transfer_id, runtime_id, active_revision)",
                "workspace.area('display').edit_commit(transfer_id, runtime_id, active_revision)",
                "workspace.area('display').ui_reset(runtime_id, active_revision)"])
            display_constraints.extend([
                "UI source is limited to 20480 bytes; each ordered write is 1..1024 bytes and may be reconciled by transfer_id.",
                "Every edit checks runtime_id and active_revision; preview validates without saving or activation.",
                "The 5 Hz Python compositor sends copied bounded commands; native stale status reports frozen frames.",
                "Source staging and commits run through the single generic workspace worker; trusted preview/commit code has no hard cancel and can occupy that worker if it hangs.",
                "Overrides persist across reboot and application OTA; a full USB/bootstrap filesystem replacement can remove them."])
        if getattr(self, "preferences", None) is not None:
            display_operations.update({
                "rotation_status": {"signature": "()", "summary":
                                    "Read persisted rotation, revision, applied geometry and native apply status.",
                                    "callable": self.display_rotation_status},
                "rotation_request": {"signature": "(request_id, rotation, expected_revision, runtime_id)",
                                     "summary": "Persist and request one revision-fenced quarter-turn rotation 0..3.",
                                     "callable": self.display_rotation_request},
            })
            display_examples.extend([
                "workspace.area('display').rotation_status()",
                "workspace.area('display').rotation_request('rotate-1', 1, 0, runtime_id)"])
            display_constraints.append(
                "Rotations 0..3 persist independently of brew-temperature validation; default 1 is landscape. The native display owner applies changes at a touch-safe point.")
            display_constraints.append(
                "Each capture is immutable RGB888 with its own rotation, dimensions, stride and geometry generation; reads cannot mix frames across a rotation.")
        display = PublishedArea(
            "display", "Rendered display",
            "Last-presented RGB screenshot and the live-editable native-owned composition.",
            operations=display_operations, examples=display_examples,
            constraints=display_constraints, source_refs=display_source_refs)
        recipes = PublishedArea(
            "recipes", "Shot recipes",
            "Revisioned recipe snapshots used when a machine shot starts.",
            operations={
                "selected": {"signature": "()", "summary":
                             "Read the prepared committed recipe selection.",
                             "callable": self.native.recipe_selected},
                "page": {"signature": "(offset=0, limit=8, include_archived=False)",
                         "summary": "Queue a bounded recipe page read.",
                         "callable": self.native.recipe_page},
                "detail": {"signature": "(recipe_id, revision=0)",
                           "summary": "Queue an exact or current recipe revision read.",
                           "callable": self.native.recipe_detail},
                "create": {"signature": "(recipe_id, name, coffee_kind, coffee_beans, coffee_weight_g, grind_number, grind_letter, target_time_s, target_output_g, target_temperature_c=None, pump_strength_percent=100, preinfusion_enabled=False, preinfusion_start_percent=30, preinfusion_target_pressure_mbar=3000, bloom_duration_s=5.0, pressurized_bloom_duration_s=0.0)",
                           "summary": "Queue an ordinary recipe creation using caller-supplied identity.",
                           "callable": self.native.recipe_create},
                "revise": {"signature": "(recipe_id, expected_revision, name, coffee_kind, coffee_beans, coffee_weight_g, grind_number, grind_letter, target_time_s, target_output_g, target_temperature_c=None, pump_strength_percent=100, preinfusion_enabled=False, preinfusion_start_percent=30, preinfusion_target_pressure_mbar=3000, bloom_duration_s=5.0, pressurized_bloom_duration_s=0.0)",
                           "summary": "Queue a compare-and-revise operation that preserves prior revisions.",
                           "callable": self.native.recipe_revise},
                "archive": {"signature": "(recipe_id, expected_revision)",
                            "summary": "Queue an archive operation without deleting history.",
                            "callable": self.native.recipe_archive},
                "select": {"signature": "(recipe_id, revision)",
                           "summary": "Queue a committed selection for future shot starts.",
                           "callable": self.native.recipe_select},
                "job": {"signature": "(job_id)", "summary":
                        "Read a recipe operation receipt and decoded result.",
                        "callable": self.native.shot_job},
            },
            examples=[
                "workspace.area('recipes').selected()",
                "job = workspace.area('recipes').create('espresso-a', 'Morning', 'espresso', 'House blend', 18, 9, 'E', 28, 36, 94, 100, True, 30, 3000, 5.0)",
                "workspace.area('recipes').job(job['job_id'])"],
            constraints=[
                "Recipe pages contain at most eight entries and every mutation returns an asynchronous job id.",
                "Ordinary recipes require all requested fields; Sette number is 1..31 and letter is A..I.",
                "Pump strength is an integer percent from 0 to 100; older recipes default to 100.",
                "Optional preinfusion is disabled by default. Its start pump target is 1..100%, target pressure 100..11000 mbar, and bloom duration 0.1..30.0 s; target_time_s is measured from normal brew start when enabled.",
                "The Unspecified recipe retains unknown fields as null; recipe revisions remain immutable."],
            source_refs=["workspace.py", "native_transport.py",
                         "native_transport_core.py",
                         "native_transport_recipes.py",
                         "connection_routes_machine.py"])
        pump = PublishedArea(
            "pump", "Shot pump strength",
            "A 100% idle target, recipe strength during a shot, optional manual overrides, and target-flow control.",
            operations={
                "status": {"signature": "()", "summary":
                           "Read the requested target, last dimmer-accepted percentage, output uncertainty and automatic recovery state, separate last reported level, readiness and error, active-shot override, target-flow settings and persistence state, and shot telemetry.",
                           "callable": self.target_flow_status},
                "select_interface": {"signature": "(mode, expected_idle_generation)",
                                     "summary": "Select persisted UART or I2C DimmerLink transport while idle and fence the request with the current idle generation; read status to distinguish the saved selection from the last confirmed active interface.",
                                     "callable": getattr(self.native,
                                                         "pump_interface_select", None)},
                "configure_flow": {"signature": "(settings, expected_revision)",
                                   "summary": "Update calibrated pump prediction, static delay, learning settings and calibration tables using the revision in status; persistence is queued and reported by status. Tuning latches at shot start and disabling takes effect immediately.",
                                   "callable": self.configure_target_flow},
                "override": {"signature": "(percent, expected_shot_id=None, expected_idle_generation=None)",
                             "summary": "Set an idle manual target using the current idle generation, or set an exact active-shot override using its shot ID.",
                             "callable": self.native.pump_strength_override},
                "reset": {"signature": "(expected_shot_id=None, expected_idle_generation=None)",
                          "summary": "Request 100% while idle; during a shot clear the manual override and return control to the recipe or target-flow target. After a missing dimmer response, automatic retries continue; reset remains an optional normal target handback.",
                          "callable": self.native.pump_strength_reset},
            },
            examples=[
                "pump = workspace.area('pump')",
                "state = pump.status()",
                "pump.override(0, expected_idle_generation=state['idle_generation'])",
                "pump.reset(expected_idle_generation=pump.status()['idle_generation'])"],
            constraints=[
                "Strength is an integer percent from 0 to 100; zero never changes pump or valve signals.",
                "The idle target defaults to 100% after startup sync, shot end, and idle reset. Recipe strength applies during a shot; changing a recipe does not change the idle target.",
                "An explicit idle manual target is honored until reset or the next shot. Normal delivery sends only the latest changed percentage and waits for its response; it does not poll level or frequency. Recovery retries the current desired target at a bounded interval after a missing ACK.",
                "The last accepted percentage and the separate diagnostic GET readback can differ; status reports each independently. A missing SET response keeps output unknown and the timeout visible while the owner automatically retries the current target with bounded backoff until an ACK.",
                "An active override is fenced by shot id, survives browser disconnect, and clears at machine end or explicit reset.",
                "One native owner routes all DimmerLink SET, GET, frequency, calibration, and interface-change commands through the persisted UART or I2C selection. Startup probes the selected mode first and can report a different confirmed active mode, but boot and retry never send EEPROM mode commands.",
                "I2C uses standard Port A GPIO2 SDA / GPIO1 SCL at address 0x50 and 100 kHz; external pull-ups are required. It uses external I2C_NUM_0 and leaves CoreS3 internal M5.In_I2C on I2C_NUM_1 unchanged.",
                "pump.status() exposes nullable i2c_version_transfer_result and i2c_address_probe_result raw ESP-IDF codes with validity flags; the address probe runs only after a failed VERSION transfer.",
                "pump.status() exposes nullable i2c_status_discarded and i2c_status_authoritative bytes plus sticky i2c_status_rejected, each with its validity flag.",
                "UART uses UART2 at 115200 8N1 (standard Port A: TX GPIO1, RX GPIO2). Interface changes require the current idle generation and no active shot; the owner releases one interface before configuring the other and clears stale readiness/readback until startup calibration succeeds.",
                "DimmerLink VCC must be 3.3 V with common ground to the CoreS3; do not use the Port A 5 V rail because the module's logic levels follow VCC.",
                "Separate CoreS3 power diagnostics report the BUS_EN latch and AXP2101 battery/VBUS/TS reads with validity masks; BUS_EN is a latch, not proof of Port A rail voltage.",
                "Power diagnostic mask bits 0, 1, and 2 indicate BUS_EN, battery/VBUS, and TS read provenance; TS bit 3 in the error mask marks an invalid ADC value.",
                "M5Unified's guarded CoreS3 Port A startup may cancel enable when batteryless external VBUS is detected; the native owner does not bypass that protection.",
                "Startup calibration requires measured line frequency from 45 to 65 Hz and retains the guarded native owner/prime sequence; it remains separate from normal target delivery.",
                "Target flow is the selected recipe output divided by its duration. Learned scale response delay aligns measured output flow with static predictions; predicted drive begins after confirmed cup onset and bloom.",
                "Flow control defaults On with a 2750 ms scale delay, drive exponent 1.7822627 and pressure coefficient 0.1591696 per bar. Missing calibration is reported directly. Manual overrides take priority; scale epoch changes inhibit it for the rest of that shot. Calibration starts only through an explicit dashboard action.",
                "The reported level is the latest valid diagnostic GET readback; it never replaces the requested or accepted percentage."],
            source_refs=["workspace.py", "native_transport.py",
                         "native_transport_core.py",
                         "native_transport_recipes.py",
                         "coffee_control_flow_settings.py",
                         "coffee_control_output_stop.py",
                         "coffee_control_pump_flow.py",
                         "connection_routes_control.py"])
        shots = PublishedArea(
            "shots", "Shot recordings",
            "Durable machine shots with separate bounded machine-sample, scale-event and pressure-event pages.",
            operations={
                "page": {"signature": "(offset=0, limit=8)",
                         "summary": "Queue a bounded shot list page.",
                         "callable": self.native.shot_page},
                "detail": {"signature": "(shot_id)", "summary":
                           "Queue shot metadata with its captured recipe revision.",
                           "callable": self.native.shot_detail},
                "samples": {"signature": "(shot_id, offset=0, limit=16)",
                            "summary": "Queue one bounded machine-sample page, including the requested pump target at sample close when it is known.",
                            "callable": self.native.shot_samples},
                "scale_events": {"signature": "(shot_id, offset=0, limit=16)",
                                 "summary": "Queue one bounded scale sample and quality-event page.",
                                 "callable": self.native.shot_scale_events},
                "pressure_events": {"signature": "(shot_id, offset=0, limit=16)",
                                    "summary": "Queue one bounded pressure sample and quality-event page for this machine interval.",
                                    "callable": getattr(self.native,
                                        "shot_pressure_events", None)},
                "flow_debug_page": {"signature": "(shot_id, offset=0, limit=4)",
                                     "summary": "Read one bounded page of optional shot-linked controller diagnostics.",
                                     "callable": getattr(self.native,
                                         "shot_flow_debug_page", None)},
                "job": {"signature": "(job_id)", "summary":
                        "Read a shot query receipt and decoded result.",
                        "callable": self.native.shot_job},
                "health": {"signature": "()", "summary":
                           "Read recording-store readiness and bounded machine, scale and pressure queue depth, high-water and loss counters.",
                           "callable": self.native.shot_health},
                "live_summary": {"signature": "()", "summary":
                            "Read the native live shot/tail phase, machine and cup onset times, and latest eligible scale delta without querying SQLite.",
                            "callable": self.native.shot_live_summary},
            },
            examples=[
                "job = workspace.area('shots').page(0, 8)",
                "workspace.area('shots').job(job['job_id'])",
                "workspace.area('shots').samples(shot_id, 0, 16)",
                "workspace.area('shots').scale_events(shot_id, 0, 16)",
                "workspace.area('shots').pressure_events(shot_id, 0, 16)",
                "workspace.area('shots').live_summary()"],
            constraints=[
                "Pages contain at most eight shots or sixteen machine samples, scale events or pressure events.",
                "Each sample represents five qualified machine cycles; heat is the observed FIFO-admitted request percentage, not heater power.",
                "pump_strength_percent is the requested target at sample emission, not a device readback; legacy or unmatched samples remain null.",
                "Scale events retain native receive timestamps, connection generation and sequence; scale quality stays separate from machine quality.",
                "Pressure events retain monotonic receive time, raw ADC evidence, calibration version and pressure quality; old shots have no pressure rows.",
                "Unknown scale timing or yield remains null; interrupted or incomplete machine status is preserved."],
            source_refs=["workspace.py", "native_transport.py",
                         "native_transport_core.py",
                         "native_transport_recipes.py",
                         "connection_shots.py",
                         "connection_routes_shots.py"])
        areas = [machine, configuration, health, logs, commands, display,
                 recipes, pump, shots]
        pressure_status = getattr(self.native, "pressure_status", None)
        if callable(pressure_status):
            pressure = PublishedArea(
                "pressure", "Pressure sensor",
                "Read-only SEN0257 pressure measurement from the Port-A Unit ADC.",
                operations={
                    "status": {"signature": "()", "summary":
                               "Read fresh raw and filtered pressure, voltage, ADC counts, sample age, quality and calibration version.",
                               "callable": pressure_status},
                },
                examples=[
                    "workspace.area('pressure').status()",
                    "p = workspace.area('pressure').status(); (p['state'], p['sample_fresh'], p['filtered_pressure_bar'])"],
                constraints=[
                    "Measurement only; pressure never changes pump or heater outputs.",
                    "Pressure acquisition shares the native Port-A I2C owner and is suspended while the pump interface selects UART.",
                    "Calibration v1 is nominal and uncommissioned; invalid or stale readings remain unavailable and are not clamped."],
                source_refs=["workspace.py", "native_transport.py",
                             "native_transport_core.py",
                             "native_transport_recipes.py",
                             "native_transport/pressure_sensor.h"])
            areas.append(pressure)
        scale_service = getattr(self, "scale_service", None)
        if scale_service is not None:
            scale = PublishedArea(
                "scale", "BOOKOO scale",
                "Native live scale acquisition with explicit selection and plain manual tare, plus automatic timer-only synchronization at machine brew phase boundaries.",
                operations={
                    "status": {"signature": "()", "summary":
                               "Read connection state, candidates, coherent sample, freshness, loss, tare disposition and automatic brew-timer transport status.",
                               "callable": scale_service.status},
                    "start": {"signature": "()", "summary":
                              "Explicitly request the one-per-boot native owner; returns promptly with asynchronous status.",
                              "callable": scale_service.start},
                    "scan": {"signature": "()", "summary":
                             "Run one bounded discovery pass after startup or reconnect exhaustion.",
                             "callable": scale_service.scan},
                    "select": {"signature": "(candidate_id, scan_generation)", "summary":
                               "Explicitly remember and connect to this discovery candidate.",
                               "callable": scale_service.select},
                    "tare": {"signature": "()", "summary":
                             "Send one plain tare command and report transport completion separately from verified or unknown outcome.",
                             "callable": scale_service.tare},
                    "link_diagnostics": {"signature": "()", "summary":
                                         "Read the bounded link event ring explicitly; events stay out of routine status.",
                                         "callable": scale_service.link_diagnostics},
                    "att_trace_arm": {"signature": "(duration_seconds)", "summary":
                                      "Arm a diagnostic-only ATT transcript for the next connection for 1 to 45 seconds.",
                                      "callable": scale_service.att_trace_arm},
                    "att_trace_status": {"signature": "()", "summary":
                                         "Read ATT trace state and counters; when connection_birth_seen, connection_birth_at_us precedes public GAP Connect timestamp connected_at_us.",
                                         "callable": scale_service.att_trace_status},
                    "att_trace_page": {"signature": "(capture_id, cursor=0)", "summary":
                                       "Read one detached PDU as hex; at_end marks the current tail and complete means the frozen capture is finished.",
                                       "callable": scale_service.att_trace_page},
                    "att_trace_stop": {"signature": "()", "summary":
                                       "Freeze the current ATT transcript explicitly.",
                                       "callable": scale_service.att_trace_stop},
                },
                examples=[
                    "scale = workspace.area('scale')",
                    "scale.start()",
                    "state = scale.status()",
                    "scale.select(candidate_id, scan_generation)",
                    "tare_id = scale.tare()",
                    "scale.status()",
                    "capture = scale.att_trace_arm(45)",
                    "trace = scale.att_trace_status()",
                    "if capture.get('armed'):",
                    "    page = scale.att_trace_page(capture['capture_id'], 0)",
                    "scale.att_trace_stop()",
                    "scale.link_diagnostics()"],
                constraints=[
                    "Bluetooth stays disabled at boot; start is explicit and initializes once per hardware boot.",
                    "Discovery lasts at most eight seconds. Candidate selection is tied to scan_generation, and connection starts only after discovery completes.",
                    "A saved address reconnects only to that exact address and type; the owner never chooses a different scale automatically.",
                    "Weight and flow are signed centigrams and centigrams per second; weight is also exposed as a native median-of-three filtered value. Byte 18 is preserved without interpretation.",
                    "Sample age, sequence, connection generation, malformed frames and queue losses are explicit. Stale or malformed input does not publish a new sample.",
                    "ATT tracing exists only in a diagnostic build. It starts on the next successful connection generation, stores up to 512 records in one lazy PSRAM allocation, and freezes on stop, capture deadline, disconnect or full storage. Each explicit page has at most one PDU.",
                    "ATT TX results report the local L2CAP admission result, not radio delivery. Routine status omits link event arrays and ATT payload bytes; use the explicit diagnostic operations for them.",
                    "Tare sends only 03 0A 01 00 00 08. It never starts the scale timer or changes machine/pump state. Read the terminal tare disposition before another request.",
                    "Automatic machine-phase timer control sends only reset 03 0A 06 00 00 0F, start 03 0A 04 00 00 0D, and stop 03 0A 05 00 00 0C. It requires the scale already be in timing or ratio mode; it never changes mode or tares weight.",
                    "Timer reset is emitted once the shot passes the existing cleaning qualification, during preinfusion when enabled. Start is emitted only at the normal brew phase (after bloom when preinfusion is enabled); reset ATT completion gates start. Without preinfusion, reset and start are queued in the same service cycle. Stop is emitted at machine end once start may have reached the scale, before scale-tail recording completes. Late join/reconnect events are not replayed, and status distinguishes ATT transport completion from unconfirmed physical effect.",
                    "The one-second cleaning qualification suppresses both reset and start for a cycle classified as cleaning. An immediate no-preinfusion shot may see both commands delayed by up to about one second; a shot ended before qualification sends no timer command. A qualified shot that ends before normal brewing sends no start.",
                    "The native owner has no public stop or retry after uncertain initialization; a failed host stays unavailable until controlled reboot."],
                source_refs=["scale_service.py", "workspace.py",
                             "connection_routes_shots.py"])
            areas.append(scale)
        control_service = getattr(self, "control_service", None)
        if control_service is not None:
            control = PublishedArea(
                "control", "Frame and signal control",
                "Python-owned policy over bounded native frame interception.",
                operations={
                    "open": {"signature": "(session_id, expected_runtime, expected_profile_revision, lease_ms=1000)",
                             "summary": "Claim the running transport for one volatile control session.",
                             "callable": control_service.open},
                    "step": {"signature": "(max_events=16)",
                             "summary": "Dispatch machine readers and run registered Python policies on the control owner thread.",
                             "callable": control_service.step},
                    "claim": {"signature": "(name, signals, lease_ms=1000)",
                              "summary": "Atomically reserve signal masks for one native owner.",
                              "callable": control_service.claim},
                    "manual_snapshot": {"signature": "()",
                                        "summary": "Read browser overrides, ownership, expiry and recent request outcomes without renewing leases.",
                                        "callable": control_service.manual_snapshot},
                    "manual_command": {"signature": "(runtime_id, client_id, request_id, action)",
                                       "summary": "Set, renew or release a browser override; action contains action, signal and value. Renewal excludes heat.",
                                       "callable": control_service.manual_command},
                    "signals": {"signature": "()", "summary":
                                "List supported signal descriptors and evidence.",
                                "callable": control_service.machine_data.describe},
                    "limits": {"signature": "()",
                               "summary": "Read frame, owner, schedule, lease, reader, receipt and injection bounds.",
                               "callable": control_limits},
                },
                examples=[
                    "control = workspace.area('control')",
                    "session = control.open(session_id, runtime_id, profile_revision, lease_ms=1000)",
                    "receipt = session.set('heater_request', False, expected_generation=0, request_id=1)",
                    "session.on_policy(policy, input_freshness_ms=250)",
                    "control.step(16)",
                    "lights = control.claim('lights', ['top_brew_led', 'middle_steam_led', 'bottom_hot_water_led'], lease_ms=500)",
                    "lights.program(steps, repeat=True)",
                    "pid = control.claim('heater-pid', ['heater_request'], lease_ms=250)",
                    "pid.program([{'duration_frames': 1, 'values': {'heater_request': True}}], hold=True)",
                    "pid.renew(250)",
                    "lights.cancel()",
                    "lights.release()",
                    "session.status()",
                    "session.poll(16)",
                    "session.receipt(1)",
                    "session.close(request_id=2)"],
                constraints=[
                    "One volatile session claims either direction or both; each claimed direction uses one fixed-length descriptor per session.",
                    "Signal claims reserve actual direction/descriptor/offset/mask bits; disjoint owners compose, aliases conflict, and grouped claims apply atomically.",
                    "Native owner leases, not snapshots or subscriptions, expire schedules; finite frame programs release to current upstream values.",
                    "The shared machine area reads snapshots without a claim and ordered frame cursors do not consume another reader's events.",
                    "Plans hold at most eight rules per direction; a session admits at most 64 distinct limited-application rule IDs.",
                    "Partial frames wait 1000..250000 microseconds; leases last 10..60000 milliseconds; injection deadlines last 10..60000 milliseconds.",
                    "Python retains at most 16 local receipts; native request receipts remain authoritative and retain the latest 16 requests.",
                    "A receipt reports native admission, not wire completion or physical actuation; signal evidence is listed separately in the registry.",
                    "One control-owner thread calls step in bounded batches and yields between iterations; registering a policy does not start a per-signal thread.",
                    "Policy input must be no older than its configured freshness window; stale input revokes the session.",
                    "Buffering and peer timing remain experimental until disconnected-fixture measurements."],
                source_refs=["coffee_control.py", "coffee_control_core.py",
                             "coffee_control_flow_settings.py",
                             "coffee_control_sessions.py",
                             "coffee_control_runtime.py",
                             "coffee_control_owner_queue.py",
                             "coffee_control_output_stop.py",
                             "coffee_control_pump_flow.py",
                             "coffee_control_manual.py",
                             "coffee_control_owner_step.py",
                             "lcc_protocol.py", "native_transport.py",
                             "native_transport_core.py",
                             "native_transport_events.py",
                             "connection_routes_control.py", "workspace.py"])
            areas.append(control)
        return WorkspaceFramework(
            self.workspace_id, self.runtime_id,
            {"name": "Python", "runtime": "MicroPython 1.27.0"},
            dict(LIMITS), areas,
            source_readers=source_readers, source_revision=self.profile_revision)

    def start(self):
        if not self._lock.acquire(0):
            raise WorkspaceError("busy", "workspace worker state is busy")
        try:
            if self._worker_started:
                return self.status()
            self._worker_state = "starting"
            # Health queries used over 7 KiB on-device; the default is 5 KiB.
            previous_stack_size = _thread.stack_size(12 * 1024)
            try:
                _thread.start_new_thread(self._worker_main, ())
            finally:
                _thread.stack_size(previous_stack_size)
            self._worker_started = True
        except BaseException as exc:
            self._worker_state = "failed"
            self._worker_error = type(exc).__name__
            raise WorkspaceError("worker_start_failed", type(exc).__name__)
        finally:
            self._lock.release()
        return self.status()

    def _find_job_locked(self, job_id):
        for job in self._jobs:
            if job["job_id"] == job_id:
                return job
        return None

    def _find_request_locked(self, request_id):
        for item in self._journal:
            if item["request_id"] == request_id:
                return item
        return None

    def _job_receipt(self, job):
        result = dict(job)
        return result

    def submit(self, request_id, code, context_id="default",
               expected_runtime=None):
        if expected_runtime != self.runtime_id:
            raise WorkspaceError("stale_runtime", "request targets a different boot runtime")
        if not _valid_id(request_id):
            raise WorkspaceError("invalid_request_id", "request_id is required and bounded")
        if context_id != "default":
            raise WorkspaceError("context_missing", "only the shared default context is available")
        if not isinstance(code, str) or not code:
            raise WorkspaceError("invalid_code", "code must be a nonempty string")
        if len(code.encode("utf-8")) > LIMITS["code_bytes"]:
            raise WorkspaceError("code_limit", "code exceeds the configured byte limit")
        if not self._lock.acquire(0):
            raise WorkspaceError("busy", "workspace admission is busy")
        try:
            existing = self._find_request_locked(request_id)
            if existing is not None:
                job = self._find_job_locked(existing["job_id"])
                if job is None:
                    return {"job_id": existing["job_id"], "request_id": request_id,
                            "state": "unknown", "duplicate": True}
                result = self._job_receipt(job)
                result["duplicate"] = True
                return result
            if not self._worker_started:
                raise WorkspaceError("worker_unavailable", "workspace code worker is not running")
            if len(self._queue) >= LIMITS["queue_depth"]:
                self._requests_dropped += 1
                raise WorkspaceError("queue_full", "workspace request queue is full")
            if len(self._jobs) >= LIMITS["retained_jobs"]:
                removable = None
                for index, job in enumerate(self._jobs):
                    if job["state"] not in ("queued", "running"):
                        removable = index
                        break
                if removable is None:
                    raise WorkspaceError("job_limit", "all retained workspace jobs are active")
                expired = self._jobs.pop(removable)
                self._handles = [item for item in self._handles
                                 if item["handle"] != expired.get("handle")]
            while len(self._journal) >= LIMITS["request_journal"]:
                self._journal.pop(0)
            job_id = self._next_job_id
            self._next_job_id += 1
            job = {"job_id": job_id, "request_id": request_id,
                   "context_id": context_id, "state": "queued",
                   "result": None, "handle": None, "error": None}
            self._jobs.append(job)
            self._journal.append({"request_id": request_id, "job_id": job_id})
            self._queue.append({"job_id": job_id, "request_id": request_id,
                                "context_id": context_id, "code": code})
            if len(self._queue) > self._queue_high_water:
                self._queue_high_water = len(self._queue)
            return self._job_receipt(job)
        finally:
            self._lock.release()

    def job(self, job_id):
        if isinstance(job_id, bool) or not isinstance(job_id, int) or job_id <= 0:
            raise WorkspaceError("invalid_job_id", "job id must be a positive integer")
        if not self._lock.acquire(0):
            raise WorkspaceError("busy", "workspace job lookup is busy")
        try:
            job = self._find_job_locked(job_id)
            if job is None:
                raise WorkspaceError("job_expired", "workspace job is no longer retained")
            return self._job_receipt(job)
        finally:
            self._lock.release()

    def reconcile(self, request_id, expected_runtime=None):
        if expected_runtime is not None and expected_runtime != self.runtime_id:
            return {"status": "unknown", "reason": "runtime_changed",
                    "runtime_id": self.runtime_id}
        if not _valid_id(request_id):
            return {"status": "unknown", "reason": "invalid_request_id"}
        if not self._lock.acquire(0):
            return {"status": "unknown", "reason": "workspace_busy"}
        try:
            entry = self._find_request_locked(request_id)
            if entry is None:
                return {"status": "unknown", "reason": "not_retained",
                        "request_id": request_id, "runtime_id": self.runtime_id}
            job = self._find_job_locked(entry["job_id"])
            if job is None:
                return {"status": "unknown", "reason": "job_expired",
                        "request_id": request_id, "runtime_id": self.runtime_id}
            state = job["state"]
            return {"status": "pending" if state in ("queued", "running") else "recorded",
                    "request_id": request_id, "runtime_id": self.runtime_id,
                    "job": self._job_receipt(job)}
        finally:
            self._lock.release()

    def inspect(self, handle, max_chars=LIMITS["inspect_characters"]):
        if not isinstance(handle, str) or len(handle) > 128:
            raise WorkspaceError("invalid_handle", "result handle is invalid")
        if isinstance(max_chars, bool) or not isinstance(max_chars, int):
            raise WorkspaceError("invalid_limit", "inspect limit must be an integer")
        limit = max(1, min(max_chars, LIMITS["inspect_characters"]))
        if not self._lock.acquire(0):
            raise WorkspaceError("busy", "workspace result lookup is busy")
        try:
            for item in self._handles:
                if item["handle"] == handle:
                    rendered = item["value_repr"][:limit]
                    return {"status": "ok", "handle": handle,
                            "context_id": item["context_id"],
                            "type": item["type"], "value": rendered,
                            "truncated": item["value_truncated"] or
                                len(item["value_repr"]) > limit}
            raise WorkspaceError("handle_expired", "result handle is no longer retained")
        finally:
            self._lock.release()

    def status(self):
        if not self._lock.acquire(0):
            # Queue inspection contention does not change worker readiness.
            return {"state": self._worker_state, "inspection_busy": True,
                    "last_error": self._worker_error, "queue_depth": -1,
                    "queue_high_water": self._queue_high_water,
                    "requests_dropped": self._requests_dropped}
        try:
            active = None
            for job in self._jobs:
                if job["state"] == "running":
                    active = job["job_id"]
                    break
            return {"state": self._worker_state, "inspection_busy": False,
                    "queue_depth": len(self._queue),
                    "queue_high_water": self._queue_high_water,
                    "requests_dropped": self._requests_dropped,
                    "active_job_id": active,
                    "retained_jobs": len(self._jobs),
                    "retained_requests": len(self._journal),
                    "retained_handles": len(self._handles),
                    "last_error": self._worker_error}
        finally:
            self._lock.release()

    def machine_snapshot(self):
        if self.machine_data is not None:
            return self.machine_data.snapshot()
        return self.state_provider().get("machine", {})

    def machine_events(self, after_sequence=0, limit=16):
        if self.machine_data is not None:
            return self.machine_data.events(after_sequence, limit)
        return self.native.machine_events(after_sequence, limit)

    def machine_subscribe(self, after_sequence=None, callback=None,
                          signals=None, kinds=None, view="original",
                          directions=None):
        if self.machine_data is not None:
            return self.machine_data.subscribe(after_sequence, callback,
                signals, kinds, view, directions)
        raise WorkspaceError("machine_data_unavailable",
                             "shared machine subscriptions are unavailable")

    def machine_describe(self):
        if self.machine_data is not None:
            return self.machine_data.describe()
        return {"available": False}

    def config_get(self):
        if self.brew_temperature is not None:
            value = self.brew_temperature.current()
            value["minimum_temperature_c"] = 0
            value["maximum_temperature_c"] = 150
            return value
        snapshot = self.machine_data.snapshot() if self.machine_data is not None \
            else self.native.snapshot()
        return {"target_temperature_c": snapshot.get("target_temperature_c"),
                "minimum_temperature_c": 0, "maximum_temperature_c": 150}

    def config_set_target(self, temperature_c):
        if self.brew_temperature is not None:
            return self.brew_temperature.update_target_compat(
                temperature_c, wait=True)
        raise WorkspaceError("configuration_unavailable",
                             "shared brew-temperature settings are unavailable")

    def config_update(self, settings, expected_revision, request_id,
                      runtime_id, enabled=None, steam_enabled=None,
                      preheat_enabled=None):
        if self.brew_temperature is None:
            raise WorkspaceError("configuration_unavailable",
                                 "brew-temperature settings are unavailable")
        return self.brew_temperature.apply_config_request(
            settings, expected_revision, request_id, runtime_id, enabled,
            steam_enabled, preheat_enabled)

    def config_set_enabled(self, enabled, expected_revision, request_id,
                           runtime_id):
        if self.brew_temperature is None:
            raise WorkspaceError("configuration_unavailable",
                                 "brew-temperature settings are unavailable")
        return self.brew_temperature.request_update(
            {}, expected_revision, request_id, runtime_id,
            enable_after=enabled)

    def config_job(self, config_job_id):
        if self.brew_temperature is None:
            raise WorkspaceError("configuration_unavailable",
                                 "brew-temperature settings are unavailable")
        return self.brew_temperature.job(config_job_id)

    def health_snapshot(self):
        return {"transport": self.native.status(),
                "data_plane": self.native.data_status(),
                "workspace": self.status(),
                "network": self.state_provider().get("network", {})}

    def _worker_main(self):
        register_profile_role = getattr(self.native, "profile_role", None)
        if callable(register_profile_role):
            try:
                register_profile_role("workspace")
            except Exception:
                pass
        self._worker_state = "ready"
        while True:
            if not self._queue:
                _sleep_ms(20)
                continue
            self._lock.acquire()
            try:
                request = self._queue.pop(0) if self._queue else None
                if request is not None:
                    job = self._find_job_locked(request["job_id"])
                    if job is not None:
                        job["state"] = "running"
            finally:
                self._lock.release()
            if request is None:
                _sleep_ms(20)
                continue
            result, value = self._execute(request)
            self._lock.acquire()
            try:
                job = self._find_job_locked(request["job_id"])
                if job is not None:
                    job["state"] = "completed"
                    job["result"] = result
                    if value is not None:
                        handle = "h-%s-%d" % (self.runtime_id,
                                              self._next_handle_id)
                        self._next_handle_id += 1
                        while len(self._handles) >= LIMITS["retained_handles"]:
                            self._handles.pop(0)
                        self._handles.append({"handle": handle,
                                              "context_id": request["context_id"],
                                              "value_repr": result["value"],
                                              "value_truncated": result["value_truncated"],
                                              "type": type(value).__name__})
                        job["handle"] = handle
                        job["result"]["handle"] = handle
            except BaseException as exc:
                self._worker_error = type(exc).__name__
            finally:
                self._lock.release()

    def _execute(self, request):
        output = _Output()
        namespace = self._contexts[request["context_id"]]

        def capture_print(*values, **kwargs):
            separator = kwargs.get("sep", " ")
            ending = kwargs.get("end", "\n")
            output.write(separator.join(str(value) for value in values) + ending)

        previous_print = namespace.get("print", None)
        namespace["print"] = capture_print
        value = None
        has_value = False
        try:
            code = request["code"]
            try:
                compiled = compile(code, "<coffee-workspace>", "eval")
            except SyntaxError:
                compiled = compile(code, "<coffee-workspace>", "exec")
                exec(compiled, namespace, namespace)
            else:
                value = eval(compiled, namespace, namespace)
                has_value = value is not None
            namespace["_"] = value
            result = {"status": "ok", "completion": "complete",
                      "output": output.value(),
                      "output_truncated": output.truncated,
                      "value": None, "value_truncated": False}
            if has_value:
                rendered, truncated = _bounded_repr(
                    value, LIMITS["value_repr_characters"])
                result["value"] = rendered
                result["value_truncated"] = truncated
            return result, value if has_value else None
        except BaseException as exc:
            try:
                message = str(exc)
            except BaseException:
                message = "exception text unavailable"
            if len(message) > LIMITS["value_repr_characters"]:
                message = message[:LIMITS["value_repr_characters"]]
            return {"status": "error", "completion": "complete",
                    "output": output.value(),
                    "output_truncated": output.truncated,
                    "error": {"type": type(exc).__name__, "message": message}}, None
        finally:
            if previous_print is None:
                namespace.pop("print", None)
            else:
                namespace["print"] = previous_print


if _sleep_ms_impl is not None:
    # MicroPython exposes time as an extensible builtin; bind its sleep_ms
    # callable once instead of importing the module on every idle worker poll.
    _sleep_ms = _sleep_ms_impl
elif _sleep_time is not None:
    def _sleep_ms(milliseconds):
        try:
            _sleep_time.sleep(milliseconds / 1000.0)
        except Exception:
            pass
else:
    def _sleep_ms(milliseconds):
        return None
