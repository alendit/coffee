//! Synchronous data-plane guard. The port provides disjoint storage
//! under s_lock. No borrow survives the guard or crosses a wait.
use super::{Id, owner};
use crate::{
    brew::recipes::Recipes,
    snapshots::{Recipe, Snapshot, TraceEntry},
};
use core::{mem::MaybeUninit, ptr::NonNull};

#[repr(C)]
pub(super) struct Access {
    owner: NonNull<owner::Owner>,
    recipes: NonNull<Recipes>,
    live_id: NonNull<Id>,
    runtime: NonNull<[u8; 65]>,
}

unsafe extern "C" {
    fn coffee_brew_enter(out: &mut MaybeUninit<Access>);
    fn coffee_brew_leave();
    pub(super) safe fn coffee_uart_control_auto_stop_cancel(owner: u32) -> bool;
    pub(super) safe fn coffee_data_plane_pump_strength_startup_notify();
    pub(super) safe fn coffee_brew_observe_locked(input: &Snapshot, closing: bool) -> bool;
    pub(super) safe fn coffee_brew_publish_locked(
        cancel_owner: u32,
        preempt: bool,
        completed: bool,
    );
    pub(super) safe fn coffee_data_plane_control_owner_wake();
    pub(super) safe fn coffee_brew_trace(at: u64, shot: &Id, entry: &TraceEntry);
    pub(super) safe fn coffee_uart_preinfusion_update(
        shot: &Id,
        generation: u32,
        active: bool,
        enabled: bool,
    ) -> bool;
}

impl Access {
    pub(super) fn enter() -> Self {
        let mut slot = MaybeUninit::uninit();
        unsafe {
            coffee_brew_enter(&mut slot);
            slot.assume_init()
        }
    }

    pub(super) fn parts(&mut self) -> (&mut owner::Owner, &mut Recipes, &Id) {
        unsafe {
            (
                self.owner.as_mut(),
                self.recipes.as_mut(),
                self.live_id.as_ref(),
            )
        }
    }

    pub(super) fn identity(&self) -> (&[u8; 65], Option<&Recipe>) {
        unsafe { (self.runtime.as_ref(), self.recipes.as_ref().active_recipe()) }
    }

    pub(super) fn busy(&self) -> bool {
        unsafe { self.owner.as_ref().drive.shot_active != 0 }
    }
}

impl Drop for Access {
    fn drop(&mut self) {
        unsafe { coffee_brew_leave() };
    }
}
