//! Only the supervisor can lease the pair. The native reservation persists
//! between sessions. A failed task creation returns it to the UART driver.
#![forbid(unsafe_code)]
use core::sync::atomic::{AtomicU32, Ordering::*};

const PARKED: u32 = 2;
const ACTIVE: u32 = 3;

pub(super) struct Pair(AtomicU32);

impl Pair {
    #[cfg(not(target_arch = "xtensa"))]
    pub(super) const fn preclaimed() -> Self {
        Self(AtomicU32::new(PARKED))
    }

    pub(super) fn take(&self) -> bool {
        self.0
            .compare_exchange(PARKED, ACTIVE, Acquire, Relaxed)
            .is_ok()
    }

    pub(super) fn park(&self) {
        self.0.store(PARKED, Release);
    }
}

#[cfg(any(target_arch = "xtensa", feature = "workspace-host"))]
pub(super) mod boot {
    use super::super::startup_adapter as board;
    use super::*;
    use crate::transport::capture::history_adapter::coffee_history_restore;

    const FREE: u32 = 0;
    const STARTING: u32 = 1;
    pub(in crate::transport::lifecycle) static PAIR: Pair = Pair(AtomicU32::new(FREE));

    #[inline(always)]
    pub(in crate::transport::lifecycle) fn start(profile_ready: bool) {
        if !profile_ready
            || PAIR
                .0
                .compare_exchange(FREE, STARTING, Acquire, Relaxed)
                .is_err()
        {
            return;
        }
        if !launch() {
            PAIR.0.store(FREE, Release);
        }
    }

    #[inline(always)]
    fn launch() -> bool {
        if !board::core_storage() {
            return false;
        }
        // Try all four resources even after a failure. The data-only
        // workspace can still use the handles that were installed.
        let ready = board::events() & board::control_lock() & board::tx_lock(0) & board::tx_lock(1);
        if !ready {
            return false;
        }
        coffee_history_restore();
        if !board::claim() {
            return false;
        }
        // A higher-priority supervisor can take the pair before task
        // creation returns. Never reset a successful launch to PARKED.
        PAIR.park();
        if board::spawn() {
            return true;
        }
        board::release();
        false
    }
}
