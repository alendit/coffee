//! The supervisor is the sole writer. Workers receive snapshots. Partial
//! installs must be torn down and failed joins retain ownership for retry.
use super::{Check, Context, Notify, check, notify};
use core::ffi::c_void;
#[cfg(not(target_arch = "xtensa"))]
use core::mem::MaybeUninit;

const STOPPED: u32 = 0;
const STARTING: u32 = 1;
const RUNNING: u32 = 2;
const STOPPING: u32 = 3;
const FAULT: u32 = 4;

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

type Config = *const c_void;
callback!(reserve, Reserve, () -> i32);
callback!(install, Install, (port: u32, config: Config) -> i32);
callback!(port_op, PortOp, (port: u32) -> i32);
callback!(timed, Timed, (port: u32, timeout: u32) -> i32);
callback!(publish, Publish, (view: *const Lifecycle) -> ());

#[repr(C)]
pub struct Operations {
    reserve: Option<Reserve>,
    install: Option<Install>,
    create: Option<PortOp>,
    stop: Option<Notify>,
    join: Option<Timed>,
    drain: Option<Timed>,
    delete: Option<PortOp>,
    release: Option<Notify>,
}

struct Driver {
    ctx: Context,
    reserve: Reserve,
    install: Install,
    create: PortOp,
    stop: Notify,
    join: Timed,
    drain: Timed,
    delete: PortOp,
    release: Notify,
}

impl Operations {
    fn driver(&self, ctx: Context) -> Option<Driver> {
        Some(Driver {
            ctx,
            reserve: self.reserve?,
            install: self.install?,
            create: self.create?,
            stop: self.stop?,
            join: self.join?,
            drain: self.drain?,
            delete: self.delete?,
            release: self.release?,
        })
    }
}

impl Lifecycle {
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

    fn cleanup(&mut self, d: &Driver, worker_ms: u32, drain_ms: u32, original: i32) -> i32 {
        if self.workers != 0 {
            notify(d.stop, d.ctx);
            for port in 0..2 {
                let bit = 1 << port;
                if self.workers & bit == 0 {
                    continue;
                }
                if timed(d.join, d.ctx, port, worker_ms) != OK {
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
            if timed(d.drain, d.ctx, port, drain_ms) != OK {
                self.drained = false;
                self.wire_unknown = true;
                if self.error == OK {
                    self.error = TX_DRAIN;
                }
            }
            if port_op(d.delete, d.ctx, port) != OK {
                return self.fault(DRIVER_DELETE);
            }
            self.installed &= !bit;
        }
        if self.reserved {
            notify(d.release, d.ctx);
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

    fn start(&mut self, d: &Driver, configs: &[Config; 2]) -> i32 {
        if !self.admissible() {
            return BUSY;
        }
        *self = Self {
            state: STARTING,
            drained: true,
            ..Self::default()
        };
        if reserve(d.reserve, d.ctx) != OK {
            self.state = STOPPED;
            self.error = BUSY;
            return BUSY;
        }
        self.reserved = true;
        for (port, &cfg) in configs.iter().enumerate() {
            let result = install(d.install, d.ctx, port as u32, cfg);
            if matches!(result, OK | INSTALL_PARTIAL) {
                self.installed |= 1 << port;
            }
            if result != OK {
                self.error = INSTALL;
                return self.cleanup(d, 2500, 500, INSTALL);
            }
        }
        for port in 0..2 {
            if port_op(d.create, d.ctx, port) != OK {
                self.error = WORKER_CREATE;
                return self.cleanup(d, 2500, 500, WORKER_CREATE);
            }
            self.workers |= 1 << port;
        }
        self.state = RUNNING;
        OK
    }
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub extern "C" fn coffee_lifecycle_init(state: Option<&mut MaybeUninit<Lifecycle>>) {
    if let Some(state) = state {
        state.write(Lifecycle {
            drained: true,
            ..Lifecycle::default()
        });
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_lifecycle_fault(state: Option<&mut Lifecycle>, error: i32) {
    if let Some(s) = state {
        s.fault(error);
    }
}

#[inline(never)]
#[cfg_attr(not(target_arch = "xtensa"), unsafe(no_mangle))]
pub extern "C" fn coffee_lifecycle_start(
    state: Option<&mut Lifecycle>,
    ops: Option<&Operations>,
    ctx: Context,
    configs: Option<&[Config; 2]>,
) -> i32 {
    match (state, ops.and_then(|o| o.driver(ctx)), configs) {
        (Some(state), Some(driver), Some(configs)) => state.start(&driver, configs),
        _ => BUSY,
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_lifecycle_start_with_snapshot(
    state: Option<&mut Lifecycle>,
    ops: Option<&Operations>,
    ctx: Context,
    configs: Option<&[Config; 2]>,
    send: Option<Publish>,
    receiver: Context,
) -> i32 {
    let Some(state) = state else {
        return BUSY;
    };
    if let Some(send) = send {
        let mut view = *state;
        if state.admissible() {
            view.state = STARTING;
        }
        publish(send, receiver, &view);
    }
    let result = coffee_lifecycle_start(Some(state), ops, ctx, configs);
    if let Some(send) = send {
        publish(send, receiver, state);
    }
    result
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_lifecycle_stop(
    state: Option<&mut Lifecycle>,
    ops: Option<&Operations>,
    ctx: Context,
    worker_ms: u32,
    drain_ms: u32,
) -> i32 {
    let (Some(s), Some(d)) = (state, ops.and_then(|o| o.driver(ctx))) else {
        return BUSY;
    };
    if !s.held() {
        return OK;
    }
    s.state = STOPPING;
    s.cleanup(&d, worker_ms, drain_ms, OK)
}

#[repr(C)]
pub struct Reservation {
    state: u32,
}
const FREE: u32 = 0;
const CLAIMED: u32 = 1;
const TRANSFERRED: u32 = 2;

#[unsafe(no_mangle)]
pub extern "C" fn coffee_reservation_preclaim(
    slot: Option<&mut Reservation>,
    claim: Option<Check>,
    ctx: Context,
) -> i32 {
    let (Some(slot), Some(claim)) = (slot, claim) else {
        return BUSY;
    };
    if slot.state != FREE || !check(claim, ctx) {
        return BUSY;
    }
    slot.state = CLAIMED;
    OK
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_reservation_transfer_to_lifecycle(slot: Option<&mut Reservation>) -> bool {
    let Some(slot) = slot else {
        return false;
    };
    if slot.state != CLAIMED {
        return false;
    }
    slot.state = TRANSFERRED;
    true
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_reservation_release(
    slot: Option<&mut Reservation>,
    release: Option<Notify>,
    ctx: Context,
) {
    if let Some(slot) = slot.filter(|s| s.state != FREE) {
        slot.state = FREE;
        if let Some(release) = release {
            notify(release, ctx);
        }
    }
}
