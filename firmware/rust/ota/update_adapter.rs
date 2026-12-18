//! All operations borrow the owner only while the caller holds s_lock.
//! Commands, journal entries and errors are copied before returning.
//! No callbacks or pointers into the owner cross this boundary.
#[cfg(not(target_arch = "xtensa"))]
use super::record::read_id;
use super::update::Update;
#[cfg(not(target_arch = "xtensa"))]
use crate::snapshots::UpdateRequest;
use core::{cell::UnsafeCell, ptr::NonNull};
#[cfg(any(feature = "queue-host", target_arch = "xtensa"))]
pub(super) mod queue;
#[cfg(any(feature = "update-host", target_arch = "xtensa"))]
pub(super) mod slot;
#[cfg(any(feature = "status-host", target_arch = "xtensa"))]
pub(super) mod view;

#[cfg_attr(
    not(any(feature = "update-host", target_arch = "xtensa")),
    allow(dead_code)
)]
pub(super) struct Buffer(NonNull<u8>);

struct Shared(UnsafeCell<Update>);
// SAFETY: the single data-plane lock excludes every other reader or
// writer. The synchronous calls below cannot release the lock or reenter.
unsafe impl Sync for Shared {}
static OWNER: Shared = Shared(UnsafeCell::new(Update::EMPTY));
unsafe fn exclusive<T>(f: impl FnOnce(&mut Update) -> T) -> T {
    f(unsafe { &mut *OWNER.0.get() })
}
#[cfg(not(target_arch = "xtensa"))]
unsafe fn error<'a>(message: *const u8) -> &'a [u8] {
    if message.is_null() {
        return &[];
    }
    let mut len = 0;
    while len < 95 && unsafe { *message.add(len) } != 0 {
        len += 1;
    }
    unsafe { core::slice::from_raw_parts(message, len) }
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_update_waiting(id: *const u8, elapsed: u32, timeout: u32) -> bool {
    unsafe { exclusive(|owner| owner.waiting(read_id(id), elapsed, timeout)) }
}
#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_update_state(state: u8, message: *const u8) {
    unsafe { exclusive(|owner| owner.state(state, error(message))) }
}
#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_update_busy() -> bool {
    unsafe { exclusive(|owner| owner.usb.storage() || owner.busy()) }
}
#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_update_streaming() -> bool {
    unsafe { exclusive(|owner| owner.streaming()) }
}
#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_update_usb_stream(in_use: bool) -> bool {
    unsafe { exclusive(|owner| owner.usb_stream(in_use)) }
}
#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_update_current(req: &UpdateRequest) -> bool {
    unsafe { exclusive(|owner| owner.current(req)) }
}
#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_update_restored(req: Option<&UpdateRequest>) {
    unsafe { exclusive(|owner| owner.restore(req)) }
}
#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_update_opened(existing: bool) {
    unsafe { exclusive(|owner| owner.opened(existing)) }
}
#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_update_journal(record: &super::record::Record, loaded: bool) {
    unsafe { exclusive(|owner| owner.journal(record, loaded)) }
}
#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_update_activating(req: &UpdateRequest) {
    unsafe { exclusive(|owner| owner.activating(req)) }
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_update_reset() {
    unsafe { exclusive(|owner| *owner = Update::EMPTY) }
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_update_loaded(state: i32, record: Option<&super::usb::Authority>) {
    unsafe { exclusive(|owner| owner.slots.load(state, record)) }
}
#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_update_slots(
    out: Option<&mut core::mem::MaybeUninit<super::usb::Authority>>,
) -> i32 {
    unsafe { exclusive(|owner| owner.slots.snapshot(out)) }
}
