//! One display task publishes panel state. Touch coalesces button presses
//! until the display consumes them, independently of workspace restarts.
#![forbid(unsafe_code)]
use core::sync::atomic::{AtomicU32, Ordering};

const STARTING: u32 = 0;
const AWAKE: u32 = 1;
const ASLEEP: u32 = 2;

static PANEL: AtomicU32 = AtomicU32::new(STARTING);
static BUTTON: AtomicU32 = AtomicU32::new(0);

pub(crate) fn ready() -> bool {
    PANEL.load(Ordering::Acquire) != STARTING
}

pub(super) fn awake() -> bool {
    PANEL.load(Ordering::Acquire) == AWAKE
}

pub(super) fn sleeping() -> bool {
    PANEL.load(Ordering::Acquire) == ASLEEP
}

pub(super) fn presented(awake: bool) {
    PANEL.store(if awake { AWAKE } else { ASLEEP }, Ordering::Release);
}

pub(super) fn press() {
    BUTTON.store(1, Ordering::Release);
}

pub(super) fn take_button() -> bool {
    BUTTON.swap(0, Ordering::AcqRel) != 0
}
