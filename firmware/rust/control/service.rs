//! Signal ownership, scheduled steps and elapsed-time duty windows.
use super::*;

// End both shared borrows before obtaining exclusive access to the owner.
unsafe fn access<'a>(
    core: *mut Core,
    id: *const u8,
    owner: u32,
    now: u64,
) -> Result<&'a mut Core, u32> {
    if core.is_null() || id.is_null() || owner == 0 {
        return Err(INVALID);
    }
    if !unsafe { (*core).matches(id) } {
        return Err(SESSION);
    }
    let c = unsafe { &mut *core };
    if !c.live(now) {
        return Err(EXPIRED);
    }
    c.expire_owners(now);
    Ok(c)
}

macro_rules! admit {
    ($c:expr,$id:expr,$owner:expr,$now:expr) => {
        match unsafe { access($c, $id, $owner, $now) } {
            Err(code) => return code,
            Ok(c) => c,
        }
    };
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn coffee_control_service_claim(
    core: *mut Core,
    id: *const u8,
    owner: u32,
    enabled: Option<&[bool; 2]>,
    descriptors: Option<&[Descriptor; 2]>,
    masks: Option<&Masks>,
    now: u64,
    ms: u32,
) -> u32 {
    let (Some(enabled), Some(desc), Some(masks)) = (enabled, descriptors, masks) else {
        return INVALID;
    };
    if !lease(ms) {
        return INVALID;
    }
    let c = admit!(core, id, owner, now);
    c.claim(owner, enabled, desc, masks, now, ms)
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn coffee_control_service_program(
    core: *mut Core,
    id: *const u8,
    owner: u32,
    direction: u32,
    after: u32,
    repeat: bool,
    hold: bool,
    count: u8,
    steps: *const ProgramStep,
    now: u64,
) -> u32 {
    let d = direction as usize;
    if d >= 2 || steps.is_null() || !(1..=8).contains(&count) || (hold && (repeat || count != 1)) {
        return INVALID;
    }
    let c = admit!(core, id, owner, now);
    let steps = unsafe { core::slice::from_raw_parts(steps, count as usize) };
    c.program(owner, d, after, repeat, hold, steps)
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub unsafe extern "C" fn coffee_control_service_program_window(
    core: *mut Core,
    id: *const u8,
    owner: u32,
    direction: u32,
    origin_us: u64,
    period_us: u32,
    on_us: u32,
    value_offset: u8,
    on_value: u8,
    now: u64,
) -> u32 {
    let d = direction as usize;
    if d >= 2 || period_us == 0 || on_us > period_us {
        return INVALID;
    }
    let c = admit!(core, id, owner, now);
    c.window(
        owner,
        d,
        Window {
            origin_us,
            period_us,
            on_us,
            value_offset,
            on_value,
        },
    )
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn coffee_control_service_cancel(
    core: *mut Core,
    id: *const u8,
    owner: u32,
    now: u64,
) -> u32 {
    let c = admit!(core, id, owner, now);
    let Some(o) = c
        .owners
        .iter_mut()
        .find(|o| o.active && o.owner_id == owner)
    else {
        return SESSION;
    };
    if c.service_generation == u32::MAX {
        return CAPACITY;
    }
    for g in &mut o.cancel_generation {
        if *g == u32::MAX {
            return CAPACITY;
        }
        *g += 1;
    }
    for p in &mut o.programs {
        p.clear();
    }
    c.service_generation += 1;
    OK
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn coffee_control_service_renew(
    core: *mut Core,
    id: *const u8,
    owner: u32,
    now: u64,
    ms: u32,
    out: Output<u64>,
) -> u32 {
    if !lease(ms) {
        return INVALID;
    }
    let c = admit!(core, id, owner, now);
    let Some(expiry) = c.extend_owner(owner, now, ms) else {
        return EXPIRED;
    };
    if let Some(out) = out {
        out.write(expiry);
    }
    OK
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn coffee_control_service_release(
    core: *mut Core,
    id: *const u8,
    owner: u32,
    now: u64,
) -> u32 {
    let c = admit!(core, id, owner, now);
    c.remove_owner(owner)
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub unsafe extern "C" fn coffee_control_service_cleaning_handoff(
    core: *mut Core,
    id: *const u8,
    gicar: Option<&Descriptor>,
    now: u64,
) -> u32 {
    let Some(desc) = gicar else {
        return INVALID;
    };
    let c = admit!(core, id, BUTTON_OWNER, now);
    c.cleaning_handoff(desc, now)
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn coffee_control_apply_service_request(
    core: *mut Core,
    id: *const u8,
    request: Option<&ServiceRequest>,
    now: u64,
    out: Output<u64>,
) -> u32 {
    let Some(r) = request else {
        return INVALID;
    };
    if core.is_null() || id.is_null() {
        return INVALID;
    }
    let mut out = out;
    if let Some(value) = out.as_mut() {
        value.write(0);
    }
    let owner = r.owner_id;
    // The request and its step storage belong to the caller for this call.
    unsafe {
        match r.operation {
            1 => coffee_control_service_claim(
                core,
                id,
                owner,
                Some(&r.enabled),
                Some(&r.descriptors),
                Some(&r.masks),
                now,
                r.lease_ms,
            ),
            2 => {
                let d = r.direction as usize;
                if d >= 2 {
                    return INVALID;
                }
                let Some(slot) = (&*core)
                    .owners
                    .iter()
                    .find(|o| o.active && o.owner_id == owner)
                else {
                    return PROFILE;
                };
                if !slot.enabled[d] || !slot.descriptors[d].same(&r.descriptors[d]) {
                    return PROFILE;
                }
                coffee_control_service_program(
                    core,
                    id,
                    owner,
                    d as u32,
                    r.after_frames,
                    r.repeat,
                    r.hold,
                    r.step_count,
                    r.steps.as_ptr(),
                    now,
                )
            }
            3 => coffee_control_service_cancel(core, id, owner, now),
            4 => coffee_control_service_renew(core, id, owner, now, r.lease_ms, out),
            5 => coffee_control_service_release(core, id, owner, now),
            _ => INVALID,
        }
    }
}
