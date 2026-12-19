//! The BLE manager owns this state. NimBLE operations enqueue results
//! for later processing and must not re-enter the manager synchronously.
#[cfg(not(target_arch = "xtensa"))]
use super::MaybeUninit;
use crate::Context;

callback!(request, Request, (conn:u16,generation:u32)->i32);
callback!(characteristics, Characteristics, (conn:u16,generation:u32,start:u16,end:u16)->i32);
callback!(descriptors, Descriptors, (conn:u16,generation:u32,start:u16,end:u16,id:u32)->i32);
callback!(subscribe, Subscribe, (conn:u16,generation:u32,handle:u16,id:u32)->i32);

#[repr(C)]
pub struct Ops {
    ctx: Context,
    exchange: Option<Request>,
    discover: Option<Request>,
    chars: Option<Characteristics>,
    descriptors: Option<Descriptors>,
    write: Option<Subscribe>,
    invalid_state: i32,
    #[cfg(not(target_arch = "xtensa"))]
    clock_us: Option<extern "C" fn() -> u64>,
}

#[cfg_attr(not(target_arch = "xtensa"), repr(C))]
#[derive(Clone, Copy)]
pub struct Evidence {
    valid: bool,
    conn: u16,
    cid: u16,
    mtu: u16,
    generation: u32,
    observed: u64,
}

#[cfg_attr(not(target_arch = "xtensa"), repr(C))]
#[derive(Default)]
struct Handles {
    service_start: u16,
    service_end: u16,
    notify_def: u16,
    notify: u16,
    notify_end: u16,
    command_def: u16,
    command: u16,
    command_end: u16,
    command_cccd: u16,
    command_notify: bool,
    probe_phase: u32,
    probe_id: u32,
}

#[cfg_attr(not(target_arch = "xtensa"), repr(C))]
#[derive(Default)]
pub struct Gatt {
    phase: u32,
    setup: u32,
    conn: u16,
    generation: u32,
    deadline: u64,
    mtu: u16,
    error: i32,
    handles: Handles,
    cccd: u16,
    service_uuid: u16,
    notify_uuid: u16,
    command_uuid: u16,
    cccd_uuid: u16,
}

const SERVICE: u32 = 1;
const CHARACTERISTICS: u32 = 2;
const DESCRIPTORS: u32 = 3;
const SUBSCRIBING: u32 = 4;
const READY: u32 = 5;
const FAILED: u32 = 6;

const MTU_PENDING: u32 = 1;
const PEER_PENDING: u32 = 2;
const STARTED: u32 = 4;
const SETUP_FAILED: u32 = 5;

pub(super) const STALE: u32 = 0;
const DISCOVERING: u32 = 1;
pub(super) const ERROR: u32 = 2;

#[cfg(any(target_arch = "xtensa", feature = "scale-host"))]
use crate::snapshots::{RadioConfig, RadioHandles};

#[cfg(any(target_arch = "xtensa", feature = "scale-host"))]
impl Ops {
    // Commit each phase before handing the request to NimBLE. No lock
    // spans a clock read or a driver call, even on immediate failure.
    fn enter(&self, stage: u32) -> bool {
        use super::lifecycle::{SUBSCRIBE, SUBSCRIBING};
        #[cfg(target_arch = "xtensa")]
        let now = super::manager_adapter::clock_us();
        #[cfg(not(target_arch = "xtensa"))]
        let now = match self.clock_us {
            Some(clock) => clock(),
            None => return true,
        };
        super::lifecycle_adapter::manager(|owner| {
            if stage == SUBSCRIBE {
                owner.transition(SUBSCRIBING, stage, now)
            } else {
                owner.discovery(stage, now);
                true
            }
        })
    }
}

impl Evidence {
    pub(super) const EMPTY: Self = Self {
        valid: false,
        conn: 0,
        cid: 0,
        mtu: 0,
        generation: 0,
        observed: 0,
    };

