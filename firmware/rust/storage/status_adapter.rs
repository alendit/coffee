//! A caller-owned snapshot. Sample the queue drivers before and after the
//! data-plane critical section. No reference is kept after returning.
use super::{health_adapter, log_adapter, resource_adapter};
use crate::{
    brew::recipes::Recipes, display, inbox_adapter, snapshots::DataPlaneStatus,
    transport::capture::history,
};
use core::mem::MaybeUninit;

unsafe extern "C" {
    fn coffee_slot_lock(enter: bool);
    safe fn coffee_slot_clock() -> u64;
    safe fn coffee_status_shots() -> u32;
    safe fn coffee_status_telemetry() -> u32;
    fn coffee_status_copy_locked(
        out: &mut MaybeUninit<DataPlaneStatus>,
        ready: &mut bool,
        overwritten: &mut u32,
    ) -> *const Recipes;
}

#[unsafe(no_mangle)]
extern "C" fn coffee_data_plane_status(out: Option<&mut MaybeUninit<DataPlaneStatus>>) -> bool {
    let Some(out) = out else {
        return false;
    };
    let history = history::snapshot();
    let shots = coffee_status_shots();
    let mut ready = false;
    let mut overwritten = 0;
    // SAFETY: the driver copies all fields into the caller's slot and
    // returns the permanent recipe book. Its reference and every owner
    // borrow end before the data-plane lock is released. The queue
    // drivers, history lock and clock are outside this section.
    let status = unsafe {
        coffee_slot_lock(true);
        let book = &*coffee_status_copy_locked(out, &mut ready, &mut overwritten);
        let status = out.assume_init_mut();
        let request = &book.status().request;
        status.native_request_valid = request.valid;
        status.native_request_requested_monotonic_us = request.requested_us;
        status.native_request_shot_id = request.shot_id;
        resource_adapter::snapshot_locked(status);
        health_adapter::snapshot_locked(status);
        inbox_adapter::snapshot_locked(status);
        log_adapter::snapshot_locked(status);
        coffee_slot_lock(false);
        status
    };
    (
        status.storage_queue_depth,
        status.storage_queue_high_water,
        status.storage_dropped_records,
    ) = history;
    status.shot_queue_depth = shots;
    status.touch_input_available = ready.into();
    status.touch_events_overwritten = overwritten;
    status.display_sampled_at_us = coffee_slot_clock();
    status.telemetry_queue_depth = coffee_status_telemetry();
    status.display_ui_stale =
        display::coffee_display_ui_stale(status.display_ui_available != 0).into();
    true
}
