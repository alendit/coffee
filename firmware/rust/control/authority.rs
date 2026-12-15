//! Recheck leases and ownership at the TX boundary. Restore just the affected
//! bits before overlaying the current water or preinfusion decision.
use super::*;

fn same_string(left: &[u8], right: &[u8]) -> bool {
    left.iter()
        .position(|&b| b == 0)
        .and_then(|n| left.get(..n))
        .is_some_and(|id| matches_id(right, id))
}

impl Event {
    pub(super) fn restore_bytes(&mut self) {
        if let Some(data) = self.original.get(..self.length as usize) {
            let _ = copy_prefix(&mut self.output, data);
        }
    }
    pub(super) fn pass(&mut self) {
        self.restore_bytes();
        self.output_length = self.length;
        self.action = 0;
    }
    pub(super) fn valid_output(&self) -> bool {
        self.descriptor.valid()
            && self
                .output
                .get(..self.output_length as usize)
                .is_some_and(|b| self.descriptor.accepts(b))
    }
    fn finish_overlay(&mut self) -> bool {
        self.descriptor.repair(&mut self.output);
        self.output_length = self.length;
        if !self.valid_output() {
            self.pass();
            return false;
        }
        let n = self.length as usize;
        self.action = u8::from(self.output.get(..n) != self.original.get(..n));
        true
    }
    fn restore_mask(&mut self, i: usize, mask: u8) {
        if i < 64 {
            self.output[i] = self.output[i] & !mask | self.original[i] & mask;
        }
    }
}

impl Core {
    fn authorize_water(&mut self, event: &mut Event, now: u64) {
        if event.steam_water_generation == 0
            || event.output_length != event.length
            || event.length < 3
        {
            return;
        }
        let reply = event.direction as usize == GICAR;
        if reply {
            event.restore_mask(1, 0x20);
        } else {
            event.restore_mask(2, PATH);
        }
        let water = &mut self.steam_water;
        if water.active
            && water.generation == event.steam_water_generation
            && now < water.lease_expires_us
            && event.frame_ready_us != 0
            && now >= event.frame_ready_us
            && now - event.frame_ready_us <= WATER_LEASE
        {
            if reply {
                event.output[1] &= !0x20;
            } else if water.water_held
                && now >= water.water_rx_us
                && now - water.water_rx_us <= WATER_LEASE
            {
                event.output[2] = (event.output[2] | 0x10) & !0x20;
            }
        }
        if !event.finish_overlay() {
            self.executor_faults = self.executor_faults.wrapping_add(1);
            water.water_held = false;
        }
    }

    fn authorize_path(&mut self, event: &mut Event) {
        if !event.preinfusion_frame
            || event.length < 3
            || !event.descriptor.valid()
            || !event
                .original
                .get(..event.length as usize)
                .is_some_and(|b| event.descriptor.accepts(b))
        {
            return;
        }
        let p = &mut self.preinfusion;
        let current = p.generation == event.preinfusion_generation
            && same_string(&p.shot_id, &event.preinfusion_shot_id);
        if event.direction as usize == LCC {
            let native = event.service_action
                && p.path_owner_id != 0
                && event
                    .service_owner_ids
                    .iter()
                    .take(event.service_owner_count as usize)
                    .any(|&id| id == p.path_owner_id)
                && self.owners.iter().any(|o| {
                    o.active
                        && o.owner_id == p.path_owner_id
                        && o.enabled[LCC]
                        && o.masks[LCC][2] & PATH == PATH
                });
            if !native {
                event.restore_mask(2, PATH);
            }
            // A native path-off command closes the overlay for this shot.
            if event.output[2] & PATH == 0 {
                if current && p.active && (p.original_path_seen || p.stop_pending) {
                    p.active = false;
                    p.stop_latched = true;
                    p.stop_pending = false;
                }
            } else if current && p.active {
                p.original_path_seen = true;
                event.output[2] =
                    event.output[2] & !PATH | if p.pump_enabled { PATH } else { 0x20 };
            }
        } else {
            event.restore_mask(1, 8);
            if current && p.stop_pending {
                if p.stop_attempted {
                    if event.preinfusion_stop {
                        event.output[1] |= 8;
                    }
                } else {
                    p.stop_attempted = true;
                    // A physical press already supplies the stop edge.
                    if event.original[1] & 8 != 0 {
                        p.stop_pending = false;
                        event.preinfusion_stop = false;
                    } else {
                        event.preinfusion_stop = true;
                        event.output[1] |= 8;
                    }
                }
            } else {
                event.preinfusion_stop = false;
            }
        }
        if !event.finish_overlay() {
            self.executor_faults = self.executor_faults.wrapping_add(1);
        }
    }

