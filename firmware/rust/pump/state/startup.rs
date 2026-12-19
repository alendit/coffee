//! The pump worker can run before its task handle is published. Preserve
//! the latest safe edge so publishing that handle cannot lose the wake.
#![forbid(unsafe_code)]
use super::{Owner, State, port};
use crate::{
    brew::input::coffee_brew_startup_prime_safe,
    recorder::constants::LIVE_IDLE,
    snapshots::{DriveStop, Link, Signals},
};

impl Owner {
    pub(super) fn initialize(&mut self, link: &mut Link) {
        // Client attachment can retry after queue creation failed or while
        // a running shot is active. Only the first call sets up the drive.
        if self.initialized != 0 {
            return;
        }
        self.drive.initialize();
        self.stop = DriveStop::EMPTY;
        self.generation = 1;
        self.revision = u32::MAX;
        self.prior.configure(&self.drive.flow_settings);
        *link = Link::EMPTY;
        link.selected_interface_mode = port::UART;
        self.initialized = 1;
    }

    pub(super) fn worker_created(&mut self, created: bool) -> bool {
        if !created {
            self.drive.worker(false, b"task_create");
            return false;
        }
        self.drive.shot_active != 0 || self.drive.reset_once != 0 || self.telemetry_ready != 0
    }

    pub(super) fn observe_idle(&mut self, input: &Signals, phase: u8, now: u64) -> bool {
        let ready = self.drive.prime(phase, false).safe(input, now);
        let edge = ready && self.telemetry_ready == 0;
        self.telemetry_ready = u8::from(ready);
        edge
    }
}

pub(super) struct Prime {
    shot: bool,
    idle: bool,
    manual: bool,
    reset: bool,
}

impl State {
    pub(super) fn prime(&self, phase: u8, startup: bool) -> Prime {
        Prime {
            shot: phase != LIVE_IDLE || self.shot_active != 0,
            idle: self.idle_request_valid != 0
                || self.idle_apply_pending != 0
                || (startup
                    && (self.interface_request_pending != 0 || self.interface_request_active != 0)),
            manual: self.active_override != 0,
            reset: self.reset_once != 0,
        }
    }

    pub(super) fn worker(&mut self, available: bool, error: &[u8]) {
        self.worker_available = u8::from(available);
        self.waiting();
        port::copy(&mut self.error, error);
    }
}

impl Prime {
    pub(super) fn safe(&self, input: &Signals, now: u64) -> bool {
        coffee_brew_startup_prime_safe(
            Some(input),
            now,
            self.shot,
            self.idle,
            self.manual,
            self.reset,
        )
    }
}

#[cfg(any(target_arch = "xtensa", feature = "record-host", feature = "pump-host"))]
impl super::Access {
    // Snapshot everything under the same lock as publication. Read the
    // clock after release so a delayed check cannot accept stale inputs.
    #[inline(never)]
    pub(in crate::pump) fn prime_safe(startup: bool, clock: impl FnOnce() -> u64) -> bool {
        let (gate, sample) = {
            let mut guard = Self::enter();
            let (pump, _, live, observations) = guard.parts();
            (
                pump.drive.prime(live.phase, startup),
                observations.signals(),
            )
        };
        gate.safe(&sample, clock())
    }

    pub(in crate::pump) fn receipt(op: u8, turn: &mut crate::snapshots::PumpTurn) -> i32 {
        let mut guard = Self::enter();
        let (pump, _, live, _) = guard.parts();
        super::receipts::coffee_pump_receipt(&mut pump.drive, op, turn, live.phase == LIVE_IDLE)
    }
}
