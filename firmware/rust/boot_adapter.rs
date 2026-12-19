//! The binding serializes callers and supplies zeroed, aligned storage for
//! one Startup. Cold binding occurs under the same lock as publication.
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

#[cfg(any(target_arch = "xtensa", feature = "machine-host"))]
use crate::{
    brew::{observations::Observations, recipes::Recipes},
    pump::state::Owner,
    snapshots::{DataPlaneStatus, MachineSnapshot},
};

#[cfg(any(target_arch = "xtensa", feature = "machine-host"))]
pub(super) struct Binding<'a> {
    pub machine: &'a mut MachineSnapshot,
    pub status: &'a mut DataPlaneStatus,
    pub readings: &'a mut Observations,
    pub pump: &'a mut Owner,
    pub recipes: &'a mut Recipes,
    _locked: (),
}

// SAFETY: only coffee_boot_bind_locked constructs a Binding, and the
// caller holds the data-plane lock throughout. The shared owners below
// are disjoint from the five exclusive loans and retain no references.
#[cfg(any(target_arch = "xtensa", feature = "machine-host"))]
impl Binding<'_> {
    pub fn targets(&self) -> (f32, f32, bool) {
        unsafe { crate::job_adapter::targets_locked() }
    }

    pub fn bind_storage(&mut self) {
        unsafe { crate::storage::bind_locked() }
    }

    pub fn take_wake(&mut self) -> Option<u64> {
        unsafe { crate::identity_adapter::take_locked() }
    }

    pub fn bind_telemetry(&mut self, now: u64) {
        unsafe { crate::inbox_adapter::bind_locked(now) }
    }
}

#[cfg(any(target_arch = "xtensa", feature = "machine-host"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_boot_bind_locked(
    machine: &mut MachineSnapshot,
    status: &mut DataPlaneStatus,
    readings: &mut Observations,
    pump: &mut Owner,
    recipes: &mut Recipes,
    capacity: u32,
    now: u64,
) {
    Binding {
        machine,
        status,
        readings,
        pump,
        recipes,
        _locked: (),
    }
    .bind(capacity, now);
}
