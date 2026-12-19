//! Brew requests are admitted by the same control core as workspace
//! requests. Never wait for UART while holding the control lock. During
//! that wait a lease may expire or be replaced, even with the same mask.
#![forbid(unsafe_code)]
use super::{signal_adapter as port, *};

type Session = [u8; 64];
const OUTPUT: u32 = crate::snapshots::BREW_OUTPUT_OWNER_ID;
const LEASE_MS: u32 = 500;

pub(super) fn matches(c: &Core, id: &Session) -> bool {
    let Some(end) = id.iter().position(|&b| b == 0) else {
        return false;
    };
    end != 0
        && id
            .get(..end)
            .is_some_and(|s| matches_id(&c.session.session_id, s))
}

fn admitted(c: &mut Core, now: u64) -> bool {
    if !c.live(now) {
        return false;
    }
    c.expire_owners(now);
    true
}

pub(crate) fn session_valid(id: &Session) -> bool {
    port::locked(false, |c| {
        matches(c, id) && c.session.active && port::now() < c.session.lease_expires_us
    }) == Some(true)
}

pub(crate) fn session_renew(id: &Session, epoch: u32) -> bool {
    epoch == port::epoch()
        && port::locked(false, |c| {
            if epoch != port::epoch() || !matches(c, id) {
                return false;
            }
            let now = port::now();
            if !c.live(now) {
                return false;
            }
            c.session.lease_expires_us = deadline(now, 60000);
            true
        }) == Some(true)
        && epoch == port::epoch()
}

// Retain the identity of the actual claim, not just its direction.
// A reused owner ID cannot authorize a delayed program or release.
#[derive(Clone, Copy, PartialEq, Eq)]
struct Lease {
    mask: u8,
    token: u32,
}
fn lease_of(c: &Core, owner: u32) -> Option<Lease> {
    let slot = c.owners.iter().find(|o| o.active && o.owner_id == owner)?;
    let mask = u8::from(slot.enabled[LCC]) | (u8::from(slot.enabled[GICAR]) << 1);
    (mask != 0).then_some(Lease {
        mask,
        token: slot.token,
    })
}

fn fenced(mask: u8, action: impl FnOnce(&mut Core) -> bool) -> Option<bool> {
    if !port::reserve(mask) {
        return None;
    }
    let changed = port::settle(mask).then(|| port::locked(true, action) == Some(true));
    // Publish the current ownership mask under the lock before reopening
    // generated command admission. Release our reference on every failure.
    let released = port::finish(mask);
    changed.map(|ok| ok && released)
}

fn claim_signal(id: &Session, owner: u32, epoch: u32, button: bool) -> bool {
    if owner == 0 || epoch != port::epoch() {
        return false;
    }
    const BUTTON_MASK: Masks = {
        let mut m = [[0; 64]; 2];
        m[GICAR][protocol::BREW_BUTTON.0] = protocol::BREW_BUTTON.1;
        m
    };
    const OUTPUT_MASK: Masks = {
        let mut m = [[0; 64]; 2];
        m[LCC][protocol::BREW_PATH_PUMP.0] = PATH;
        m
    };
    const HEATER_MASK: Masks = {
        let mut m = [[0; 64]; 2];
        m[LCC][protocol::HEATER.0] = protocol::HEATER.1;
        m
    };
    let mask = if button { 2 } else { 1 };
    fenced(mask, |c| {
        if epoch != port::epoch() || !matches(c, id) {
            return false;
        }
        let now = port::now();
        if !admitted(c, now) {
            return false;
        }
        let rc = if button {
            c.claim(
                owner,
                &[false, true],
                &[program::EMPTY, protocol::FRAMES[GICAR].0],
                &BUTTON_MASK,
                now,
                LEASE_MS,
            )
        } else {
            let masks = if owner == OUTPUT {
                &OUTPUT_MASK
            } else {
                &HEATER_MASK
            };
            c.claim(
                owner,
                &[true, false],
                &[protocol::FRAMES[LCC].0, program::EMPTY],
                masks,
                now,
                LEASE_MS,
            )
        };
        if rc != OK {
            return false;
        }
        if button && !hold(c, owner, GICAR, 0) {
            c.remove_owner(owner);
            return false;
        }
        true
    }) == Some(true)
        && epoch == port::epoch()
}

