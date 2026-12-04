"""Health predicates for the native pending-image confirmation gate."""


def healthy_for_confirmation(server_ready, workspace, transport, data_plane,
                             machine_io_enabled):
    if server_ready is not True or not isinstance(workspace, dict) or \
            workspace.get("state") != "ready" or \
            workspace.get("last_error") is not None:
        return False
    if not isinstance(transport, dict):
        return False
    transport_state = transport.get("state")
    if machine_io_enabled:
        if transport_state != "running" or transport.get("stopped") is not False:
            return False
    elif transport_state not in ("running", "stopped"):
        return False
    if not isinstance(data_plane, dict) or \
            data_plane.get("storage_state") != "ready" or \
            data_plane.get("storage_error") is not None:
        return False
    return True
