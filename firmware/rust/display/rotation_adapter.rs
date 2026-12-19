//! All entries are called with the existing data-plane lock held.
//! Return only detached copies. No driver call may overlap a loan.
use super::rotation::{Rotation, Token, View};
use core::{cell::UnsafeCell, mem::MaybeUninit};

struct State(UnsafeCell<Rotation>);
// SAFETY: all access is serialized by the same data-plane lock.
unsafe impl Sync for State {}
static STATE: State = State(UnsafeCell::new(Rotation::NEW));

unsafe fn locked<T>(f: impl FnOnce(&mut Rotation) -> T) -> T {
    f(unsafe { &mut *STATE.0.get() })
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_rotation_read_locked(out: &mut MaybeUninit<View>) {
    out.write(unsafe { locked(|state| state.snapshot()) });
}
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_rotation_init_locked(
    rotation: u8,
    started: bool,
    display: bool,
) -> bool {
    unsafe { locked(|state| state.initialize(rotation, started, display)) }
}
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_rotation_open_locked(rotation: u8, width: i32, height: i32) -> bool {
    unsafe { locked(|state| state.opened(rotation, width, height)) }
}
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_rotation_request_locked(rotation: u8, started: bool) -> bool {
    unsafe { locked(|state| state.request(rotation, started)) }
}
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_rotation_poll_locked() -> u8 {
    unsafe { locked(Rotation::poll) }
}
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_rotation_begin_locked(token: &Token, touch: bool) -> bool {
    unsafe { locked(|state| state.begin(*token, touch)) }
}
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_rotation_complete_locked(token: &Token, succeeded: bool) -> bool {
    unsafe { locked(|state| state.complete(*token, succeeded)) }
}