pub(crate) fn claim(id: &Session, owner: u32, epoch: u32) -> bool {
    claim_signal(id, owner, epoch, false)
}
pub(crate) fn button_claim(id: &Session, epoch: u32) -> bool {
    claim_signal(id, BUTTON_OWNER, epoch, true)
}
pub(crate) fn output_claim(id: &Session, epoch: u32) -> bool {
    claim_signal(id, OUTPUT, epoch, false)
}

fn hold(c: &mut Core, owner: u32, direction: usize, bits: u8) -> bool {
    let mut step = ProgramStep {
        duration_frames: 1,
        values: [0; 64],
    };
    step.values[protocol::BREW_PATH_PUMP.0] = bits;
    c.program(owner, direction, 0, false, true, &[step]) == OK
}

fn existing(
    id: &Session,
    owner: u32,
    epoch: Option<u32>,
    action: impl FnOnce(&mut Core) -> bool,
) -> Option<bool> {
    if owner == 0 || epoch.is_some_and(|e| e != port::epoch()) {
        return None;
    }
    let previous = port::locked(false, |c| {
        if matches(c, id) {
            lease_of(c, owner)
        } else {
            None
        }
    })??;
    if owner == OUTPUT && previous.mask != 1 {
        return None;
    }
    fenced(previous.mask, |c| {
        if epoch.is_some_and(|e| e != port::epoch())
            || !matches(c, id)
            || lease_of(c, owner) != Some(previous)
        {
            return false;
        }
        admitted(c, port::now()) && action(c)
    })
}

pub(crate) fn program(
    id: &Session,
    owner: u32,
    epoch: u32,
    origin_us: u64,
    period_us: u32,
    on_us: u32,
) -> bool {
    if period_us == 0 || on_us > period_us {
        return false;
    }
    existing(id, owner, Some(epoch), |c| {
        c.window(
            owner,
            LCC,
            Window {
                origin_us,
                period_us,
                on_us,
                value_offset: protocol::HEATER.0 as u8,
                on_value: protocol::HEATER.1,
            },
        ) == OK
    }) == Some(true)
        && epoch == port::epoch()
}
pub(crate) fn button_suppress(id: &Session, epoch: u32) -> bool {
    existing(id, BUTTON_OWNER, Some(epoch), |c| {
        hold(c, BUTTON_OWNER, GICAR, 0)
    }) == Some(true)
        && epoch == port::epoch()
}
pub(crate) fn output_program(id: &Session, epoch: u32, pump: bool, valve: bool) -> bool {
    let bits = (if pump { protocol::BREW_PATH_PUMP.1 } else { 0 })
        | (if valve {
            protocol::BREW_PATH_VALVE.1
        } else {
            0
        });
    existing(id, OUTPUT, Some(epoch), |c| hold(c, OUTPUT, LCC, bits)) == Some(true)
        && epoch == port::epoch()
}

pub(crate) fn cleaning_handoff(id: &Session, epoch: u32) -> bool {
    existing(id, BUTTON_OWNER, Some(epoch), |c| {
        lease_of(c, BUTTON_OWNER).is_some_and(|v| v.mask == 2)
            && lease_of(c, OUTPUT).is_none()
            && c.cleaning_handoff(&protocol::FRAMES[GICAR].0, port::now()) == OK
    }) == Some(true)
        && epoch == port::epoch()
}

pub(crate) fn renew(id: &Session, owner: u32, epoch: u32) -> bool {
    // Renewal changes only the deadline. It must not drain queued commands
    // or change the duty window origin.
    owner != 0
        && epoch == port::epoch()
        && port::locked(true, |c| {
            if epoch != port::epoch() || !matches(c, id) {
                return false;
            }
            let Some(lease) = lease_of(c, owner) else {
                return false;
            };
            if owner == OUTPUT && lease.mask != 1 {
                return false;
            }
            let now = port::now();
            admitted(c, now) && c.extend_owner(owner, now, LEASE_MS).is_some()
        }) == Some(true)
        && epoch == port::epoch()
}
pub(crate) fn button_renew(id: &Session, epoch: u32) -> bool {
    renew(id, BUTTON_OWNER, epoch)
}
pub(crate) fn output_renew(id: &Session, epoch: u32) -> bool {
    renew(id, OUTPUT, epoch)
}

pub(crate) fn release(id: &Session, owner: u32) {
    let result = existing(id, owner, None, |c| c.remove_owner(owner) == OK);
    if owner == OUTPUT && result.is_some() {
        port::notify();
    }
}
pub(crate) fn button_release(id: &Session) {
    release(id, BUTTON_OWNER)
}
pub(crate) fn output_release(id: &Session) {
    release(id, OUTPUT)
}
