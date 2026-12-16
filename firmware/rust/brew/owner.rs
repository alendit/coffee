//! The brew task receives a single startup allocation. No controller
//! borrows can cross a turn or outlive that allocation.
use super::{
    Scratch,
    snapshots::{PumpDecision, Snapshot},
};
#[cfg(not(target_arch = "xtensa"))]
use core::ffi::c_void;

pub(super) fn step(owner: &mut Scratch, input: &Snapshot, out: &mut PumpDecision) -> bool {
    // The device task and host witness both supply an aligned exclusive
    // workspace with all numeric fields initialized.
    unsafe { owner.0.as_mut() }.step(input, out)
}

// The host integration harness drives individual decisions between turns.
#[cfg(all(feature = "pump-host", not(target_arch = "xtensa")))]
#[unsafe(no_mangle)]
pub unsafe extern "C" fn coffee_data_plane_brew_pump_decision_step(
    scratch: *mut c_void,
    input: Option<&Snapshot>,
    out: Option<&mut PumpDecision>,
) -> bool {
    let (Some(token), Some(input), Some(out)) = (core::ptr::NonNull::new(scratch), input, out)
    else {
        return false;
    };
    step(&mut Scratch(token.cast()), input, out)
}
