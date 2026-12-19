//! One loss ledger shared by telemetry and the storage worker. No
//! platform queue operation runs inside the data-plane critical section.
use super::queue::Ledger;
use crate::{
    pump::state::Access,
    snapshots::{ShotEvent, ShotLoss},
};
use core::{cell::UnsafeCell, mem::MaybeUninit};

unsafe extern "C" {
    fn coffee_event_publish(high: u32, dropped: u32, generation: u32);
    fn coffee_event_drop(kind: u8, at: u64);
    pub(super) safe fn coffee_event_available() -> bool;
    pub(super) safe fn coffee_event_space() -> u32;
    pub(super) safe fn coffee_event_send(event: &ShotEvent, depth: &mut u32) -> bool;
}

struct Shared(UnsafeCell<Ledger>);
// SAFETY: only locked() accesses this storage. All callers hold the
// existing data-plane lock and no borrow survives its critical section.
unsafe impl Sync for Shared {}
static SHARED: Shared = Shared(UnsafeCell::new(Ledger::EMPTY));

// Reuse the producer's access slot on the queue-unavailable path.
#[inline(always)]
fn locked<T>(f: impl FnOnce(&mut Ledger, &mut Access) -> T) -> T {
    let mut access = Access::enter();
    // SAFETY: private operations below cannot reenter the ledger. The two
    // status adapters copy scalar values into disjoint fields under lock.
    f(unsafe { &mut *SHARED.0.get() }, &mut access)
}

fn publish(q: &Ledger) {
    unsafe {
        coffee_event_publish(q.high_water, q.dropped, q.generation());
    }
}

pub(super) fn prepare(event: &mut ShotEvent) -> bool {
    locked(|q, access| q.prepare(access, event))
}

pub(super) fn receipt(event: &ShotEvent, depth: Option<u32>) {
    locked(|q, _| {
        q.receipt(event, depth);
        if depth.is_none() {
            unsafe { coffee_event_drop(event.kind, event.event_at_us) }
        }
        publish(q);
    });
}

#[inline(always)]
pub(crate) fn latch(event: &ShotEvent, dropped: bool) -> u32 {
    locked(|q, _| {
        let generation = q.latch(event, dropped);
        publish(q);
        generation
    })
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
extern "C" fn coffee_event_lost(event: &ShotEvent) -> u32 {
    latch(event, false)
}

pub(crate) fn snapshot(out: &mut MaybeUninit<ShotLoss>) -> Option<&mut ShotLoss> {
    locked(|q, _| q.snapshot().map(|pending| out.write(*pending)))
}

// Allocate the lock guard only after SQLite has released its frames.
#[inline(never)]
pub(crate) fn acknowledge(generation: u32, revision: u32) -> bool {
    locked(|q, _| q.acknowledge(generation, revision))
}

#[cfg(any(target_arch = "xtensa", feature = "delivery-host"))]
pub(crate) fn history() {
    unsafe extern "C" {
        fn coffee_storage_history(revision: u32);
        safe fn coffee_data_plane_control_owner_wake_ui();
    }
    locked(|q, _| unsafe { coffee_storage_history(q.advance_history()) });
    coffee_data_plane_control_owner_wake_ui();
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
extern "C" fn coffee_loss_snapshot(out: &mut MaybeUninit<ShotLoss>) -> bool {
    snapshot(out).is_some()
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
extern "C" fn coffee_loss_ack(generation: u32, revision: u32) -> bool {
    acknowledge(generation, revision)
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
extern "C" fn coffee_event_emit(event: &mut ShotEvent) -> bool {
    super::queue::emit(event)
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
extern "C" fn coffee_event_reset() {
    locked(|q, _| {
        *q = Ledger::EMPTY;
        publish(q);
    });
}
