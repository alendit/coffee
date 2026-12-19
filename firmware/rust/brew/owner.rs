//! The brew task receives a single startup allocation. No controller
//! borrows can cross a turn or outlive that allocation.
use super::{
    Scratch,
    snapshots::{PumpDecision, Snapshot},
};
#[cfg(not(target_arch = "xtensa"))]
use core::ffi::c_void;

pub(super) fn step<'a>(owner: &'a mut Scratch, input: &Snapshot) -> Option<&'a PumpDecision> {
    // The device task and host witness both supply an aligned exclusive
    // workspace with all numeric fields initialized.
    unsafe { owner.workspace.as_mut() }.step(input)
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
    let mut scratch = Scratch {
        workspace: token.cast(),
    };
    let Some(status) = step(&mut scratch, input) else {
        return false;
    };
    *out = *status;
    true
}
