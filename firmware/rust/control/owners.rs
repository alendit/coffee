//! Exclusive ownership of physical outputs and stock button presses.
use super::*;

pub(super) fn overlaps(a: &[u8; 64], b: &[u8; 64]) -> bool {
    a.iter().zip(b).any(|(&x, &y)| x & y != 0)
}

impl Plan {
    pub(super) fn conflicts(&self, masks: &Masks) -> bool {
        for (d, mask) in masks.iter().enumerate() {
            if !self.enabled[d] {
                continue;
            }
            for rule in self.rules[d].iter().take(self.rule_count[d] as usize) {
                if matches!(rule.action, REPLACE | DROP)
                    || rule.action == PATCH && overlaps(&rule.edit_mask, mask)
                {
                    return true;
                }
            }
        }
        false
    }
}

impl Preinfusion {
    pub(super) fn held(&self) -> bool {
        self.active || self.stop_pending
    }
    pub(super) fn needs_stop(&self) -> bool {
        self.stop_pending && !self.stop_attempted
    }
    pub(super) fn masks(&self) -> Masks {
        let mut masks = [[0; 64]; 2];
        if self.active {
            masks[LCC][2] = PATH;
        }
        if self.needs_stop() {
            masks[GICAR][1] = 8;
        }
        masks
    }
    pub(super) fn conflicts(&self, masks: &Masks) -> bool {
        self.active && masks[LCC][2] & PATH != 0 || self.needs_stop() && masks[GICAR][1] & 8 != 0
    }
    pub(super) fn same_shot(&self, id: &[u8], generation: u32) -> bool {
        generation != 0 && generation == self.generation && matches_id(&self.shot_id, id)
    }
}

impl SteamWater {
    pub(super) fn reset(&mut self) {
        let generation = self.generation.wrapping_add(1).max(1);
        self.clear();
        self.generation = generation;
    }
}

impl Core {
    pub(super) fn rebuild(&mut self) {
        self.service_descriptors.clear();
        self.service_descriptor_set = [false; 2];
        for owner in &self.owners {
            if !owner.active {
                continue;
            }
            for d in 0..2 {
                if owner.enabled[d] && !self.service_descriptor_set[d] {
                    self.service_descriptors[d] = owner.descriptors[d];
                    self.service_descriptor_set[d] = true;
                }
            }
        }
    }

    pub(super) fn expire_owners(&mut self, now: u64) {
        let mut removed = false;
        for owner in &mut self.owners {
            if owner.active && now >= owner.lease_expires_us {
                owner.clear();
                removed = true;
            }
        }
        if removed {
            self.rebuild();
        }
    }

    pub(super) fn expire_water(&mut self, now: u64) {
        if self.steam_water.active && now >= self.steam_water.lease_expires_us {
            self.steam_water.reset();
        }
    }

    pub(super) fn descriptor(&self, d: usize, header: u8) -> Option<&Descriptor> {
        let mut selected: Option<&Descriptor> = None;
        for o in &self.owners {
            if !o.active || !*o.enabled.get(d)? {
                continue;
            }
            let desc = o.descriptors.get(d)?;
            if desc.header != header {
                continue;
            }
            if selected.is_some_and(|s| !s.same(desc)) {
                return None;
            }
            selected = Some(desc);
        }
        selected
    }

    fn conflicts(&self, masks: &Masks, except: Option<u32>) -> bool {
        if self.session.active && self.plan().conflicts(masks)
            || self.startup_prime.held() && masks[LCC][2] & PATH != 0
        {
            return true;
        }
        for owner in &self.owners {
            if !owner.active || Some(owner.owner_id) == except {
                continue;
            }
            for (d, mask) in masks.iter().enumerate() {
                if owner.enabled[d] && overlaps(&owner.masks[d], mask) {
                    return true;
                }
            }
        }
        false
    }

    fn enable_water(&mut self) -> bool {
        let mut masks = [[0; 64]; 2];
        masks[GICAR][1] = 0x20;
        masks[LCC][2] = PATH;
        if self.conflicts(&masks, None) {
            return false;
        }
        self.steam_water.reset();
        for d in 0..2 {
            let frame = &protocol::FRAMES[d].0;
            let plan = self.plan();
            if !frame.valid()
                || plan.enabled[d] && !plan.descriptors[d].same(frame)
                || self
                    .owners
                    .iter()
                    .any(|o| o.active && o.enabled[d] && !o.descriptors[d].same(frame))
            {
                self.steam_water.reset();
                return false;
            }
            self.steam_water.descriptors[d] = *frame;
        }
        self.steam_water.masks = masks;
        self.steam_water.active = true;
        true
    }

