"""Run the firmware workspace loop for the lifetime of a host test."""
import threading
from types import SimpleNamespace
from unittest import mock

from firmware import workspace as workspace_module


def start_workspace_worker(test, workspace):
    stop = threading.Event()
    previous_sleep = workspace_module._sleep_ms
    worker = None

    def idle(milliseconds):
        # A display editor test can have more than one live workspace.
        if threading.current_thread() is not worker:
            return previous_sleep(milliseconds)
        if stop.wait(milliseconds / 1000):
            raise SystemExit

    def start(target, args):
        nonlocal worker
        worker = threading.Thread(target=target, args=args, daemon=True)
        worker.start()
        test.addCleanup(close)
        return worker.ident

    def close():
        stop.set()
        worker.join(timeout=2)
        test.assertFalse(worker.is_alive(), "workspace worker did not exit")

    test.enterContext(mock.patch.object(workspace_module, "_sleep_ms", idle))
    # CPython needs its default stack in place of the ESP's 12 KiB stack.
    host = SimpleNamespace(stack_size=lambda size: 0, start_new_thread=start)
    with mock.patch.object(workspace_module, "_thread", host):
        workspace.start()
    return workspace