    fn event_session(&mut self, event: &Event, now: u64) -> bool {
        self.live(now) && same_string(&event.session_id, &self.session.session_id)
    }

    fn authorize(&mut self, port: Port, event: &mut Event, now: u64) -> bool {
        if event.startup_prime_off {
            let p = &self.startup_prime;
            if !p.safe_off_pending || p.safe_off_generation != event.startup_prime_generation {
                event.output_length = 0;
                event.dropped = true;
                return false;
            }
            if let Some(bytes) = p.safe_off_frame.get(..event.length as usize) {
                let _ = copy_prefix(&mut event.output, bytes);
            }
            event.output_length = event.length;
            return event.valid_output();
        }
        if event.injection {
            if self.event_session(event, now) {
                return true;
            }
            sessions::coffee_control_finish_injection(
                Some(self),
                event.direction.into(),
                event.request_id,
                0,
                false,
                true,
            );
            event.output_length = 0;
            return false;
        }
        if event.service_action {
            let live = self.event_session(event, now);
            self.reauthorize(port, event, now, live);
        } else if event.action != 0 && !self.event_session(event, now) {
            event.dropped = false;
            event.pass();
            if event.steam_water_generation == 0 && !event.preinfusion_frame {
                return false;
            }
        }
        self.authorize_water(event, now);
        self.authorize_path(event);
        true
    }
}

impl StartupPrime {
    fn clear_off(&mut self) {
        self.safe_off_pending = false;
        self.last_forwarded_valid = false;
        self.last_forwarded_length = 0;
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_control_authorize_event(
    c: Option<&mut Core>,
    event: Option<&mut Event>,
    now: u64,
) -> bool {
    let (Some(c), Some(e)) = (c, event) else {
        return false;
    };
    let Some(port) = Port::new(e.direction.into()) else {
        return false;
    };
    e.ready && e.length <= 64 && c.authorize(port, e, now)
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_control_complete_event(c: Option<&mut Core>, event: Option<&Event>) {
    let (Some(c), Some(e)) = (c, event) else {
        return;
    };
    let d = e.direction as usize;
    if d >= 2 {
        return;
    }
    let p = &mut c.startup_prime;
    if e.startup_prime_off {
        if e.tx_succeeded
            && p.safe_off_pending
            && p.safe_off_generation == e.startup_prime_generation
        {
            p.clear_off();
        }
        return;
    }
    if e.tx_succeeded && d == LCC {
        if e.startup_prime
            && p.generation == e.startup_prime_generation
            && (3..=64).contains(&e.output_length)
        {
            if let Some(data) = e.output.get(..e.output_length as usize) {
                let _ = copy_prefix(&mut p.last_forwarded, data);
            }
            p.last_forwarded_length = e.output_length;
            p.last_forwarded_valid = true;
            if !p.active {
                p.queue_off(c.frame_sequence);
            }
        } else if p.safe_off_pending
            && e.frame_id >= p.safe_off_after_frame_id
            && e.output_length == e.length
            && e.valid_output()
        {
            p.clear_off();
        }
    }
    let pending = &mut c.pending_service[d];
    if pending.valid && pending.frame_id == e.frame_id {
        pending.clear();
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_control_poll(
    core: Option<&mut Core>,
    limit: u8,
    out: Output<Poll>,
) -> u32 {
    let (Some(c), Some(out)) = (core, out) else {
        return INVALID;
    };
    if limit > 16 {
        return INVALID;
    }
    // Zeroing the caller's batch also initializes unused slots and padding.
    let poll = unsafe {
        out.as_mut_ptr().write_bytes(0, 1);
        out.assume_init_mut()
    };
    poll.lost = c.observation_lost;
    for slot in poll.records.iter_mut().take(limit as usize) {
        if c.observation_count == 0 {
            break;
        }
        *slot = c.observations[(c.observation_head % 32) as usize];
        c.observation_head = c.observation_head.wrapping_add(1) % 32;
        c.observation_count -= 1;
        poll.count += 1;
    }
    OK
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_control_generation(c: Option<&Core>) -> u32 {
    c.map_or(0, |c| c.plan().generation)
}
