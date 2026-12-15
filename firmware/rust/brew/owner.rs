//! Single consumer of the command slot and pump scratch. The platform owns
//! the RTOS clock, queue, and I/O. Service at most one command before a
//! mandatory control pass, including when a management operation failed.
use crate::Context;
use core::{ffi::c_char, ptr::NonNull};

callback!(take, Take, () -> Context);
callback!(begin, Begin, () -> u64);
callback!(check, Check, () -> bool);
callback!(action, Action, () -> ());
callback!(finish, Finish, (start: u64) -> ());
callback!(prepare, Prepare, (out: *mut Fence) -> ());
callback!(calculate, Calculate, (shot_id: *const c_char) -> bool);
callback!(observe, Observe, (out: *mut Fence) -> bool);

#[repr(C)]
pub struct TaskDriver {
    take: Take,
    begin: Begin,
    ready: Check,
    service: Action,
    cycle: Action,
    finish: Finish,
    wait: Check,
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_brew_task(driver: &TaskDriver) {
    let mut wake = 0u32;
    let Some(scratch) = NonNull::new(take(driver.take, (&raw mut wake).cast())) else {
        return;
    };
    loop {
        let start = begin(driver.begin, scratch.as_ptr());
        if check(driver.ready, scratch.as_ptr()) {
            action(driver.service, scratch.as_ptr());
        }
        action(driver.cycle, scratch.as_ptr());
        finish(driver.finish, scratch.as_ptr(), start);
        if !check(driver.wait, (&raw mut wake).cast()) {
            break;
        }
    }
}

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

#[repr(C)]
pub struct Transaction {
    enter: Action,
    leave: Action,
    prepare: Prepare,
    calculate: Calculate,
    observe: Observe,
    publish: Action,
}

struct Owner<'a> {
    context: Context,
    ops: &'a Transaction,
}
struct Locked<'a, 'b>(&'a mut Owner<'b>);
struct Prepared(Fence);
struct Calculated {
    original: Fence,
    changes_pump: bool,
}

impl Drop for Locked<'_, '_> {
    fn drop(&mut self) {
        action(self.0.ops.leave, self.0.context);
    }
}

impl<'ops> Owner<'ops> {
    fn lock(&mut self) -> Locked<'_, 'ops> {
        action(self.ops.enter, self.context);
        Locked(self)
    }

    fn calculate(&mut self, Prepared(original): Prepared) -> Calculated {
        let changes_pump = calculate(self.ops.calculate, self.context, original.shot_id.as_ptr());
        Calculated {
            original,
            changes_pump,
        }
    }
}

impl Locked<'_, '_> {
    fn prepare(&mut self) -> Prepared {
        let mut original = Fence::EMPTY;
        prepare(self.0.ops.prepare, self.0.context, &mut original);
        Prepared(original)
    }

    fn commit(&mut self, candidate: Calculated) -> bool {
        let mut live = Fence::EMPTY;
        let observed = observe(self.0.ops.observe, self.0.context, &mut live);
        if observed && candidate.original.current(&live) {
            action(self.0.ops.publish, self.0.context);
            true
        } else {
            // A read-only completion may still report status, but never
            // publish a stale candidate or promote the retained fit.
            !candidate.changes_pump
        }
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_brew_decide(context: Context, ops: &Transaction) -> bool {
    let mut owner = Owner { context, ops };
    let prepared = owner.lock().prepare();
    let candidate = owner.calculate(prepared);
    owner.lock().commit(candidate)
}