    pub(super) fn peer(&self, handle: u16, generation: u32, att: u16) -> (u16, u64) {
        if coffee_scale_gatt_mtu_evidence_matches(Some(self), handle, generation, att, 23) {
            (self.mtu, self.observed)
        } else {
            (0, 0)
        }
    }

    pub(super) fn record(
        &mut self,
        conn: u16,
        generation: u32,
        cid: u16,
        mtu: u16,
        observed: u64,
    ) -> bool {
        if generation == 0 {
            return false;
        }
        if self.valid {
            return self.conn == conn
                && self.generation == generation
                && self.cid == cid
                && self.mtu == mtu;
        }
        *self = Self::att(conn, generation, cid, mtu, observed);
        true
    }

    pub(super) fn att(conn: u16, generation: u32, cid: u16, mtu: u16, observed: u64) -> Self {
        Self {
            valid: true,
            conn,
            generation,
            cid,
            mtu,
            observed,
        }
    }
}

#[cfg(any(target_arch = "xtensa", feature = "scale-host"))]
impl Gatt {
    pub(super) fn new(config: &RadioConfig) -> Self {
        Self {
            service_uuid: config.service,
            notify_uuid: config.notify,
            command_uuid: config.command,
            cccd_uuid: config.cccd,
            ..Self::default()
        }
    }

    pub(super) fn publish(&self, out: &mut RadioHandles) {
        let h = &self.handles;
        *out = RadioHandles {
            service_start: h.service_start,
            service_end: h.service_end,
            notify: h.notify,
            notify_definition: h.notify_def,
            notify_end: h.notify_end,
            command: h.command,
            cccd: self.cccd,
            command_cccd: h.command_cccd,
            mtu: self.mtu,
        };
    }

    pub(super) fn error(&self) -> i32 {
        self.error
    }

    pub(super) fn deadline(&self) -> u64 {
        if matches!(self.setup, MTU_PENDING | PEER_PENDING) && self.deadline != 0 {
            self.deadline
        } else {
            u64::MAX
        }
    }
}

