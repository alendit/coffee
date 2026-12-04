"""Clock and lock compatibility handles shared by control owners."""
import time
try:
    import _thread
except ImportError:
    _thread = None

def _ticks_ms():
    if hasattr(time, "ticks_ms"):
        return time.ticks_ms()
    return int(time.monotonic() * 1000)

def _ticks_add(value, delta):
    if hasattr(time, "ticks_add"):
        return time.ticks_add(value, delta)
    return value + delta

def _ticks_diff(later, earlier):
    if hasattr(time, "ticks_diff"):
        return time.ticks_diff(later, earlier)
    return later - earlier

def _read_ticks_ms():
    return _ticks_ms()


class ControlApiGuard:
    """Reentrant access to the one lock owned by ControlService."""

    def __init__(self):
        self.lock = _thread.allocate_lock() if _thread is not None else None
        self.owner = None
        self.depth = 0

    def acquire(self):
        if self.lock is None:
            return
        current = _thread.get_ident()
        if self.owner == current:
            self.depth += 1
            return
        self.lock.acquire()
        self.owner = current
        self.depth = 1

    def release(self):
        if self.lock is None:
            return
        if self.owner != _thread.get_ident():
            raise RuntimeError("control API lock released by a non-owner")
        self.depth -= 1
        if self.depth == 0:
            self.owner = None
            self.lock.release()
