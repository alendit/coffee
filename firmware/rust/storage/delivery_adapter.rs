//! One synchronous loan from the storage task. Neither the event,
//! detached loss nor any reference into the query arena can escape.
use super::{
    database::Handle,
    fit::{Calibration, QUERY_BYTES},
    fit_adapter,
    sqlite_adapter::Store,
};
use crate::{
    pump::state::Access,
    recorder::queue_adapter as queue,
    snapshots::{ShotEvent, ShotLoss},
};
use core::{
    ffi::{CStr, c_char},
    mem::MaybeUninit,
};
pub(super) use queue::{acknowledge, history};

unsafe extern "C" {
    fn coffee_storage_failure(owner: Handle, code: i32);
    fn coffee_storage_health(owner: Handle, state: u8, fallback: *const c_char);
    safe fn coffee_record_clock() -> u64;
}

pub(super) fn now() -> u64 {
    coffee_record_clock()
}

pub(super) fn dropped() {
    let mut access = Access::enter();
    let (_, count) = access.delivery_counts();
    *count = count.saturating_add(1);
}

pub(super) fn lost(event: &ShotEvent) {
    queue::latch(event, false);
}

pub(super) struct Delivery<'a> {
    pub(super) store: Store,
    pub(super) retry: &'a mut u64,
    owner: Handle,
    slot: *mut Calibration,
}

impl Delivery<'_> {
    pub(super) fn capture_error(&self, code: i32) {
        unsafe { coffee_storage_failure(self.owner, code) }
    }

    pub(super) fn health(&self, state: u8, fallback: &CStr) {
        unsafe { coffee_storage_health(self.owner, state, fallback.as_ptr()) }
    }

    pub(super) fn fit(&mut self, event: &ShotEvent) -> bool {
        // SAFETY: this is the storage task's query arena. The reservation
        // rejects a second close until the previous fit finishes.
        unsafe { fit_adapter::coffee_db_fit_begin(self.owner, self.slot, QUERY_BYTES, event) }
    }
}

// SAFETY: the single consumer supplies its status and fit arena, and
// separate PSRAM slots for the event and the uninitialized loss copy.
// A null event requests recovery after the queue has drained.
#[inline(never)]
#[unsafe(no_mangle)]
pub(in crate::storage) unsafe extern "C" fn coffee_storage_deliver(
    owner: Handle,
    slot: *mut Calibration,
    retry: &mut u64,
    event: Option<&ShotEvent>,
    out: &mut MaybeUninit<ShotLoss>,
) -> bool {
    let Some(store) = Store::client(owner) else {
        return false;
    };
    let mut delivery = Delivery {
        store,
        retry,
        owner,
        slot,
    };
    let loss = queue::snapshot(out);
    match event {
        Some(event) => delivery.event(event, loss),
        None => loss.is_some_and(|snapshot| delivery.recover(snapshot)),
    }
}

#[cfg(any(target_arch = "xtensa", feature = "machine-host"))]
#[inline(never)]
#[unsafe(no_mangle)]
pub(in crate::storage) unsafe extern "C" fn coffee_storage_take(
    owner: Handle,
    out: &mut MaybeUninit<ShotEvent>,
    waiting: &mut bool,
) -> bool {
    unsafe extern "C" {
        fn coffee_storage_read(out: &mut MaybeUninit<ShotEvent>, peek: bool) -> bool;
    }
    let Some(store) = Store::client(owner) else {
        return false;
    };
    if store.fit_slot().is_some() {
        // SAFETY: FreeRTOS copies the entire tagged event on success.
        if !unsafe { coffee_storage_read(out, true) } {
            return false;
        }
        if super::delivery::defer(unsafe { out.assume_init_ref() }) {
            *waiting = true;
            return false;
        }
    }
    unsafe { coffee_storage_read(out, false) }
}
