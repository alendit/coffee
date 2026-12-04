"""Small persistent boot journal for failures that occur before networking."""
import os
import time


LOG_PATH = "/flash/.coffee-boot.log"
PREVIOUS_LOG_PATH = "/flash/.coffee-boot.previous.log"
MAX_BYTES = 16 * 1024


def _constant_name(value, module, names):
    for name in names:
        if getattr(module, name, object()) == value:
            return name
    return "unknown"


def reset_cause_name(value, machine_module):
    return _constant_name(value, machine_module, (
        "PWRON_RESET", "PWR_ON_RESET", "HARD_RESET", "WDT_RESET",
        "DEEPSLEEP_RESET", "SOFT_RESET"))


def wifi_status_name(value, network_module):
    return _constant_name(value, network_module, (
        "STAT_IDLE", "STAT_CONNECTING", "STAT_WRONG_PASSWORD",
        "STAT_NO_AP_FOUND", "STAT_CONNECT_FAIL", "STAT_GOT_IP"))


def _ticks_ms():
    ticks = getattr(time, "ticks_ms", None)
    if ticks is not None:
        return ticks()
    return int(time.monotonic() * 1000)


def _clean(value):
    text = str(value).replace("\r", " ").replace("\n", " ")
    return text[:160]


def _rotate_if_needed():
    try:
        size = os.stat(LOG_PATH)[6]
    except OSError:
        return
    if size < MAX_BYTES:
        return
    try:
        os.remove(PREVIOUS_LOG_PATH)
    except OSError:
        pass
    os.rename(LOG_PATH, PREVIOUS_LOG_PATH)


def append(stage, **fields):
    """Append one bounded line; diagnostics must never prevent boot."""
    try:
        _rotate_if_needed()
        parts = ["ticks_ms=%s" % _ticks_ms(), "stage=%s" % _clean(stage)]
        for key in sorted(fields):
            parts.append("%s=%s" % (_clean(key), _clean(fields[key])))
        with open(LOG_PATH, "a") as log_file:
            log_file.write(" ".join(parts) + "\n")
    except BaseException:
        pass


def tail(path=None, limit=8192):
    if path is None:
        path = LOG_PATH
    try:
        with open(path, "rb") as log_file:
            data = log_file.read()
        return data[-limit:]
    except OSError:
        return b""
