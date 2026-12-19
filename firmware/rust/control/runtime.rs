//! Control owner operations. Callers hold the existing control lock. No
//! reference into a session, plan bank, program or framer crosses the lock.
use super::*;

#[unsafe(no_mangle)]
pub static coffee_control_core_bytes: usize = size_of::<Core>();

#[repr(C)]
pub struct Authority {
    lease_expires_us: u64,
    service_generation: u32,
    prime_generation: u32,
    water_generation: u32,
    session_active: bool,
    prime_active: bool,
    prime_held: bool,
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_control_authority(c: &Core) -> Authority {
    Authority {
        lease_expires_us: c.session.lease_expires_us,
        service_generation: c.service_generation,
        prime_generation: c.startup_prime.generation,
        water_generation: c.steam_water.generation,
        session_active: c.session.active,
        prime_active: c.startup_prime.active,
        prime_held: c.startup_prime.held(),
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_control_owner_mask(c: &Core, owner: u32) -> u8 {
    c.owners
        .iter()
        .find(|o| o.active && o.owner_id == owner)
        .map_or(0, |o| {
            u8::from(o.enabled[LCC]) | (u8::from(o.enabled[GICAR]) << 1)
        })
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn coffee_control_session_matches(c: &Core, id: *const u8) -> bool {
    c.session.session_id[0] != 0 && unsafe { c.matches(id) }
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_control_active_session(c: &Core, out: &mut MaybeUninit<[u8; 64]>) -> bool {
    out.write(if c.session.active {
        c.session.session_id
    } else {
        [0; 64]
    });
    c.session.active
}

#[cfg(any(target_arch = "xtensa", feature = "workspace-host"))]
impl Core {
    pub(crate) fn session_snapshot() -> Option<crate::client::Session> {
        super::signal_adapter::locked(false, |core| {
            if core.session.active {
                core.session.session_id
            } else {
                [0; 64]
            }
        })
    }

    // Revocation can yield while brew unwinds. Match the session captured
    // before waiting, preserving a replacement and any pinned stock frame.
    pub(crate) fn revoke_runtime(
        &mut self,
        id: &crate::client::Session,
        ledger: &mut RequestLedger,
    ) {
        self.preempt();
        if self.session.active && super::brew::matches(self, id) {
            self.close();
        }
        self.preinfusion.clear();
        for direction in 0..2 {
            coffee_control_sync_receipt(self, ledger, direction);
        }
    }
}

#[cfg_attr(not(target_arch = "xtensa"), unsafe(no_mangle))]
pub extern "C" fn coffee_control_detach(c: &mut Core, ledger: &mut RequestLedger) -> bool {
    // Refuse to detach over a replacement session or a live injection.
    if c.session.active || c.injections.iter().any(|i| i.state == 2) {
        return false;
    }
    c.session.session_id.fill(0);
    ledger.clear();
    true
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_control_sync_receipt(
    c: &Core,
    ledger: &mut RequestLedger,
    direction: u32,
) {
    let Some(cmd) = c.injections.get(direction as usize) else {
        return;
    };
    if cmd.request_id == 0 || !unsafe { ledger.matches(c.session.session_id.as_ptr()) } {
        return;
    }
    let Some(receipt) = ledger.find(cmd.request_id) else {
        return;
    };
    receipt.direction = direction as u8;
    receipt.boundary_frame_id = cmd.boundary_frame_id;
    receipt.bytes_enqueued = cmd.enqueued;
    match cmd.state {
        1 => receipt.state = 3,
        2 => receipt.state = 4,
        3 => {
            receipt.state = 5;
            receipt.error = 0;
        }
        4 => {
            receipt.state = match cmd.error {
                3 => 9,
                4 if cmd.enqueued != 0 => 6,
                _ => 7,
            };
            receipt.error = match cmd.error {
                2..=4 => cmd.error,
                _ => 1,
            };
        }
        _ => {}
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_control_auto_stop_valid(
    c: &Core,
    r: &ServiceRequest,
    offset: u8,
    mask: u8,
) -> bool {
    let d = GICAR;
    let desc = &r.descriptors[d];
    let frame = &protocol::FRAMES[d].0;
    if !r.auto_stop
        || r.operation != 2
        || r.direction as usize != d
        || r.after_frames != 0
        || r.repeat
        || r.hold
        || r.step_count != 1
        || r.steps[0].duration_frames != 1
        || r.auto_stop_run_generation == 0
        || r.auto_stop_lifecycle_epoch == 0
        || r.auto_stop_shot_id[0] == 0
        || desc.header != frame.header
        || desc.length != frame.length
        || offset >= desc.length
        || mask == 0
        || r.steps[0].values[offset as usize] & mask != mask
        || c.service_generation >= u32::MAX - 1
        || c.candidate_sequence[d] == u32::MAX
    {
        return false;
    }
    let Some(o) = c
        .owners
        .iter()
        .find(|o| o.active && o.owner_id == r.owner_id)
    else {
        return false;
    };
    o.enabled == [false, true]
        && !o.cancel_generation.contains(&u32::MAX)
        && o.masks[LCC] == [0; 64]
        && o.masks[d]
            .iter()
            .enumerate()
            .all(|(i, &v)| v == if i == offset as usize { mask } else { 0 })
}

#[repr(C)]
#[derive(Default)]
pub struct DirectionStatus {
    enabled: u8,
    adopted_generation: u32,
    malformed: u32,
    hold_expired: u32,
    matches: u32,
    edits: u32,
    drops: u32,
    expiry_service_delay_us: u64,
    injection_pending: bool,
    injection_state: u8,
    injection_request_id: u32,
    injection_deadline_us: u64,
}

#[repr(C)]
#[derive(Default)]
pub struct Status {
    active: bool,
    expired: bool,
    run_generation: u32,
    generation: u32,
    observation_lost: u32,
    lease_expires_us: u64,
    now_us: u64,
    lease_expiry_service_delay_us: u64,
    directions: [DirectionStatus; 2],
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_control_snapshot(c: &Core, now: u64, out: &mut MaybeUninit<Status>) {
    let out = out.write(Status::default());
    out.active = c.session.active;
    out.expired = c.session.expired;
    out.run_generation = c.session.run_generation;
    out.generation = c.plan().generation;
    out.observation_lost = c.observation_lost;
    out.lease_expires_us = c.session.lease_expires_us;
    out.now_us = now;
    out.lease_expiry_service_delay_us = c.session.expiry_service_delay_us;
    for (d, row) in out.directions.iter_mut().enumerate() {
        let f = &c.framers[d];
        let i = &c.injections[d];
        row.enabled = c.direction_enabled(d) as u8;
        row.adopted_generation = c.adopted_generation[d];
        row.malformed = f.malformed;
        row.hold_expired = f.hold_expired;
        row.matches = f.matches;
        row.edits = f.edits;
        row.drops = f.drops;
        row.expiry_service_delay_us = c.expiry_service_delay_us[d];
        row.injection_pending = i.pending;
        row.injection_state = i.state;
        row.injection_request_id = i.request_id;
        row.injection_deadline_us = i.deadline_us;
    }
}
const _: () = {
    assert!(size_of::<Status>() == 152);
    assert!(size_of::<Authority>() == 24);
};
