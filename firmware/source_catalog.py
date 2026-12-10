"""Files the controller installs, serves and exposes to Workspace."""

BROWSER_ASSETS = (
    ("uPlot.iife.min.js", "application/javascript; charset=utf-8"),
    ("uPlot.min.css", "text/css; charset=utf-8"),
    ("uPlot.LICENSE", "text/plain; charset=utf-8"),
    ("analysis-worker.js", "application/javascript; charset=utf-8"),
    ("app.js", "application/javascript; charset=utf-8", "deflate"),
    ("style.css", "text/css; charset=utf-8"),
    ("manifest.webmanifest", "application/manifest+json"),
    ("icon.svg", "image/svg+xml"),
    ("icon-180.png", "image/png"),
    ("icon-192.png", "image/png"),
    ("icon-512.png", "image/png"),
    ("index.html", "text/html; charset=utf-8"),
)


def browser_storage_name(asset):
    """Return the release filename for a browser route's asset."""
    return asset[0] + ".z" if len(asset) > 2 else asset[0]


_RELEASE_ONLY = (
    "body_transfer.py",
    "boot.py",
    "boot_diagnostics.py",
    "display_dimensions.py",
    "flow_learning.py",
    "hardware_profile.py",
    "http_server.py",
    "http_stream_transport.py",
    "lcc_builtin_protocol.py",
    "machine_power.py",
    "main.py",
    "ota_health.py",
    "ota_upload.py",
    "release_assets.py",
    "release_cache.py",
    "resource_history.py",
    "runtime.json",
    "task_view.py",
    "version.txt",
    "wake_service.py",
)

_WORKSPACE_ONLY = (
    "brew_temperature_display.py",
    "brew_temperature_ui.py",
    "lcc_protocol.py",
    "recipe_profiles.py",
    "scale_service.py",
    "workspace.py",
    "workspace_framework.py",
    "workspace_recipes.py",
)

_DASHBOARD_ONLY = (
    "browser_source_refs.py",
    "scale_flow_display.py",
    "shot_output.py",
)

_DASHBOARD_AND_WORKSPACE = (
    "brew_temperature.py",
    "brew_temperature_config.py",
    "brew_temperature_control.py",
    "brew_temperature_events.py",
    "brew_temperature_lifecycle.py",
    "brew_temperature_runtime.py",
    "brew_temperature_settings.py",
    "brew_temperature_storage.py",
    "brew_temperature_worker.py",
    "coffee_control.py",
    "coffee_control_core.py",
    "coffee_control_flow_settings.py",
    "coffee_control_manual.py",
    "coffee_control_output_stop.py",
    "coffee_control_owner_queue.py",
    "coffee_control_owner_step.py",
    "coffee_control_pump_flow.py",
    "coffee_control_runtime.py",
    "coffee_control_sessions.py",
    "connection.py",
    "connection_core.py",
    "connection_routes_config.py",
    "connection_routes_control.py",
    "connection_routes_machine.py",
    "connection_routes_ops.py",
    "connection_routes_shots.py",
    "connection_routes_workspace.py",
    "connection_shots.py",
    "connection_state.py",
    "connection_waits.py",
    "controller_preferences.py",
    "display_ui.py",
    "display_ui_runtime.py",
    "machine_data.py",
    "native_transport.py",
    "native_transport_core.py",
    "native_transport_display.py",
    "native_transport_events.py",
    "native_transport_ota.py",
    "native_transport_profile.py",
    "native_transport_recipes.py",
    "source_catalog.py",
)


def controller_files():
    """All files to install or freeze in the controller image."""
    return _RELEASE_ONLY + _WORKSPACE_ONLY + _DASHBOARD_ONLY + _DASHBOARD_AND_WORKSPACE


def dashboard_controller_files():
    """Controller modules installed by the dashboard updater."""
    return _DASHBOARD_ONLY + _DASHBOARD_AND_WORKSPACE


def workspace_controller_files():
    """Controller sources published through the Workspace source reader."""
    return _WORKSPACE_ONLY + _DASHBOARD_AND_WORKSPACE
