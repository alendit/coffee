"""Shared clock and thread compatibility handles for the brew owner."""
try:
    import _thread
except ImportError:
    _thread = None

try:
    import time
except ImportError:
    time = None

def _ticks_diff(later, earlier):
    if time is not None and hasattr(time, "ticks_diff"):
        return time.ticks_diff(later, earlier)
    return later - earlier

def _ticks_ms():
    if time is not None and hasattr(time, "ticks_ms"):
        return time.ticks_ms()
    if time is not None and hasattr(time, "monotonic"):
        return int(time.monotonic() * 1000)
    return 0

def _sleep_ms(milliseconds):
    if time is not None and hasattr(time, "sleep_ms"):
        time.sleep_ms(milliseconds)
    elif time is not None:
        time.sleep(milliseconds / 1000.0)


class StorageWorkerState:
    """State and wake token for the existing single BrewTemperature storage worker."""

    def __init__(self):
        self.event = _thread.allocate_lock() if _thread is not None else None
        if self.event is not None:
            self.event.acquire()
        self.waiting = False
        self.wake_pending = False
        self.wake_release_needed = False
        self.started = False
        self.error = None
        self.ui_wakeup = None
        self.asyncio_wake_main_task = None

    def bind_ui_wakeup(self, waiter):
        self.ui_wakeup = waiter if callable(getattr(waiter, "set", None)) \
            else None

    def bind_asyncio_wake_main_task(self, callback):
        self.asyncio_wake_main_task = callback if callable(callback) else None

    def notify_completion(self, notified=False):
        if self.ui_wakeup is not None:
            try:
                self.ui_wakeup.set()
                notified = True
            except Exception:
                pass
        if notified and callable(self.asyncio_wake_main_task):
            try:
                self.asyncio_wake_main_task()
            except Exception:
                pass

    def mark_wakeup_locked(self):
        if self.waiting and not self.wake_pending:
            self.wake_pending = True
            self.wake_release_needed = True

    def take_release_token_locked(self):
        if not self.wake_release_needed:
            return False
        self.wake_release_needed = False
        return True

    def release_token(self, release_token):
        if release_token and self.event is not None and self.event.locked():
            self.event.release()
