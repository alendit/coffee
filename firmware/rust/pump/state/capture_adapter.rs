//! The data-plane lock protects both the identity snapshot and the slot
//! directory. Only unpublished candidate memory can ever be freed.
use super::{
    Access, Id,
    capture::{Capture, Observation, Pool, Sealed},
};
use crate::snapshots::{DebugStatus, PumpDebug, PumpReceipt};
use core::{
    cell::UnsafeCell,
    mem::MaybeUninit,
    sync::atomic::{AtomicBool, Ordering},
};

unsafe extern "C" {
    fn coffee_capture_allocate(bytes: usize) -> *mut Pool;
    fn coffee_capture_free(pool: *mut Pool);
}

struct Directory(UnsafeCell<Capture>);
// SAFETY: all access is scoped to the same data-plane critical section.
// A sealed slot leaves the directory before the lock is released.
unsafe impl Sync for Directory {}
static DIRECTORY: Directory = Directory(UnsafeCell::new(Capture::EMPTY));
static INSTALLED: AtomicBool = AtomicBool::new(false);
static ENABLED: AtomicBool = AtomicBool::new(false);

fn locked<T>(f: impl FnOnce(&mut Capture, &Access) -> T) -> T {
    let access = Access::enter();
    // SAFETY: these critical sections do not nest or call external code.
    f(unsafe { &mut *DIRECTORY.0.get() }, &access)
}

#[unsafe(no_mangle)]
extern "C" fn coffee_data_plane_flow_debug_capture_configure(enabled: bool) -> bool {
    let mut pool = core::ptr::null_mut();
    if enabled && !INSTALLED.load(Ordering::Acquire) {
        pool = unsafe { coffee_capture_allocate(size_of::<Pool>()) };
        if pool.is_null() {
            return false;
        }
    }
    locked(|state, _| {
        if !pool.is_null() && !INSTALLED.load(Ordering::Relaxed) {
            // SAFETY: calloc supplies a zeroed, aligned, exclusive pair of
            // integer/float records. The winning allocation lives until reset.
            state.install(unsafe { &mut *pool });
            pool = core::ptr::null_mut();
            INSTALLED.store(true, Ordering::Release);
        }
        state.configure(enabled);
        ENABLED.store(enabled, Ordering::Release);
    });
    if !pool.is_null() {
        unsafe { coffee_capture_free(pool) };
    }
    true
}

#[unsafe(no_mangle)]
extern "C" fn coffee_data_plane_flow_debug_capture_status(
    out: Option<&mut MaybeUninit<DebugStatus>>,
) -> bool {
    let Some(out) = out else { return false };
    let status = out.write(DebugStatus::EMPTY);
    locked(|state, _| state.status(status));
    true
}

pub(super) fn snapshot(index: &mut i8, begin: bool, observation: Observation<'_>) {
    if (begin && !ENABLED.load(Ordering::Acquire)) || (!begin && *index < 0) {
        return;
    }
    locked(|state, access| {
        // Both views are immutable and expire before releasing the guard.
        let (runtime, recipe) = access.identity();
        state.snapshot(index, begin, &observation, runtime, recipe);
    });
}

pub(super) fn decision(slot: i8, shot: &Id, decision: &PumpDebug) {
    if slot >= 0 && ENABLED.load(Ordering::Acquire) {
        locked(|state, _| state.decision(slot, shot, decision));
    }
}

pub(in crate::pump) fn reserve(shot: &Id) -> bool {
    ENABLED.load(Ordering::Acquire) && locked(|state, _| state.reserve(shot))
}

pub(in crate::pump) fn complete(shot: &Id, receipt: Option<&PumpReceipt>) {
    locked(|state, _| state.complete(shot, receipt));
}

pub(crate) fn take() -> Option<Sealed> {
    if !INSTALLED.load(Ordering::Acquire) {
        return None;
    }
    locked(|state, access| state.take(access.busy()))
}

pub(crate) fn restore(slot: Sealed, result: Option<i32>) -> bool {
    locked(|state, _| state.restore(slot, result))
}

// Drive individual producer edges in the host SQLite replay without
// exposing the mutable directory or its PSRAM buffers.
#[cfg(not(target_arch = "xtensa"))]
mod replay {
    use super::*;
    use crate::pump::{Model, Settings, learn::Learning};
    #[unsafe(no_mangle)]
    extern "C" fn coffee_capture_observe(
        slot: &mut i8,
        begin: bool,
        shot: &Id,
        at: u64,
        settings: &Settings,
        model: &Model,
        posterior: &Learning,
    ) {
        snapshot(
            slot,
            begin,
            Observation {
                shot,
                revision: 1,
                model_revision: 1,
                start: 1_000_000,
                at,
                settings,
                model,
                posterior,
            },
        );
    }
    #[unsafe(no_mangle)]
    extern "C" fn coffee_capture_decide(slot: i8, shot: &Id, row: &PumpDebug) {
        decision(slot, shot, row);
    }
    #[unsafe(no_mangle)]
    extern "C" fn coffee_capture_reserve(shot: &Id) -> bool {
        reserve(shot)
    }
    #[unsafe(no_mangle)]
    extern "C" fn coffee_capture_complete(shot: &Id, receipt: Option<&PumpReceipt>) {
        complete(shot, receipt);
    }
}
