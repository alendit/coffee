"""Start board hardware; main.py owns strongest-AP Wi-Fi selection."""
import machine
import network
import M5
import time

from boot_diagnostics import append as boot_log, reset_cause_name


def _start_scale_early():
    """Initialize the native scale owner before application allocations."""
    try:
        import coffee_ble
        try:
            from scale_service import ScaleSelectionStorage
            selection = ScaleSelectionStorage().load_record()
        except Exception:
            selection = {"state": "unavailable"}
        selection_state = selection.get("state", "corrupt")
        if selection_state == "valid":
            record = selection["record"]
            # Preserve the user's exact peer before the native manager starts.
            coffee_ble.configure(record["address"], record["address_type"])

        state = coffee_ble.start()
        wait_started_ms = time.ticks_ms()
        deadline_ms = int(state.get("startup_deadline_ms", 15000))
        elapsed_ms = int(state.get("startup_elapsed_ms") or 0)
        # NimBLE initialization and host sync allocate native resources. Stop
        # waiting at the native deadline, and leave scanning/peer connection
        # asynchronous so they cannot delay application boot.
        while state.get("state") in ("starting", "initializing", "host_sync"):
            remaining_ms = deadline_ms - elapsed_ms - time.ticks_diff(
                time.ticks_ms(), wait_started_ms)
            if remaining_ms <= 0:
                break
            time.sleep_ms(min(20, remaining_ms))
            state = coffee_ble.status()
        try:
            boot_log("boot.py:scale-start", selection=selection_state,
                     state=state.get("state"), phase=state.get("stage"))
        except Exception:
            pass
    except Exception as exc:
        # Scale startup is independent of the controller's ability to boot.
        try:
            boot_log("boot.py:scale-start-failed", error=type(exc).__name__)
        except Exception:
            pass


reset_cause = machine.reset_cause()
boot_log("boot.py:start", reset_cause=reset_cause,
         reset_name=reset_cause_name(reset_cause, machine))

# M5Unified initializes the physical display before the native render task owns it.
M5.begin()
# CoreS3 defaults to landscape rotation 1; the native display owner applies the
# persisted screen preference before it allocates its canvas.

network.WLAN(network.AP_IF).active(False)
wlan = network.WLAN(network.STA_IF)
wlan.active(True)
try:
    wlan.config(reconnects=-1)
except (AttributeError, OSError):
    pass

_start_scale_early()

try:
    from coffee_secrets import SSID, WIFI_PASSWORD
except ImportError:
    SSID = ""
    WIFI_PASSWORD = ""

if isinstance(SSID, str) and SSID and isinstance(WIFI_PASSWORD, str):
    # Do not associate here: main.py's manager selects the strongest matching
    # AP before the first connection, using the same policy it uses on retry.
    boot_log("boot.py:wifi-connect-deferred",
             reason="main-selects-strongest-ap")
else:
    boot_log("boot.py:wifi-pending", reason="credentials-not-provisioned")

boot_log("boot.py:complete", active=wlan.active(), connected=wlan.isconnected())
