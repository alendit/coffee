"""Release-pinned BLE allocation-order recovery for an installed image.

Install as /flash/ble_early_start.py and import from coffee_secrets.py. The
separate arm file is consumed before native initialization for a one-boot trial.
After verification, a persistent marker enables the same startup on every boot
of that exact image. No native firmware or safety guard changes.
"""


def run():
    import os

    persistent = "/flash/.ble-early-start-persistent"
    mode = "persistent"
    try:
        with open(persistent) as source:
            expected_release = source.read(65)
    except OSError:
        arm = "/flash/.ble-early-start-arm"
        mode = "trial"
        try:
            with open(arm) as source:
                expected_release = source.read(65)
        except OSError:
            return
        os.remove(arm)

    import coffee_release
    if coffee_release.release_id() != expected_release:
        return

    import time
    import ujson
    import coffee_ble
    from boot_diagnostics import append
    from scale_service import ScaleSelectionStorage

    result = {"release_id": expected_release, "mode": mode}
    try:
        selection = ScaleSelectionStorage().load_record()
        if selection.get("state") != "valid":
            raise ValueError("saved scale selection is unavailable")
        record = selection["record"]
        coffee_ble.configure(record["address"], record["address_type"])
        result["before"] = coffee_ble.status()["resources"]
        append("ble-early-start:before", **result["before"])
        state = coffee_ble.start()
        started = time.ticks_ms()
        while state["state"] in ("starting", "initializing", "host_sync"):
            if time.ticks_diff(time.ticks_ms(), started) >= 3000:
                break
            time.sleep_ms(20)
            state = coffee_ble.status()
        result["state"] = state["state"]
        result["stage"] = state["stage"]
        result["error_code"] = state["error_code"]
        result["after"] = state["resources"]
        append("ble-early-start:after", state=state["state"],
               phase=state["stage"], error_code=state["error_code"],
               **result["after"])
    except Exception as error:
        result["exception"] = type(error).__name__
        append("ble-early-start:error", error=type(error).__name__)
    try:
        with open("/flash/.ble-early-start-result.json", "w") as output:
            ujson.dump(result, output)
    except OSError:
        pass


run()
