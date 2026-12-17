//! The binding serializes callers and supplies zeroed, aligned storage for
//! one Startup. It cannot inspect private resource slots between operations.
use super::boot::{Command, Startup};
use core::{
    ffi::c_void,
    ptr::null_mut,
    sync::atomic::{AtomicPtr, Ordering},
};

static BREW_WORKSPACE: AtomicPtr<c_void> = AtomicPtr::new(null_mut());

#[unsafe(no_mangle)]
extern "C" fn coffee_boot_next(owner: &mut Startup, cmd: &mut Command, ok: bool) -> u8 {
    let op = owner.next(cmd, ok);
    if let Some(scratch) = cmd.handoff(op) {
        BREW_WORKSPACE.store(scratch.as_ptr(), Ordering::Release);
    }
    op
}

// Exactly one brew task can consume the PSRAM scratch, even if a workspace
// is replaced between publication and the first task turn.
#[unsafe(no_mangle)]
extern "C" fn coffee_boot_take_brew() -> *mut c_void {
    BREW_WORKSPACE.swap(null_mut(), Ordering::AcqRel)
}
