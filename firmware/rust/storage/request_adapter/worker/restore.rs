//! The single storage worker supplies its permanent status record,
//! absolute filename and one aligned query slot, all outside the VM.
use super::{Scratch, Slot};
use crate::storage::{database::Handle, restore::Startup, sqlite_adapter::Store};
use core::{
    ffi::{CStr, c_char},
    mem::MaybeUninit,
    ptr::null,
};

unsafe extern "C" {
    #[link_name = "coffee_storage_directory"]
    pub(in crate::storage) safe fn directory() -> i32;
    fn set_shot_store_health(state: u8, message: *const c_char);
    fn coffee_startup_diagnostics_checkpoint(
        stage: *const c_char,
        task: *const c_char,
        status: *const c_char,
        error: *const c_char,
    );
}

pub(in crate::storage) fn terminated(out: &[u8; 64]) -> &CStr {
    if out[63] != 0 {
        return c"storage error";
    }
    // SAFETY: the last byte terminates the bounded message.
    unsafe { CStr::from_ptr(out.as_ptr().cast()) }
}
pub(in crate::storage) fn checkpoint(
    stage: &'static CStr,
    status: &'static CStr,
    error: Option<&CStr>,
) {
    unsafe {
        coffee_startup_diagnostics_checkpoint(
            stage.as_ptr(),
            c"storage".as_ptr(),
            status.as_ptr(),
            error.map_or(null(), CStr::as_ptr),
        )
    }
}

pub(in crate::storage) fn health(state: u8, error: Option<&CStr>) {
    unsafe { set_shot_store_health(state, error.map_or(null(), CStr::as_ptr)) }
}

pub(in crate::storage) struct Arena(*mut MaybeUninit<Slot>);
impl Arena {
    pub(in crate::storage) fn scratch(&mut self) -> Scratch<'_> {
        // SAFETY: the caller provided an exclusive slot. Delay forming a
        // reference until open has released any previous fit reservation.
        Scratch(unsafe { &mut *self.0 })
    }
}

#[inline(never)]
#[unsafe(no_mangle)]
pub(in crate::storage) unsafe extern "C" fn coffee_db_start(
    owner: Handle,
    slot: *mut MaybeUninit<Slot>,
    retry: &mut u64,
    path: *const c_char,
    initial: bool,
) -> bool {
    if owner.is_none() || slot.is_null() || !slot.is_aligned() || path.is_null() {
        return false;
    }
    let path = unsafe { CStr::from_ptr(path) };
    Startup { initial }.start(&mut Store::attach(owner), path, retry, &mut Arena(slot))
}
