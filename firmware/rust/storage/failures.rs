//! Preserve the first failure of each kind for the lifetime of the
//! machine. Subsequent failures skip the SD probe and queue snapshots.
#![forbid(unsafe_code)]
use super::failure_adapter::{locked, sample};

#[cfg(any(target_arch = "xtensa", feature = "logs-host"))]
#[inline(never)]
pub(super) fn capture(
    path: &[u8; 48],
    errno: i32,
    stream: bool,
    written: usize,
    requested: usize,
    elapsed: u64,
) {
    if locked(|s| s.first_capture_failure.valid != 0) {
        return;
    }
    let c = sample();
    locked(|s| {
        let first = &mut s.first_capture_failure;
        if first.valid != 0 {
            return;
        }
        first.occurred_monotonic_us = c.occurred;
        first.sd_total_bytes = c.total;
        first.sd_free_bytes = c.free;
        first.sd_info_valid = c.valid as u8;
        first.capture_queue_depth = c.capture.depth;
        first.capture_queue_high_water = c.capture.high;
        first.capture_queue_dropped = c.capture.dropped;
        first.shot_queue_depth = c.shots.depth;
        first.shot_queue_high_water = c.shots.high;
        first.shot_queue_dropped = c.shots.dropped;
        first.path = *path;
        first.error_number = errno as u32;
        first.bytes_written = written as u32;
        first.bytes_requested = requested as u32;
        first.failed_latency_us = elapsed.min(u32::MAX as u64) as u32;
        first.stream_error = stream as u8;
        first.valid = 1;
    })
}

#[cfg(any(
    target_arch = "xtensa",
    feature = "delivery-host",
    all(feature = "logs-host", feature = "sqlite-host")
))]
#[inline(never)]
pub(super) fn database(store: &super::sqlite_adapter::Store, result: i32) {
    const IOERR: i32 = 10;
    const CANTOPEN: i32 = 14;
    if locked(|s| s.first_shot_store_failure.valid != 0) {
        return;
    }
    let extended = store.extended_error(result);
    let c = sample();
    // An earlier VFS message can still exist on an unrelated SQL error.
    let mut detail = [0; 48];
    let valid =
        matches!(result & 0xff, IOERR | CANTOPEN) && super::failure_adapter::vfs_error(&mut detail);
    locked(|s| {
        let first = &mut s.first_shot_store_failure;
        if first.valid != 0 {
            return;
        }
        first.occurred_monotonic_us = c.occurred;
        first.sd_total_bytes = c.total;
        first.sd_free_bytes = c.free;
        first.sd_info_valid = c.valid as u8;
        first.capture_queue_depth = c.capture.depth;
        first.capture_queue_high_water = c.capture.high;
        first.capture_queue_dropped = c.capture.dropped;
        first.shot_queue_depth = c.shots.depth;
        first.shot_queue_high_water = c.shots.high;
        first.shot_queue_dropped = c.shots.dropped;
        first.result_code = result as u32;
        first.extended_result_code = extended as u32;
        first.vfs_error = detail;
        first.vfs_error_valid = valid as u8;
        first.valid = 1;
    })
}
