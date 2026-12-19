//! The supervisor is the sole writer. Workers receive snapshots. Partial
//! installs must be torn down and failed joins retain ownership for retry.
use super::Context;
#[cfg(not(target_arch = "xtensa"))]
use super::Notify;

pub(crate) const STOPPED: u32 = 0;
const STARTING: u32 = 1;
pub(crate) const RUNNING: u32 = 2;
const STOPPING: u32 = 3;
pub(crate) const FAULT: u32 = 4;

const OK: i32 = 0;
const BUSY: i32 = 1;
const INSTALL: i32 = 2;
const WORKER_CREATE: i32 = 3;
const WORKER_STOP: i32 = 4;
const TX_DRAIN: i32 = 5;
const DRIVER_DELETE: i32 = 6;
const INSTALL_PARTIAL: i32 = 1;

#[repr(C)]
#[derive(Copy, Clone, Default)]
pub struct Lifecycle {
    state: u32,
    installed: u8,
    workers: u8,
    reserved: bool,
    fault_latched: bool,
    drained: bool,
    wire_unknown: bool,
    abandoned: u32,
    error: i32,
}

const WORKER_MS: u32 = 2500;
const DRAIN_MS: u32 = 500;
const TX_IO: i32 = 7;
const INVALID_WRITE: i32 = 10;
include!(concat!(env!("OUT_DIR"), "/pair_commands.rs"));

#[cfg(not(target_arch = "xtensa"))]
mod host;
mod port;
mod startup;
#[cfg(any(target_arch = "xtensa", feature = "workspace-host"))]
mod startup_adapter;
mod supervisor;

trait Driver {
    fn command(&self, operation: u8, port: u32, timeout_ms: u32) -> i32;
}

impl Lifecycle {
    fn new() -> Self {
        Self {
            drained: true,
            ..Self::default()
        }
    }

    fn starting_view(&self) -> Self {
        let mut view = *self;
        if self.admissible() {
            view.state = STARTING;
        }
        view
    }

    fn stop(&mut self, driver: &impl Driver, worker_ms: u32, drain_ms: u32) -> i32 {
        if !self.held() {
            return OK;
        }
        self.state = STOPPING;
        self.cleanup(driver, worker_ms, drain_ms, OK)
    }

    fn held(&self) -> bool {
        self.reserved || self.installed != 0 || self.workers != 0
    }
    fn admissible(&self) -> bool {
        !self.held() && matches!(self.state, STOPPED | FAULT)
    }

    fn fault(&mut self, error: i32) -> i32 {
        self.fault_latched = true;
        self.state = FAULT;
        self.error = error;
        error
    }

    fn cleanup(&mut self, d: &impl Driver, worker_ms: u32, drain_ms: u32, original: i32) -> i32 {
        if self.workers != 0 {
            d.command(STOP_WORKERS, 0, 0);
            for port in 0..2 {
                let bit = 1 << port;
                if self.workers & bit == 0 {
                    continue;
                }
                if d.command(JOIN_WORKER, port, worker_ms) != OK {
                    return self.fault(WORKER_STOP);
                }
                self.workers &= !bit;
            }
        }
        for port in 0..2 {
            let bit = 1 << port;
            if self.installed & bit == 0 {
                continue;
            }
            if d.command(DRAIN_PORT, port, drain_ms) != OK {
                self.drained = false;
                self.wire_unknown = true;
                if self.error == OK {
                    self.error = TX_DRAIN;
                }
            }
            if d.command(DELETE_PORT, port, 0) != OK {
                return self.fault(DRIVER_DELETE);
            }
            self.installed &= !bit;
        }
        if self.reserved {
            d.command(RELEASE, 0, 0);
            self.reserved = false;
        }
        self.state = if self.fault_latched { FAULT } else { STOPPED };
        if original != OK {
            original
        } else if self.drained {
            OK
        } else {
            TX_DRAIN
        }
    }

    fn start(&mut self, d: &impl Driver) -> i32 {
        if !self.admissible() {
            return BUSY;
        }
        *self = Self {
            state: STARTING,
            drained: true,
            ..Self::default()
        };
        if d.command(RESERVE, 0, 0) != OK {
            self.state = STOPPED;
            self.error = BUSY;
            return BUSY;
        }
        self.reserved = true;
        for port in 0..2 {
            let result = d.command(INSTALL_PORT, port, 0);
            if matches!(result, OK | INSTALL_PARTIAL) {
                self.installed |= 1 << port;
            }
            if result != OK {
                self.error = INSTALL;
                return self.cleanup(d, WORKER_MS, DRAIN_MS, INSTALL);
            }
        }
        for port in 0..2 {
            if d.command(CREATE_WORKER, port, 0) != OK {
                self.error = WORKER_CREATE;
                return self.cleanup(d, WORKER_MS, DRAIN_MS, WORKER_CREATE);
            }
            self.workers |= 1 << port;
        }
        self.state = RUNNING;
        OK
    }
}
