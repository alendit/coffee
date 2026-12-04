"""Async waits and receipt polling shared by typed routes."""

try:
    import uasyncio as asyncio
except ImportError:
    import asyncio

import time

async def _sleep_ms(milliseconds):
    if hasattr(asyncio, "sleep_ms"):
        await asyncio.sleep_ms(milliseconds)
    else:
        await asyncio.sleep(milliseconds / 1000.0)


def _monotonic_ms():
    if hasattr(time, "ticks_ms"):
        return time.ticks_ms()
    return int(time.monotonic() * 1000)


def _elapsed_ms(start_ms):
    now_ms = _monotonic_ms()
    if hasattr(time, "ticks_diff") and hasattr(time, "ticks_ms"):
        return time.ticks_diff(now_ms, start_ms)
    return now_ms - start_ms


def _new_threadsafe_flag():
    factory = getattr(asyncio, "ThreadSafeFlag", None)
    return factory() if callable(factory) else asyncio.Event()


async def _wait_for_flag(flag, timeout_ms):
    if timeout_ms is None:
        await flag.wait()
        return True
    if timeout_ms <= 0:
        return False
    wait_for_ms = getattr(asyncio, "wait_for_ms", None)
    try:
        if callable(wait_for_ms):
            await wait_for_ms(flag.wait(), timeout_ms)
        else:
            await asyncio.wait_for(flag.wait(), timeout_ms / 1000.0)
    except Exception as exc:
        if type(exc).__name__ == "TimeoutError":
            return False
        raise
    return True


async def _wait_control_owner_request(control_service, request,
                                      timeout_ms=2000):
    start_ms = _monotonic_ms()
    waiter = _new_threadsafe_flag()
    try:
        already_complete = control_service.register_owner_request_waiter(
            request, waiter)
        while not already_complete:
            remaining_ms = timeout_ms - _elapsed_ms(start_ms)
            if remaining_ms <= 0 or not await _wait_for_flag(
                    waiter, remaining_ms):
                raise control_service.owner_request_timeout(request)
            state, result, error = \
                control_service.owner_request_wait_status(request)
            if state == "complete":
                if error is not None:
                    raise error
                return result
        state, result, error = control_service.owner_request_wait_status(request)
        if error is not None:
            raise error
        return result
    finally:
        control_service.unregister_owner_request_waiter(request, waiter)


async def _wait_config_job(service, job_id, timeout_ms=7000):
    start_ms = _monotonic_ms()
    waiter = _new_threadsafe_flag()
    try:
        result = service.register_job_waiter(job_id, waiter)
        if result is not None:
            return result
        remaining_ms = timeout_ms - _elapsed_ms(start_ms)
        if remaining_ms <= 0 or not await _wait_for_flag(waiter, remaining_ms):
            return {"config_job_id": job_id, "state": "pending",
                    "error": "settings worker is still running"}
        return service.job(job_id)
    finally:
        service.unregister_job_waiter(job_id, waiter)


def _configuration_error_status(code):
    if code in ("invalid_target", "invalid_setting", "invalid_settings",
                "invalid_revision", "invalid_request_id", "invalid_enabled",
                "invalid_temperature", "invalid_runtime"):
        return 400
    if code in ("stale_runtime", "stale_revision", "request_id_conflict",
                "settings_busy", "service_capacity"):
        return 409
    return 503
