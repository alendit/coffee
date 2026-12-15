//! The pump candidate cannot be committed until its observations and
//! every authority fence have been checked again under the same lock.
use super::{
    Scratch,
    snapshots::{PumpDecision, Snapshot},
};
use core::ffi::{c_char, c_void};

// One bounded snapshot, including the shot's terminated identity. Bytes
// following the terminator are unspecified in the native pump state.
#[repr(C)]
pub struct Fence {
    requested_us: u64,
    generation: u32,
    flow_revision: u32,
    model_revision: u32,
    desired_generation: u32,
    active_override: u8,
    shot_active: u8,
    request_valid: u8,
    shot_id: [c_char; 33],
}

impl Fence {
    const EMPTY: Self = Self {
        requested_us: 0,
        generation: 0,
        flow_revision: 0,
        model_revision: 0,
        desired_generation: 0,
        active_override: 0,
        shot_active: 0,
        request_valid: 0,
        shot_id: [0; 33],
    };

    fn current(&self, live: &Self) -> bool {
        if self.requested_us != live.requested_us
            || self.request_valid != live.request_valid
            || self.generation != live.generation
            || self.flow_revision != live.flow_revision
            || self.model_revision != live.model_revision
            || self.desired_generation != live.desired_generation
            || self.active_override != live.active_override
            || self.shot_active != live.shot_active
        {
            return false;
        }
        for (&a, &b) in self.shot_id.iter().zip(&live.shot_id) {
            if a != b {
                return false;
            }
            if a == 0 {
                return true;
            }
        }
        false
    }
}

// These calls are synchronous. Each one receives the same exclusive
// startup allocation. The driver cannot retain a snapshot or a fence.
unsafe extern "C" {
    fn coffee_brew_enter();
    fn coffee_brew_leave();
    fn coffee_brew_prepare_locked(owner: *mut c_void, input: &Snapshot, fence: &mut Fence);
    fn coffee_brew_calculate(owner: *mut c_void, input: &Snapshot, shot: &[c_char; 33]) -> bool;
    fn coffee_brew_observe_locked(owner: *mut c_void, input: &Snapshot, fence: &mut Fence) -> bool;
    fn coffee_brew_publish_locked(owner: *mut c_void, notify: &mut bool, completed: &mut bool);
    fn coffee_brew_finish_decision(
        owner: *mut c_void,
        input: &Snapshot,
        result: &mut PumpDecision,
        notify: bool,
        completed: bool,
    );
}

struct Locked<'a>(&'a mut Scratch);
struct Prepared(Fence);
struct Calculated {
    original: Fence,
    changes_pump: bool,
}

#[derive(Default)]
struct Commit {
    notify: bool,
    completed: bool,
}

impl Drop for Locked<'_> {
    fn drop(&mut self) {
        unsafe { coffee_brew_leave() };
    }
}

impl Scratch {
    fn lock(&mut self) -> Locked<'_> {
        unsafe { coffee_brew_enter() };
        Locked(self)
    }

    fn calculate(&mut self, input: &Snapshot, Prepared(original): Prepared) -> Calculated {
        let changes_pump =
            unsafe { coffee_brew_calculate(self.0.as_ptr(), input, &original.shot_id) };
        Calculated {
            original,
            changes_pump,
        }
    }
}

impl Locked<'_> {
    fn prepare(&mut self, input: &Snapshot) -> Prepared {
        let mut original = Fence::EMPTY;
        unsafe { coffee_brew_prepare_locked(self.0.0.as_ptr(), input, &mut original) };
        Prepared(original)
    }

    fn commit(&mut self, input: &Snapshot, candidate: Calculated) -> Option<Commit> {
        let mut live = Fence::EMPTY;
        let mut result = Commit::default();
        let owner = self.0.0.as_ptr();
        let observed = unsafe { coffee_brew_observe_locked(owner, input, &mut live) };
        if observed && candidate.original.current(&live) {
            unsafe { coffee_brew_publish_locked(owner, &mut result.notify, &mut result.completed) };
        } else if candidate.changes_pump {
            return None;
        }
        // A stale read-only completion may report status. It cannot
        // publish the candidate or promote the retained fit.
        Some(result)
    }
}

#[inline(never)]
pub(super) fn step(owner: &mut Scratch, input: &Snapshot, out: &mut PumpDecision) -> bool {
    let prepared = owner.lock().prepare(input);
    let candidate = owner.calculate(input, prepared);
    let Some(commit) = owner.lock().commit(input, candidate) else {
        return false;
    };
    // Notifications, UART and history calls all run outside the fence.
    unsafe {
        coffee_brew_finish_decision(
            owner.0.as_ptr(),
            input,
            out,
            commit.notify,
            commit.completed,
        )
    };
    true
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
    step(&mut Scratch(token), input, out)
}
