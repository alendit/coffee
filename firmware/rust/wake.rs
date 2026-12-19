//! A binary semaphore can merge multiple events. Keep all their reasons
//! until a waiter takes a snapshot, including a wait that just timed out.
#![forbid(unsafe_code)]
use crate::{
    recorder::constants::{LIVE_MACHINE, LIVE_TAIL},
    wake_adapter as io,
};
use core::sync::atomic::{
    AtomicU32,
    Ordering::{Acquire, Release},
};

#[cfg(any(target_arch = "xtensa", feature = "pump-host"))]
const LEARNING: u32 = 1;
const CONTROL: u32 = 2;
const UI: u32 = 4;
static PENDING: AtomicU32 = AtomicU32::new(0);

#[cfg(any(target_arch = "xtensa", feature = "pump-host"))]
pub(crate) fn learned() {
    // The fit has been published under the data-plane lock. The pump
    // issues the control notification after releasing that lock.
    PENDING.fetch_or(LEARNING, Release);
}

fn signal(reason: u32) {
    if io::coffee_wake_ready() {
        PENDING.fetch_or(reason, Release);
        io::coffee_wake_give();
    }
}

pub(crate) fn control() {
    signal(CONTROL)
}

pub(crate) fn ui() {
    signal(UI)
}

pub(crate) fn scale() {
    if matches!(io::coffee_wake_phase(), LIVE_MACHINE | LIVE_TAIL) {
        control()
    }
}

pub(crate) fn wait(timeout_ms: i32) -> u32 {
    if !io::coffee_wake_ready() {
        return 0;
    }
    io::coffee_wake_take(timeout_ms);
    // A publisher racing the exchange is either in this result or
    // leaves its reason latched for the next wait. The semaphore can
    // have an extra token when this wait wins the race with a give.
    PENDING.swap(0, Acquire)
}
