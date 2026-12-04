"""CoreS3 witness for uncontended and contended MicroPython lock paths.

Run only after a firmware build containing the waiter-aware lock patch. The
probe uses Python locks and timing only; it does not access machine I/O.
"""
import _thread
import time


def run():
    lock = _thread.allocate_lock()
    started = time.ticks_us()
    for _ in range(1000):
        lock.acquire()
        lock.release()
    uncontended_us = time.ticks_diff(time.ticks_us(), started)

    held = _thread.allocate_lock()
    ready = _thread.allocate_lock()
    done = _thread.allocate_lock()
    held.acquire()
    ready.acquire()
    done.acquire()
    worker_result = [False]

    def waiter():
        ready.release()
        worker_result[0] = held.acquire()
        held.release()
        done.release()

    _thread.start_new_thread(waiter, ())
    ready.acquire()
    # Let the worker pass its ready signal and enter the blocking lock path.
    time.sleep_ms(10)
    handoff_started = time.ticks_us()
    held.release()
    while not done.acquire(0):
        if time.ticks_diff(time.ticks_us(), handoff_started) > 1000000:
            raise RuntimeError("blocked lock waiter did not make progress")
        time.sleep_ms(1)
    handoff_us = time.ticks_diff(time.ticks_us(), handoff_started)
    if worker_result[0] is not True:
        raise RuntimeError("blocked lock waiter did not acquire the lock")

    result = {"uncontended_pairs": 1000,
              "uncontended_total_us": uncontended_us,
              "contended_handoff_us": handoff_us,
              "worker_acquired": worker_result[0]}
    print("THREAD_LOCK_FASTPATH", result)
    return result


run()
