//! The independent host C witnesses use the upstream driver interface.
use super::*;
use core::{ffi::c_void, mem::MaybeUninit};

type Config = *const c_void;
type Reserve = extern "C" fn(Context) -> i32;
type Install = extern "C" fn(Context, u32, Config) -> i32;
type PortOp = extern "C" fn(Context, u32) -> i32;
type Timed = extern "C" fn(Context, u32, u32) -> i32;
type Publish = extern "C" fn(Context, *const Lifecycle);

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

struct Host {
    configs: [Config; 2],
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
    fn driver(&self, ctx: Context, configs: [Config; 2]) -> Option<Host> {
        Some(Host {
            configs,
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

impl Driver for Host {
    fn command(&self, op: u8, port: u32, timeout: u32) -> i32 {
        match op {
            RESERVE => (self.reserve)(self.ctx),
            INSTALL_PORT => (self.install)(self.ctx, port, self.configs[port as usize]),
            CREATE_WORKER => (self.create)(self.ctx, port),
            STOP_WORKERS => {
                (self.stop)(self.ctx);
                OK
            }
            JOIN_WORKER => (self.join)(self.ctx, port, timeout),
            DRAIN_PORT => (self.drain)(self.ctx, port, timeout),
            DELETE_PORT => (self.delete)(self.ctx, port),
            RELEASE => {
                (self.release)(self.ctx);
                OK
            }
            _ => BUSY,
        }
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_lifecycle_init(state: Option<&mut MaybeUninit<Lifecycle>>) {
    if let Some(state) = state {
        state.write(Lifecycle::new());
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_lifecycle_fault(state: Option<&mut Lifecycle>, error: i32) {
    if let Some(s) = state {
        s.fault(error);
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_lifecycle_start(
    state: Option<&mut Lifecycle>,
    ops: Option<&Operations>,
    ctx: Context,
    configs: Option<&[Config; 2]>,
) -> i32 {
    match (state, ops.and_then(|o| o.driver(ctx, *configs?))) {
        (Some(state), Some(driver)) => state.start(&driver),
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
        send(receiver, &state.starting_view());
    }
    let result = coffee_lifecycle_start(Some(state), ops, ctx, configs);
    if let Some(send) = send {
        send(receiver, state);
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
    let (Some(s), Some(d)) = (
        state,
        ops.and_then(|o| o.driver(ctx, [core::ptr::null(); 2])),
    ) else {
        return BUSY;
    };
    s.stop(&d, worker_ms, drain_ms)
}
