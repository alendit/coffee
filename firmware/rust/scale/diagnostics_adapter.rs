//! All shared access requires the existing NimBLE owner_mux. The VM only
//! receives detached copies and never holds the lock while sorting.
use super::diagnostics::{self, Event, History, Receive, Snapshot, Status};
use core::{cell::UnsafeCell, ffi::c_char, mem::MaybeUninit};

struct State {
    history: History,
    receive: Receive,
}
struct Shared(UnsafeCell<State>);
// SAFETY: every reader and writer holds owner_mux for the entire borrow.
unsafe impl Sync for Shared {}
// SAFETY: the empty ring and counters consist only of integers, flags and
// opaque union bytes. Zero means no pending termination or recorded event.
static STATE: Shared = Shared(UnsafeCell::new(unsafe { core::mem::zeroed() }));

unsafe fn locked<T>(f: impl FnOnce(&mut State) -> T) -> T {
    f(unsafe { &mut *STATE.0.get() })
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_test_att_seed(counters: &Receive) {
    unsafe { locked(|s| s.receive = *counters) }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_att_rx_diag_dispatch(handle: u16, opcode: u8) {
    unsafe { locked(|s| s.receive.dispatch(handle, opcode)) }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_att_rx_diag_notify_pullup_failure(handle: u16, result: i32) {
    unsafe { locked(|s| s.receive.failed(handle, result)) }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_att_rx_diag_snapshot(out: &mut MaybeUninit<Receive>) {
    out.write(unsafe { locked(|s| s.receive) });
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_link_diag_init() {
    unsafe { locked(|s| s.history.reset()) }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_link_diag_record(event: &Event) -> u32 {
    unsafe { locked(|s| s.history.record(*event)) }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_link_diag_record_termination(
    time: u64,
    handle: u16,
    generation: u32,
    origin: u8,
    reason: u8,
    status: i32,
) {
    unsafe {
        locked(|s| {
            s.history
                .terminate(time, handle, generation, origin, reason, status)
        })
    }
}

#[cfg(any(
    all(target_arch = "xtensa", feature = "ble-diagnostics"),
    feature = "scale-host"
))]
pub(super) unsafe fn complete(kind: u8, link: &crate::snapshots::RadioLink) {
    unsafe {
        locked(|s| {
            s.history.complete(
                kind,
                link.received_us,
                link.connection,
                link.generation,
                link.status,
            )
        })
    }
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_link_diag_record_disconnect(
    time: u64,
    handle: u16,
    generation: u32,
    status: i32,
) {
    unsafe {
        locked(|s| {
            s.history
                .complete(diagnostics::DISCONNECT, time, handle, generation, status)
        })
    }
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_link_diag_record_termination_failure(
    time: u64,
    handle: u16,
    generation: u32,
    status: i32,
) {
    unsafe {
        locked(|s| {
            s.history
                .complete(diagnostics::FAILURE, time, handle, generation, status)
        })
    }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_link_diag_status(out: &mut MaybeUninit<Status>) {
    out.write(unsafe { locked(|s| s.history.view.status) });
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_link_diag_snapshot(out: &mut MaybeUninit<Snapshot>) {
    // The full ring goes directly to caller storage. Only the explicit
    // history query takes this copy. The regular poll uses Status above.
    unsafe {
        locked(|s| {
            out.as_mut_ptr()
                .copy_from_nonoverlapping(&s.history.view, 1)
        })
    }
}

#[unsafe(no_mangle)]
extern "C" fn coffee_scale_link_diag_sort_snapshot(out: &mut Snapshot) {
    out.sort()
}

#[unsafe(no_mangle)]
extern "C" fn coffee_scale_att_rx_diag_bucket(value: u8) -> *const c_char {
    diagnostics::bucket(value).as_ptr()
}

#[unsafe(no_mangle)]
extern "C" fn coffee_scale_link_diag_kind_name(value: u8) -> *const c_char {
    diagnostics::kind(value).as_ptr()
}

#[unsafe(no_mangle)]
extern "C" fn coffee_scale_link_diag_origin_name(value: u8) -> *const c_char {
    diagnostics::origin(value).as_ptr()
}