#[cfg_attr(not(target_arch = "xtensa"), unsafe(no_mangle))]
pub extern "C" fn coffee_scale_notification_route(
    ready: bool,
    connection: u16,
    notify: u16,
    incoming: u16,
    attribute: u16,
    has_mbuf: bool,
) -> u32 {
    if !ready {
        1
    } else if connection != incoming {
        2
    } else if notify != attribute {
        3
    } else if !has_mbuf {
        4
    } else {
        0
    }
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub extern "C" fn coffee_scale_gatt_init(
    out: Option<&mut MaybeUninit<Gatt>>,
    service: u16,
    notify: u16,
    command: u16,
    cccd: u16,
) {
    let Some(out) = out else { return };
    out.write(Gatt {
        service_uuid: service,
        notify_uuid: notify,
        command_uuid: command,
        cccd_uuid: cccd,
        ..Gatt::default()
    });
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub extern "C" fn coffee_scale_gatt_mtu_evidence_reset(out: Option<&mut MaybeUninit<Evidence>>) {
    if let Some(out) = out {
        out.write(Evidence::EMPTY);
    }
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub extern "C" fn coffee_scale_gatt_mtu_evidence_record(
    e: Option<&mut Evidence>,
    conn: u16,
    generation: u32,
    current: u32,
    cid: u16,
    att: u16,
    status: i32,
    mtu: u16,
    minimum: u16,
    observed: u64,
) -> bool {
    if generation != current || status != 0 || mtu < minimum || cid != att {
        return false;
    }
    e.is_some_and(|e| e.record(conn, generation, cid, mtu, observed))
}

#[cfg_attr(not(target_arch = "xtensa"), unsafe(no_mangle))]
pub extern "C" fn coffee_scale_gatt_mtu_evidence_matches(
    e: Option<&Evidence>,
    conn: u16,
    generation: u32,
    att: u16,
    minimum: u16,
) -> bool {
    e.is_some_and(|e| {
        e.valid
            && generation != 0
            && e.conn == conn
            && e.generation == generation
            && e.cid == att
            && e.mtu >= minimum
    })
}

impl Gatt {
    fn fail(&mut self, code: i32) -> i32 {
        self.phase = FAILED;
        if code == 0 { -1 } else { code }
    }
    fn submitted(&mut self, code: i32) -> i32 {
        if code == 0 { 0 } else { self.fail(code) }
    }
    fn setup_failed(&mut self, code: i32) -> u32 {
        self.error = self.fail(code);
        self.setup = SETUP_FAILED;
        self.deadline = 0;
        ERROR
    }
    fn prepare(&mut self, conn: u16, generation: u32, now: u64, timeout: u64) -> bool {
        if generation == 0 || timeout == 0 || self.setup != 0 {
            return false;
        }
        self.conn = conn;
        self.generation = generation;
        self.setup = MTU_PENDING;
        self.deadline = now.saturating_add(timeout);
        self.mtu = 0;
        self.error = 0;
        true
    }

    #[allow(clippy::too_many_arguments)]
    fn apply_mtu(
        &mut self,
        expected: u32,
        conn: u16,
        generation: u32,
        at: u64,
        status: i32,
        mtu: u16,
        minimum: u16,
        invalid: i32,
        timeout: i32,
        ops: Option<&Ops>,
    ) -> u32 {
        if self.setup != expected || self.conn != conn || self.generation != generation {
            return STALE;
        }
        if at >= self.deadline {
            return self.setup_failed(timeout);
        }
        if status != 0 {
            return self.setup_failed(status);
        }
        if mtu < minimum {
            return self.setup_failed(invalid);
        }
        self.mtu = mtu;
        self.error = 0;
        self.deadline = 0;
        let Some(driver) = ops else {
            return self.setup_failed(-1);
        };
        let Some(discover) = driver.discover else {
            return self.setup_failed(-1);
        };
        self.setup = STARTED;
        self.phase = SERVICE;
        self.handles = Handles::default();
        self.cccd = 0;
        #[cfg(any(target_arch = "xtensa", feature = "scale-host"))]
        driver.enter(super::lifecycle::SERVICE);
        let status = request(discover, driver.ctx, conn, generation);
        if status == 0 {
            DISCOVERING
        } else {
            self.setup_failed(status)
        }
    }
}

fn exchange(
    g: Option<&mut Gatt>,
    conn: u16,
    generation: u32,
    now: u64,
    timeout: u64,
    already: Option<i32>,
    ops: Option<&Ops>,
) -> i32 {
    let (
        Some(g),
        Some(Ops {
            ctx,
            exchange: Some(f),
            ..
        }),
    ) = (g, ops)
    else {
        return -1;
    };
    if already == Some(0) || !g.prepare(conn, generation, now, timeout) {
        return -1;
    }
    let result = request(*f, *ctx, conn, generation);
    if already == Some(result) {
        // Keep the original deadline while waiting for the peer event.
        g.setup = PEER_PENDING;
        return 0;
    }
    if result != 0 {
        g.setup_failed(result);
    }
    result
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub extern "C" fn coffee_scale_gatt_setup_begin(
    g: Option<&mut Gatt>,
    conn: u16,
    generation: u32,
    now: u64,
    timeout: u64,
    ops: Option<&Ops>,
) -> i32 {
    exchange(g, conn, generation, now, timeout, None, ops)
}

#[cfg_attr(not(target_arch = "xtensa"), unsafe(no_mangle))]
pub extern "C" fn coffee_scale_gatt_setup_begin_wait_peer_mtu(
    g: Option<&mut Gatt>,
    conn: u16,
    generation: u32,
    now: u64,
    timeout: u64,
    already: i32,
    ops: Option<&Ops>,
) -> i32 {
    exchange(g, conn, generation, now, timeout, Some(already), ops)
}

#[cfg_attr(not(target_arch = "xtensa"), unsafe(no_mangle))]
pub extern "C" fn coffee_scale_gatt_setup_mtu_result(
    g: Option<&mut Gatt>,
    conn: u16,
    generation: u32,
    at: u64,
    status: i32,
    mtu: u16,
    minimum: u16,
    invalid: i32,
    timeout: i32,
    ops: Option<&Ops>,
) -> u32 {
    let Some(g) = g else { return STALE };
    g.apply_mtu(
        MTU_PENDING,
        conn,
        generation,
        at,
        status,
        mtu,
        minimum,
        invalid,
        timeout,
        ops,
    )
}

#[cfg_attr(not(target_arch = "xtensa"), unsafe(no_mangle))]
pub extern "C" fn coffee_scale_gatt_setup_peer_mtu_result(
    g: Option<&mut Gatt>,
    conn: u16,
    generation: u32,
    e: Option<&Evidence>,
    att: u16,
    minimum: u16,
    invalid: i32,
    timeout: i32,
    ops: Option<&Ops>,
) -> u32 {
    let (Some(g), Some(e)) = (g, e) else {
        return STALE;
    };
    if !coffee_scale_gatt_mtu_evidence_matches(Some(e), conn, generation, att, minimum) {
        return STALE;
    }
    g.apply_mtu(
        PEER_PENDING,
        conn,
        generation,
        e.observed,
        0,
        e.mtu,
        minimum,
        invalid,
        timeout,
        ops,
    )
}

#[cfg_attr(not(target_arch = "xtensa"), unsafe(no_mangle))]
pub extern "C" fn coffee_scale_gatt_setup_begin_peer_mtu(
    g: Option<&mut Gatt>,
    conn: u16,
    generation: u32,
    now: u64,
    wait: u64,
    e: Option<&Evidence>,
    att: u16,
    minimum: u16,
    invalid: i32,
    timeout: i32,
    ops: Option<&Ops>,
) -> i32 {
    let (Some(g), Some(e)) = (g, e) else {
        return -1;
    };
    if ops.and_then(|o| o.discover).is_none()
        || !coffee_scale_gatt_mtu_evidence_matches(Some(e), conn, generation, att, minimum)
        || !g.prepare(conn, generation, now, wait)
    {
        return -1;
    }
    if g.apply_mtu(
        MTU_PENDING,
        conn,
        generation,
        now,
        0,
        e.mtu,
        minimum,
        invalid,
        timeout,
        ops,
    ) == DISCOVERING
    {
        0
    } else {
        g.error
    }
}

#[cfg_attr(not(target_arch = "xtensa"), unsafe(no_mangle))]
pub extern "C" fn coffee_scale_gatt_setup_expire(
    g: Option<&mut Gatt>,
    now: u64,
    error: i32,
) -> bool {
    let Some(g) = g else { return false };
    if !matches!(g.setup, MTU_PENDING | PEER_PENDING) || g.deadline == 0 || now < g.deadline {
        return false;
    }
    g.setup_failed(error);
    true
}

#[cfg_attr(not(target_arch = "xtensa"), unsafe(no_mangle))]
pub extern "C" fn coffee_scale_gatt_service_event(
    g: Option<&mut Gatt>,
    status: i32,
    done: i32,
    uuid: u16,
    start: u16,
    end: u16,
    ops: Option<&Ops>,
) -> i32 {
    let (Some(g), Some(o)) = (g, ops) else {
        return -1;
    };
    if g.phase != SERVICE {
        return -1;
    }
    let h = &mut g.handles;
    if status == 0 {
        if uuid == g.service_uuid && start != 0 && end >= start {
            h.service_start = start;
            h.service_end = end;
        }
        return 0;
    }
    let Some(f) = o.chars else {
        return g.fail(status);
    };
    if status != done || h.service_start == 0 || h.service_end < h.service_start {
        return g.fail(status);
    }
    g.phase = CHARACTERISTICS;
    #[cfg(any(target_arch = "xtensa", feature = "scale-host"))]
    o.enter(super::lifecycle::CHARACTERISTICS);
    let result = characteristics(
        f,
        o.ctx,
        g.conn,
        g.generation,
        h.service_start,
        h.service_end,
    );
    g.submitted(result)
}

fn narrow_range(start: u16, end: &mut u16, next: u16) {
    if start != 0 && next > start && (*end == 0 || next - 1 < *end) {
        *end = next - 1;
    }
}

#[cfg_attr(not(target_arch = "xtensa"), unsafe(no_mangle))]
pub extern "C" fn coffee_scale_gatt_characteristic_event(
    g: Option<&mut Gatt>,
    status: i32,
    done: i32,
    uuid: u16,
    definition: u16,
    value: u16,
    props: u16,
    notify: u16,
    write: u16,
    ops: Option<&Ops>,
) -> i32 {
    let (Some(g), Some(o)) = (g, ops) else {
        return -1;
    };
    if g.phase != CHARACTERISTICS {
        return -1;
    }
    let h = &mut g.handles;
    if status == 0 {
        if definition == 0 || value <= definition {
            return g.fail(-1);
        }
        if uuid == g.notify_uuid {
            if props & notify == 0 {
                return g.fail(-1);
            }
            h.notify_def = definition;
            h.notify = value;
        } else if uuid == g.command_uuid {
            if props & write == 0 {
                return g.fail(-1);
            }
            h.command_def = definition;
            h.command = value;
            h.command_notify = props & notify != 0;
        }
        narrow_range(h.notify_def, &mut h.notify_end, definition);
        narrow_range(h.command_def, &mut h.command_end, definition);
        return 0;
    }
    let Some(f) = o.descriptors else {
        return g.fail(status);
    };
    if status != done || h.notify == 0 || h.command == 0 {
        return g.fail(status);
    }
    if h.notify_end == 0 {
        h.notify_end = h.service_end;
    }
    if h.command_end == 0 {
        h.command_end = h.service_end;
    }
    // NimBLE searches after the characteristic value handle.
    if h.notify > h.notify_end {
        return g.fail(-1);
    }
    g.phase = DESCRIPTORS;
    #[cfg(any(target_arch = "xtensa", feature = "scale-host"))]
    o.enter(super::lifecycle::CCCD);
    let result = descriptors(f, o.ctx, g.conn, g.generation, h.notify, h.notify_end, 0);
    g.submitted(result)
}

#[cfg_attr(not(target_arch = "xtensa"), unsafe(no_mangle))]
pub extern "C" fn coffee_scale_gatt_descriptor_event(
    g: Option<&mut Gatt>,
    status: i32,
    done: i32,
    source: u16,
    uuid: u16,
    handle: u16,
    ops: Option<&Ops>,
) -> i32 {
    let (Some(g), Some(o)) = (g, ops) else {
        return -1;
    };
    if g.phase != DESCRIPTORS {
        return -1;
    }
    let h = &g.handles;
    if status == 0 {
        if source == h.notify && uuid == g.cccd_uuid && handle > h.notify && handle <= h.notify_end
        {
            g.cccd = handle;
        }
        return 0;
    }
    let Some(f) = o.write else {
        return g.fail(status);
    };
    if status != done || g.cccd == 0 {
        return g.fail(status);
    }
    #[cfg(any(target_arch = "xtensa", feature = "scale-host"))]
    if !o.enter(super::lifecycle::SUBSCRIBE) {
        return g.fail(o.invalid_state);
    }
    g.phase = SUBSCRIBING;
    g.submitted(subscribe(f, o.ctx, g.conn, g.generation, g.cccd, 0))
}

#[cfg_attr(not(target_arch = "xtensa"), unsafe(no_mangle))]
pub extern "C" fn coffee_scale_gatt_subscription_result(g: Option<&mut Gatt>, status: i32) -> bool {
    let Some(g) = g else { return false };
    if g.phase != SUBSCRIBING {
        return false;
    }
    g.phase = if status == 0 { READY } else { FAILED };
    status == 0
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub extern "C" fn coffee_scale_gatt_notification_route(
    g: Option<&Gatt>,
    conn: u16,
    attribute: u16,
    has_mbuf: bool,
) -> u32 {
    let Some(g) = g else {
        return 1;
    };
    coffee_scale_notification_route(
        g.phase == READY,
        g.conn,
        g.handles.notify,
        conn,
        attribute,
        has_mbuf,
    )
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub extern "C" fn coffee_scale_gatt_notification_matches(
    g: Option<&Gatt>,
    conn: u16,
    attribute: u16,
) -> bool {
    coffee_scale_gatt_notification_route(g, conn, attribute, true) == 0
}

const PROBE_DISCOVERING: u32 = 1;
const PROBE_SUBSCRIBING: u32 = 2;
const PROBE_COMPLETE: u32 = 3;
const PROBE_FAILED: u32 = 4;

#[cfg_attr(not(target_arch = "xtensa"), unsafe(no_mangle))]
pub extern "C" fn coffee_scale_gatt_command_probe_begin(
    g: Option<&mut Gatt>,
    id: u32,
    ops: Option<&Ops>,
) -> i32 {
    let (Some(g), Some(o)) = (g, ops) else {
        return -1;
    };
    let Some(f) = o.descriptors else { return -1 };
    let h = &mut g.handles;
    if id == 0
        || g.phase != READY
        || !h.command_notify
        || h.command == 0
        || h.command_end < h.command
        || o.write.is_none()
    {
        return -1;
    }
    h.command_cccd = 0;
    h.probe_id = id;
    h.probe_phase = PROBE_DISCOVERING;
    let result = descriptors(f, o.ctx, g.conn, g.generation, h.command, h.command_end, id);
    if result != 0 {
        h.probe_phase = PROBE_FAILED;
    }
    result
}

#[cfg_attr(not(target_arch = "xtensa"), unsafe(no_mangle))]
pub extern "C" fn coffee_scale_gatt_command_probe_descriptor_event(
    g: Option<&mut Gatt>,
    status: i32,
    done: i32,
    source: u16,
    uuid: u16,
    handle: u16,
    id: u32,
    ops: Option<&Ops>,
) -> i32 {
    let (Some(g), Some(o)) = (g, ops) else {
        return -1;
    };
    let h = &mut g.handles;
    if h.probe_phase != PROBE_DISCOVERING || h.probe_id != id {
        return -1;
    }
    if status == 0 {
        if source == h.command
            && uuid == g.cccd_uuid
            && handle > h.command
            && handle <= h.command_end
        {
            h.command_cccd = handle;
        }
        return 0;
    }
    if status != done || h.command_cccd == 0 {
        h.probe_phase = PROBE_FAILED;
        return if status == done { -1 } else { status };
    }
    let Some(f) = o.write else {
        h.probe_phase = PROBE_FAILED;
        return -1;
    };
    h.probe_phase = PROBE_SUBSCRIBING;
    let result = subscribe(f, o.ctx, g.conn, g.generation, h.command_cccd, id);
    if result != 0 {
        h.probe_phase = PROBE_FAILED;
    }
    result
}

#[cfg_attr(not(target_arch = "xtensa"), unsafe(no_mangle))]
pub extern "C" fn coffee_scale_gatt_command_probe_subscription_result(
    g: Option<&mut Gatt>,
    id: u32,
    status: i32,
) -> bool {
    let Some(g) = g else { return false };
    let h = &mut g.handles;
    if h.probe_id != id || h.probe_phase != PROBE_SUBSCRIBING {
        return false;
    }
    h.probe_phase = if status == 0 {
        PROBE_COMPLETE
    } else {
        PROBE_FAILED
    };
    status == 0
}

#[cfg(not(target_arch = "xtensa"))]
const _: () = {
    assert!(size_of::<Gatt>() == 72);
    assert!(core::mem::offset_of!(Gatt, handles) == 32);
    assert!(core::mem::offset_of!(Gatt, cccd) == 60);
    assert!(size_of::<Evidence>() == 24);
};
