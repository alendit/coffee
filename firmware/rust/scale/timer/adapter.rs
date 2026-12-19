//! All calls are serialized by owner_mux before crossing the ABI. The
//! manager releases the lock before submitting a detached payload to NimBLE.
use super::*;
use core::cell::UnsafeCell;

struct Timer(UnsafeCell<(Owner, Queue)>);
unsafe impl Sync for Timer {}
// SAFETY: both records contain only integers and arrays of integers.
// Zero denotes an idle timer with no pending events, including at boot.
static TIMER: Timer = Timer(UnsafeCell::new(unsafe { core::mem::zeroed() }));

// SAFETY: caller holds owner_mux. No callback or reference escapes a turn.
pub(in crate::scale) unsafe fn locked<T>(f: impl FnOnce(&mut Owner, &mut Queue) -> T) -> T {
    let (owner, events) = unsafe { &mut *TIMER.0.get() };
    f(owner, events)
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_timer_admit(
    event: &Event,
    online: bool,
    now: u64,
    timeout: u64,
    invalid_state: i32,
) -> bool {
    unsafe {
        locked(|owner, events| admit(owner, events, event, online, now, timeout, invalid_state))
    }
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_timer_drain(link: &Link, now: u64, timeout: u64) -> bool {
    unsafe { locked(|owner, events| drain(owner, events, link, now, timeout)) }
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_timer_prepare(
    link: &Link,
    busy: bool,
    now: u64,
    timeout: u64,
    invalid_state: i32,
    payload: &mut MaybeUninit<[u8; 6]>,
) -> u8 {
    let mut bytes = [0; 6];
    let command = unsafe {
        locked(|owner, _| prepare(owner, link, busy, now, timeout, invalid_state, &mut bytes))
    };
    if command != 0 {
        payload.write(bytes);
    }
    command
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_timer_receipt(
    generation: u32,
    kind: u8,
    address: Option<&[u8; 6]>,
    submitted: u8,
    result: i32,
    now: u64,
) -> bool {
    unsafe { locked(|owner, _| receipt(owner, generation, kind, address, submitted, result, now)) }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_timer_snapshot(out: &mut MaybeUninit<Status>) -> u32 {
    unsafe { locked(|owner, queue| snapshot(owner, queue, out)) }
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_timer_expire(now: u64) -> bool {
    unsafe { locked(|owner, _| coffee_bookoo_timer_expire(Some(owner), now)) }
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_timer_connection_lost(generation: u32, status: i32) {
    unsafe {
        locked(|owner, _| coffee_bookoo_timer_connection_lost(Some(owner), generation, status))
    }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_timer_write_pending() -> bool {
    unsafe { locked(|owner, _| coffee_bookoo_timer_write_pending(Some(owner))) }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_timer_deadline_us() -> u64 {
    unsafe {
        locked(
            |owner, _| match coffee_bookoo_timer_deadline_us(Some(owner)) {
                0 => u64::MAX,
                deadline => deadline,
            },
        )
    }
}
