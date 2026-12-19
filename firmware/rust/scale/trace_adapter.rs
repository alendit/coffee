//! The radio lock protects the trace across callbacks and VM queries.
//! A packet writer borrows only its own byte array outside that lock.
use super::trace::{CAPACITY, Packet, Record, Snapshot, Trace};
use core::{cell::UnsafeCell, mem::MaybeUninit};

struct State(UnsafeCell<Trace>);
// SAFETY: all entries require owner_mux. The two-phase payload loan is
// independent of the metadata and pins the storage until completion.
unsafe impl Sync for State {}
// SAFETY: Snapshot contains only integer counters and booleans. Zero
// means empty, with neither a connection nor an active deadline.
const EMPTY: Snapshot = unsafe { core::mem::zeroed() };
static STATE: State = State(UnsafeCell::new(Trace::empty(EMPTY)));

pub(super) unsafe fn locked<T>(f: impl FnOnce(&mut Trace) -> T) -> T {
    let owner = unsafe { &mut *STATE.0.get() };
    f(owner)
}

#[unsafe(no_mangle)]
extern "C" fn coffee_scale_att_trace_state_name(state: u8) -> *const core::ffi::c_char {
    super::trace::state_name(state).as_ptr()
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_att_trace_init() {
    unsafe {
        locked(|s| {
            *s = Trace::empty(EMPTY);
        })
    }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_att_trace_storage() -> u8 {
    unsafe { locked(|s| s.reserve_storage()) }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_att_trace_set_storage(
    records: *mut Record,
    capacity: u16,
) -> bool {
    unsafe {
        locked(|s| {
            let count = usize::from(capacity);
            // The adapter provides zeroed permanent PSRAM or null on allocation failure.
            // Never construct a slice until the capacity has been checked.
            let slots = if records.is_null() || count == 0 || count > CAPACITY {
                &[]
            } else {
                core::slice::from_raw_parts(records, count)
            };
            s.install(slots)
        })
    }
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_att_trace_arm(id: u32, now: u64, ms: u32) -> bool {
    unsafe { locked(|s| s.arm(id, now, ms)) }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_att_trace_start(now: u64, ms: u32) -> u32 {
    unsafe { locked(|s| s.start(now, ms)) }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_att_trace_state() -> u8 {
    unsafe { locked(|s| s.view.state) }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_att_trace_storage_failed() -> bool {
    unsafe { locked(|s| s.failed) }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_att_trace_generation(handle: u16) -> u32 {
    unsafe { locked(|s| s.generation(handle)) }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_att_trace_connected(h: u16, g: u32, now: u64) -> bool {
    unsafe { locked(|s| s.connect(h, g, now, false)) }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_att_trace_bind_birth(h: u16, g: u32, now: u64) -> bool {
    unsafe { locked(|s| s.connect(h, g, now, true)) }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_att_trace_reserve_packet(
    time: u64,
    direction: u8,
    handle: u16,
    generation: u32,
    cid: u16,
    length: usize,
    destination: &mut MaybeUninit<*mut u8>,
    count: &mut MaybeUninit<u16>,
) -> u64 {
    unsafe {
        locked(|s| {
            destination.write(core::ptr::null_mut());
            count.write(0);
            let Some((cookie, slot, n)) = s.reserve(
                Packet {
                    time,
                    direction,
                    handle,
                    generation,
                    cid,
                },
                length,
                None,
            ) else {
                return 0;
            };
            // Only this payload is on loan until complete_copy. Metadata remains
            // behind the radio lock. No page exposes a slot while COPYING is set.
            destination.write(slot.pdu.get().cast());
            count.write(n);
            cookie
        })
    }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_att_trace_complete_copy(cookie: u64, ok: bool) -> bool {
    unsafe { locked(|s| s.copied(cookie, ok)) }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_att_trace_receive_fault(
    time: u64,
    handle: u16,
    generation: u32,
    cid: u16,
    result: i32,
) -> u64 {
    unsafe {
        locked(|s| {
            s.reserve(
                Packet {
                    time,
                    direction: 1,
                    handle,
                    generation,
                    cid,
                },
                0,
                Some(result),
            )
            .map_or(0, |(cookie, _, _)| cookie)
        })
    }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_att_trace_finish_packet(cookie: u64, result: i32) -> bool {
    unsafe { locked(|s| s.finish(cookie, result)) }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_att_trace_stop(now: u64) -> bool {
    unsafe { locked(|s| s.stop(now)) }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_att_trace_disconnected(
    now: u64,
    h: u16,
    g: u32,
    status: u16,
) -> bool {
    unsafe { locked(|s| s.disconnect(now, h, g, status)) }
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_att_trace_expire(now: u64) -> bool {
    unsafe { locked(|s| s.expire(now)) }
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_att_trace_next_deadline(deadline: &mut MaybeUninit<u64>) -> bool {
    unsafe {
        locked(|s| {
            let Some(at) = s.deadline() else {
                return false;
            };
            deadline.write(at);
            true
        })
    }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_att_trace_record_gattc_timeout(
    time: u64,
    handle: u16,
    cid: u16,
    opcode: u8,
    generation: u32,
    status: i32,
    reason: u8,
    result: i32,
) -> bool {
    unsafe {
        locked(|s| {
            s.timeout(
                Packet {
                    time,
                    direction: 0,
                    handle,
                    generation,
                    cid,
                },
                opcode,
                status,
                reason,
                result,
            )
        })
    }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_att_trace_snapshot(out: &mut MaybeUninit<Snapshot>) {
    unsafe {
        locked(|s| {
            out.write(s.view);
        })
    }
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_att_trace_copy_page(
    id: u32,
    cursor: u32,
    out: *mut Record,
    limit: usize,
    next: &mut MaybeUninit<u32>,
) -> usize {
    unsafe {
        locked(|s| {
            if out.is_null() {
                return 0;
            }
            let Some(page) = s.page(id, cursor, limit) else {
                return 0;
            };
            // The binding supplies a separate page of at least limit records.
            // Only completed slots are copied, with the lock held throughout.
            core::ptr::copy_nonoverlapping(page.as_ptr(), out, page.len());
            next.write(cursor + page.len() as u32);
            page.len()
        })
    }
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_att_trace_page_complete(cursor: u32) -> bool {
    unsafe { locked(|s| s.complete(cursor)) }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_att_trace_read(
    id: u32,
    cursor: u32,
    out: &mut MaybeUninit<Record>,
    status: &mut MaybeUninit<super::trace::PageStatus>,
) -> bool {
    // SAFETY: the owner lock excludes all metadata changes and the VM
    // provides a separate output slot. read never lends a pending payload.
    unsafe {
        locked(|s| {
            let Some((page, record)) = s.read(id, cursor) else {
                return false;
            };
            if let Some(record) = record {
                core::ptr::copy_nonoverlapping(record, out.as_mut_ptr(), 1);
            }
            status.write(page);
            true
        })
    }
}
