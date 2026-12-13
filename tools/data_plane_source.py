"""Read selected native data-plane owner units at their production include points."""

from pathlib import Path
import re


NATIVE = Path(__file__).resolve().parents[1] / "firmware/native_transport"

DATA_PLANE_OWNER_FILES = {
    "display": (
        "data_plane_display_helpers.inc.hpp",
        "data_plane_display_owner.inc.hpp",
        "data_plane_display_api.inc.hpp",
        "data_plane_display_capture_api.inc.hpp",
        "data_plane_display_state_helpers.inc.hpp",
        "data_plane_display_temperature_profile.inc.hpp",
    ),
    "storage": (
        "data_plane_storage_state.inc.hpp",
        "data_plane_shot_state.inc.hpp",
        "data_plane_storage_queues.inc.hpp",
        "data_plane_storage_failures.inc.hpp",
        "data_plane_job_state.inc.hpp",
        "data_plane_ota_state.inc.hpp",
        "data_plane_log_catalog.inc.hpp",
        "data_plane_shot_store_init.inc.hpp",
        "data_plane_shot_loss_storage.inc.hpp",
        "data_plane_temperature_learning_storage.inc.hpp",
        "data_plane_shot_store_events.inc.hpp",
        "data_plane_flow_debug_storage.inc.hpp",
        "data_plane_shot_request.inc.hpp",
        "data_plane_log_request.inc.hpp",
        "data_plane_storage_worker.inc.hpp",
        "data_plane_storage_status_api.inc.hpp",
        "data_plane_shot_storage_api.inc.hpp",
    ),
    "ota": (
        "data_plane_storage_state.inc.hpp",
        "data_plane_job_state.inc.hpp",
        "data_plane_ota_state.inc.hpp",
        "data_plane_ota_processing.inc.hpp",
        "data_plane_storage_worker.inc.hpp",
        "data_plane_ota_api.inc.hpp",
    ),
    "telemetry": (
        "data_plane_machine_events.inc.hpp",
        "data_plane_display_temperature_profile.inc.hpp",
        "data_plane_telemetry_state.inc.hpp",
        "data_plane_brew_pump_observations.inc.hpp",
        "data_plane_telemetry_shot_lifecycle.inc.hpp",
        "data_plane_telemetry_cleaning_state.inc.hpp",
        "data_plane_telemetry_cleaning_edges.inc.hpp",
        "data_plane_telemetry_handoffs.inc.hpp",
        "data_plane_telemetry_thermal_history.inc.hpp",
        "data_plane_telemetry_publish.inc.hpp",
        "data_plane_gicar_parser.inc.hpp",
        "data_plane_gicar_egress.inc.hpp",
        "data_plane_lcc_parser.inc.hpp",
        "data_plane_telemetry_dispatch.inc.hpp",
        "data_plane_brew_lifecycle_events.inc.hpp",
        "data_plane_telemetry_queue_drops.inc.hpp",
        "data_plane_pump_live_projection.inc.hpp",
        "data_plane_telemetry_worker.inc.hpp",
        "data_plane_identity_api.inc.hpp",
        "data_plane_target_api.inc.hpp",
    ),
    "brew": (
        "data_plane_telemetry_state.inc.hpp",
        "data_plane_brew_pump_observations.inc.hpp",
        "data_plane_telemetry_shot_lifecycle.inc.hpp",
        "data_plane_telemetry_cleaning_state.inc.hpp",
        "data_plane_telemetry_handoffs.inc.hpp",
        "data_plane_telemetry_dispatch.inc.hpp",
        "data_plane_brew_lifecycle_events.inc.hpp",
        "data_plane_identity_api.inc.hpp",
        "data_plane_brew_api.inc.hpp",
        "data_plane_target_api.inc.hpp",
    ),
    "pump": (
        "data_plane_telemetry_state.inc.hpp",
        "data_plane_brew_pump_observations.inc.hpp",
        "data_plane_pump_live_projection.inc.hpp",
        "data_plane_pump_owner.inc.hpp",
        "data_plane_pump_flow_api.inc.hpp",
    ),
    "flow": (
        "data_plane_telemetry_state.inc.hpp",
        "data_plane_brew_pump_observations.inc.hpp",
        "data_plane_telemetry_dispatch.inc.hpp",
        "data_plane_telemetry_queue_drops.inc.hpp",
        "data_plane_pump_live_projection.inc.hpp",
        "data_plane_pump_owner.inc.hpp",
        "data_plane_pump_flow_api.inc.hpp",
        "data_plane_flow_debug.inc.hpp",
        "data_plane_flow_debug_storage.inc.hpp",
    ),
    "asset": ("data_plane_brew_asset_api.inc.hpp",),
    "core": ("data_plane.cpp", "data_plane_startup.inc.hpp"),
}

_INCLUDE = re.compile(r'^#include "(data_plane_[A-Za-z0-9_]+\.inc\.hpp)"\n', re.M)


def _selected_files(owners):
    selected = set()
    for owner in owners:
        if owner not in DATA_PLANE_OWNER_FILES:
            raise ValueError(f"unknown data-plane owner: {owner}")
        selected.update(DATA_PLANE_OWNER_FILES[owner])
    return selected


def read_data_plane_units(*owners):
    """Return ``(actual_filename, source_text)`` pairs in TU include order."""
    selected = _selected_files(owners)
    root = (NATIVE / "data_plane.cpp").read_text(encoding="utf-8")
    return tuple((name, (NATIVE / name).read_text(encoding="utf-8"))
                 for name in _INCLUDE.findall(root) if name in selected)


def read_data_plane_source(*owners):
    """Expand only selected owner units in the original translation unit."""
    selected = _selected_files(owners)
    source = (NATIVE / "data_plane.cpp").read_text(encoding="utf-8")
    return _INCLUDE.sub(
        lambda match: (NATIVE / match.group(1)).read_text(encoding="utf-8")
        if match.group(1) in selected else match.group(0),
        source,
    )
