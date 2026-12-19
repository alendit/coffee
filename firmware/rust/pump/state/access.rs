//! Synchronous data-plane guard. The port provides disjoint storage
//! under s_lock. No borrow survives the guard or crosses a wait.
#[cfg(any(
    target_arch = "xtensa",
    feature = "pump-host",
    feature = "lifecycle-host"
))]
use super::Id;
use super::owner;
#[cfg(any(target_arch = "xtensa", feature = "pump-host"))]
use crate::snapshots::{Recipe, TraceEntry};
use crate::{
    brew::{observations::Observations, recipes::Recipes},
    snapshots::Live,
};
use core::{mem::MaybeUninit, ptr::NonNull};

#[repr(C)]
pub(crate) struct Access {
    owner: NonNull<owner::Owner>,
    recipes: NonNull<Recipes>,
    live: NonNull<Live>,
    observations: NonNull<Observations>,
    high_water: NonNull<u32>,
    dropped: NonNull<u32>,
}

unsafe extern "C" {
    fn coffee_brew_enter(out: &mut MaybeUninit<Access>);
    fn coffee_brew_leave();
}

#[cfg(any(target_arch = "xtensa", feature = "pump-host"))]
unsafe extern "C" {
    pub(super) safe fn coffee_uart_control_auto_stop_cancel(owner: u32) -> bool;
    pub(super) safe fn coffee_data_plane_pump_strength_startup_notify();
    pub(super) safe fn coffee_brew_learning_ready_locked();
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
    #[cfg(any(target_arch = "xtensa", feature = "event-host"))]
    pub(crate) fn drive(&self) -> &super::State {
        unsafe { &self.owner.as_ref().drive }
    }

    pub(crate) fn enter() -> Self {
        let mut slot = MaybeUninit::uninit();
        unsafe {
            coffee_brew_enter(&mut slot);
            slot.assume_init()
        }
    }

    #[cfg(any(target_arch = "xtensa", feature = "record-host"))]
    pub(crate) fn record_parts(&mut self) -> (&mut Recipes, &mut crate::snapshots::DriveStop) {
        // The stop fence and recipe owner are disjoint, under the same lock.
        unsafe { (self.recipes.as_mut(), &mut self.owner.as_mut().stop) }
    }

    #[cfg(any(target_arch = "xtensa", feature = "record-host"))]
    pub(crate) fn recipes(&mut self) -> &mut Recipes {
        unsafe { self.recipes.as_mut() }
    }

    #[cfg(any(
        target_arch = "xtensa",
        feature = "lifecycle-host",
        feature = "delivery-host"
    ))]
    pub(crate) fn delivery_counts(&mut self) -> (&mut u32, &mut u32) {
        // Both counters are disjoint and protected by the same data-plane lock.
        unsafe { (self.high_water.as_mut(), self.dropped.as_mut()) }
    }

    #[cfg(any(target_arch = "xtensa", feature = "lifecycle-host"))]
    pub(crate) fn shot_id(&self) -> Id {
        unsafe { self.owner.as_ref().drive.shot_id }
    }

    #[cfg(any(target_arch = "xtensa", feature = "pump-host"))]
    pub(super) fn parts(&mut self) -> (&mut owner::Owner, &mut Recipes, &Live, &Observations) {
        unsafe {
            (
                self.owner.as_mut(),
                self.recipes.as_mut(),
                self.live.as_ref(),
                self.observations.as_ref(),
            )
        }
    }

    #[cfg(any(target_arch = "xtensa", feature = "pump-host"))]
    pub(super) fn identity(&self) -> (&[u8; 65], Option<&Recipe>) {
        unsafe {
            (
                crate::identity_adapter::for_brew(self).runtime(),
                self.recipes.as_ref().active_recipe(),
            )
        }
    }

    #[cfg(any(target_arch = "xtensa", feature = "pump-host"))]
    pub(super) fn busy(&self) -> bool {
        unsafe { self.owner.as_ref().drive.shot_active != 0 }
    }
}

impl Drop for Access {
    fn drop(&mut self) {
        unsafe { coffee_brew_leave() };
    }
}