    fn update_path(
        &mut self,
        id: &[u8],
        generation: u32,
        owner: u32,
        active: bool,
        pump: bool,
    ) -> u32 {
        let p = &mut self.preinfusion;
        if !active {
            if !p.held() {
                return OK;
            }
            if !p.same_shot(id, generation) {
                return SESSION;
            }
            p.clear();
            return OK;
        }
        if p.active && (!p.same_shot(id, generation) || p.path_owner_id != owner)
            || p.stop_latched && p.same_shot(id, generation)
            || self.steam_water.active
        {
            return BUSY;
        }
        if owner != 0
            && !self.owners.iter().any(|o| {
                o.active && o.owner_id == owner && o.enabled[LCC] && o.masks[LCC][2] & PATH == PATH
            })
        {
            return SESSION;
        }
        let mut masks = [[0; 64]; 2];
        masks[LCC][2] = PATH;
        if self.conflicts(&masks, Some(owner)) {
            return BUSY;
        }
        let p = &mut self.preinfusion;
        if !p.active {
            p.clear();
            for d in 0..2 {
                let frame = &protocol::FRAMES[d].0;
                if !frame.valid() {
                    p.clear();
                    return PROFILE;
                }
                p.descriptors[d] = *frame;
            }
            copy_id(&mut p.shot_id, id);
            p.generation = generation;
            p.path_owner_id = owner;
            p.enabled[LCC] = true;
            p.active = true;
        }
        p.pump_enabled = pump;
        OK
    }

    fn stop_path(&mut self, id: &[u8], generation: u32) -> u32 {
        let p = &mut self.preinfusion;
        if p.held() {
            if !p.same_shot(id, generation) || p.stop_pending || p.stop_attempted {
                return INVALID;
            }
        } else {
            if p.stop_latched && p.same_shot(id, generation) {
                return INVALID;
            }
            p.clear();
            copy_id(&mut p.shot_id, id);
            p.generation = generation;
            p.descriptors[GICAR] = protocol::FRAMES[GICAR].0;
            if !p.descriptors[GICAR].valid() {
                p.clear();
                return PROFILE;
            }
        }
        if p.path_owner_id != 0 {
            // The request owner stops native brewing. A stock toggle could restart it.
            p.pump_enabled = false;
            return OK;
        }
        let mut masks = [[0; 64]; 2];
        masks[GICAR][1] = 8;
        if self.conflicts(&masks, None) {
            self.preinfusion.stop_attempted = true;
            return BUSY;
        }
        let p = &mut self.preinfusion;
        if p.descriptors[GICAR].length == 0 {
            p.descriptors[GICAR] = protocol::FRAMES[GICAR].0;
            if !p.descriptors[GICAR].valid() {
                return PROFILE;
            }
        }
        p.enabled[GICAR] = true;
        p.stop_pending = true;
        OK
    }
}

impl Core {
    fn refresh_water_leases(&mut self, now: u64) {
        self.live(now);
        self.expire_owners(now);
        self.expire_water(now);
    }

    // A final transmit check can revoke the frame's edit. It must
    // never acquire water ownership or build a new inspection plan.
    pub(crate) fn withdraw_water(&mut self, now: u64) {
        if now == 0 {
            return;
        }
        self.refresh_water_leases(now);
        if self.steam_water.active || self.steam_water.water_held {
            self.steam_water.reset();
        }
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_control_steam_water_mode_update(
    core: Option<&mut Core>,
    active: bool,
    now: u64,
) -> bool {
    let Some(c) = core.filter(|_| now != 0) else {
        return false;
    };
    if !active {
        c.withdraw_water(now);
        return false;
    }
    c.refresh_water_leases(now);
    if c.preinfusion.active || (!c.steam_water.active && !c.enable_water()) {
        return false;
    }
    c.steam_water.lease_expires_us = now.wrapping_add(WATER_LEASE);
    true
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn coffee_control_preinfusion_update(
    core: Option<&mut Core>,
    id: *const u8,
    generation: u32,
    owner: u32,
    active: bool,
    pump: bool,
    now: u64,
) -> u32 {
    let (Some(c), Some(id)) = (core, unsafe { name(id, 33) }) else {
        return INVALID;
    };
    if id.is_empty() || now == 0 || generation == 0 {
        return INVALID;
    }
    c.update_path(id, generation, owner, active, pump)
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn coffee_control_preinfusion_stop_request(
    core: Option<&mut Core>,
    id: *const u8,
    generation: u32,
    now: u64,
) -> u32 {
    let (Some(c), Some(id)) = (core, unsafe { name(id, 33) }) else {
        return INVALID;
    };
    if id.is_empty() || now == 0 || generation == 0 {
        return INVALID;
    }
    c.stop_path(id, generation)
}
