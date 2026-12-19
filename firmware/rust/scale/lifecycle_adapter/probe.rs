//! Detached values only. As with other lifecycle operations, every
//! call requires the BLE owner lock.
use super::{MaybeUninit, locked};
use crate::scale::probe::{Probe, ReadResult};

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_probe_busy_locked() -> bool {
    unsafe { locked(|o| o.probe.busy() || o.readback.pending()) }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_probe_request_locked(
    kind: u32,
    available: bool,
    id: &mut u32,
) -> bool {
    unsafe {
        locked(|o| {
            o.probe_request(kind, available).is_some_and(|next| {
                *id = next;
                true
            })
        })
    }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_probe_commit_locked(kind: u32, id: u32) {
    unsafe { locked(|o| o.probe_commit(kind, id)) }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_probe_start_locked(
    kind: u32,
    id: u32,
    available: bool,
    error: i32,
    connection: &mut u16,
    generation: &mut u32,
) -> bool {
    unsafe {
        locked(|o| {
            o.probe_start(kind, id, available, error).is_some_and(|v| {
                *connection = v.handle;
                *generation = v.generation;
                true
            })
        })
    }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_probe_reject_locked(id: u32, error: i32) {
    unsafe { locked(|o| o.probe.reject(id, error)) }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_probe_snapshot_locked(
    out: &mut MaybeUninit<Probe>,
    mtu: &mut MaybeUninit<u16>,
    cccd: &mut MaybeUninit<u16>,
) {
    unsafe {
        locked(|o| {
            out.write(o.probe);
            mtu.write(o.probe_mtu);
            cccd.write(o.probe_cccd);
        })
    }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_probe_generation_locked(id: u32, connection: u16) -> u32 {
    unsafe { locked(|o| o.probe.generation(id, connection)) }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_probe_matches_locked(
    kind: u32,
    id: u32,
    connection: u16,
    generation: u32,
) -> bool {
    unsafe { locked(|o| o.probe_event(kind, id, connection, generation)) }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_probe_finish_locked(
    id: u32,
    connection: u16,
    generation: u32,
    status: i32,
    value: u16,
) -> bool {
    unsafe { locked(|o| o.probe.finish(id, connection, generation, status, value)) }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_probe_disconnect_locked(
    connection: u16,
    generation: u32,
    status: i32,
) {
    unsafe { locked(|o| o.probe.disconnect(connection, generation, status)) }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_probe_lost_locked(error: i32) {
    unsafe { locked(|o| o.probe.lost(error)) }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_probe_clear_locked(reset_descriptor: bool) {
    unsafe { locked(|o| o.probe_clear(reset_descriptor)) }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_probe_descriptor_locked(
    id: u32,
    connection: u16,
    generation: u32,
    handle: u16,
) {
    unsafe { locked(|o| o.probe_descriptor(id, connection, generation, handle)) }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_readback_begin_locked(connection: u16, descriptor: u16) -> u32 {
    unsafe { locked(|o| o.begin_readback(connection, descriptor)) }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_readback_result_locked(
    generation: u32,
    result: &ReadResult,
    attribute: bool,
    submission: bool,
) {
    unsafe { locked(|o| o.read_result(generation, *result, attribute, submission)) }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_readback_snapshot_locked(out: &mut MaybeUninit<ReadResult>) {
    out.write(unsafe { locked(|o| o.readback.result) });
}
