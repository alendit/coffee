//! Boot health is independent of the interpreter. The immutable origin is
//! published before the first task is created. Only the trial latch can
//! change after that point, while candidate diagnostics are being installed.
#![forbid(unsafe_code)]
use core::sync::atomic::{
    AtomicBool, AtomicU32,
    Ordering::{Acquire, Release},
};
include!(concat!(env!("OUT_DIR"), "/watch.rs"));
const VERIFY_MS: u32 = 150_000;
pub(super) struct Watch {
    low: AtomicU32,
    high: AtomicU32,
    pending: AtomicBool,
    trial: AtomicBool,
}

impl Watch {
    pub(super) const fn new() -> Self {
        Self {
            low: AtomicU32::new(0),
            high: AtomicU32::new(0),
            pending: AtomicBool::new(false),
            trial: AtomicBool::new(false),
        }
    }
    pub(super) fn start(&self, service: impl Fn(u8, u32, u32) -> u64) {
        let start = service(CLOCK, 0, 0);
        self.low.store(start as u32, Release);
        self.high.store((start >> 32) as u32, Release);
        self.trial.store(false, Release);
        let pending = service(PENDING, 0, 0) != 0;
        self.pending.store(pending, Release);
        if pending && service(CREATE, 0, 0) == 0 {
            service(REFUSE, 0, 0);
        }
    }

    pub(super) fn active(&self) -> bool {
        self.pending.load(Acquire) || self.trial.load(Acquire)
    }
    pub(super) fn trial(&self, recorded: bool, hold: bool, service: impl Fn(u8, u32, u32) -> u64) {
        self.trial.store(recorded, Release);
        if hold {
            super::watch_adapter::announce();
            loop {
                service(WAIT, 1000, 0);
            }
        }
    }
    pub(super) fn elapsed(&self, now: u64) -> u64 {
        let start = ((self.high.load(Acquire) as u64) << 32) | self.low.load(Acquire) as u64;
        if start == 0 {
            0
        } else {
            now.saturating_sub(start)
        }
    }

    pub(super) fn run(&self, service: impl Fn(u8, u32, u32) -> u64) {
        let started = service(CLOCK, 0, 0);
        loop {
            if service(PENDING, 0, 0) == 0 {
                service(DELETE, 0, 0);
                return;
            }
            let now = service(CLOCK, 0, 0);
            if now.saturating_sub(started) >= VERIFY_MS as u64 * 1000 {
                let elapsed = (self.elapsed(now) / 1000).min(u32::MAX as u64) as u32;
                // Even if RTC retention is unavailable, the bootloader
                // must still get a chance to roll back the candidate.
                service(RECORD, elapsed, VERIFY_MS);
                service(RESTART, 0, 0);
                return;
            }
            service(WAIT, 250, 0);
        }
    }
}
