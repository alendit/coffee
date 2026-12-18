//! All operations borrow the owner only while the caller holds s_lock.
//! Commands, journal entries and errors are copied before returning.
//! No callbacks or pointers into the owner cross this boundary.
use super::{record::read_id, update::Update};
use crate::snapshots::{UpdateRequest, UploadStatus};
use core::{cell::UnsafeCell, ptr::NonNull};
mod receive;
#[cfg(any(feature = "update-host", target_arch = "xtensa"))]
pub(super) mod slot;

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
unsafe fn locked<T>(f: impl FnOnce(&mut Update) -> T) -> T {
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

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_update_id(id: *const u8, out: Option<&mut [u8; 65]>) -> bool {
    let Some(value) = (unsafe { read_id(id) }) else {
        return false;
    };
    if let Some(out) = out {
        *out = *value;
    }
    true
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_update_present(id: *const u8) {
    if let Some(id) = unsafe { read_id(id) } {
        unsafe { locked(|owner| owner.present(id)) }
    }
}
#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_update_waiting(id: *const u8, elapsed: u32, timeout: u32) -> bool {
    unsafe { locked(|owner| owner.waiting(read_id(id), elapsed, timeout)) }
}
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_update_status(id: *const u8, out: &mut UploadStatus) -> bool {
    let id = if id.is_null() || unsafe { *id } == 0 {
        None
    } else if let Some(id) = unsafe { read_id(id) } {
        Some(id)
    } else {
        return false;
    };
    unsafe { locked(|owner| owner.observe(id, out)) }
}
#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_update_state(state: u8, message: *const u8) {
    unsafe { locked(|owner| owner.state(state, error(message))) }
}
#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_update_busy() -> bool {
    unsafe { locked(|owner| owner.usb.storage() || owner.busy()) }
}
#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_update_streaming() -> bool {
    unsafe { locked(|owner| owner.streaming()) }
}
#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_update_usb_stream(in_use: bool) -> bool {
    unsafe { locked(|owner| owner.usb_stream(in_use)) }
}
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_update_admit(
    req: &mut UpdateRequest,
    now: u64,
    activity: u64,
    data: *const u8,
) -> bool {
    let len = usize::from(req.prefix_length);
    let prefix = if len == 0 {
        &[][..]
    } else if len > 512 || data.is_null() {
        return false;
    } else {
        // The caller lends this many bytes only for the duration of admission.
        unsafe { core::slice::from_raw_parts(data, len) }
    };
    unsafe { locked(|owner| owner.submit(req, now, activity, prefix)) }
}
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_update_delivered(req: &UpdateRequest, sent: bool) {
    unsafe { locked(|owner| owner.delivered(req, sent)) }
}
#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_update_current(req: &UpdateRequest) -> bool {
    unsafe { locked(|owner| owner.current(req)) }
}
#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_update_restored(req: Option<&UpdateRequest>) {
    unsafe { locked(|owner| owner.restore(req)) }
}
#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_update_opened(existing: bool) {
    unsafe { locked(|owner| owner.opened(existing)) }
}
#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_update_journal(record: &super::record::Record, loaded: bool) {
    unsafe { locked(|owner| owner.journal(record, loaded)) }
}
#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_update_activating(req: &UpdateRequest) {
    unsafe { locked(|owner| owner.activating(req)) }
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_update_reset() {
    unsafe { locked(|owner| *owner = Update::EMPTY) }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_update_dual_status(
    record: &super::usb::Authority,
    id: *const u8,
    receive: Option<&super::usb::Upload>,
    durable: u32,
    failed: bool,
    out: &mut UploadStatus,
) -> bool {
    // An invalid, nonempty lookup key is still a request for a specific
    // image. It cannot fall back to the currently active slot.
    let key = if id.is_null() || unsafe { *id } == 0 {
        None
    } else {
        Some(unsafe { super::record::read_hex::<true>(id) }.unwrap_or(&[0; 65]))
    };
    record.status(key, receive, durable, failed, out)
}
