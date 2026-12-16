use super::*;

impl State {
    fn restore_calibration(&mut self) {
        self.frequency_valid = self.calibrated() as u8;
        self.frequency_hz = if self.frequency_valid != 0 {
            self.startup_calibration_frequency_hz
        } else {
            0
        };
        self.calibration_ready = self.frequency_valid;
    }

    pub(super) fn begin(&mut self, r: &Request) -> bool {
        if self.brew_flush_override != 0
            || r.revision == 0
            || r.percent > 100
            || !valid(&r.shot_id)
            || !valid(&r.recipe_id)
        {
            return false;
        }
        let pre = r.active != 0;
        let mut preinfusion = if pre {
            let mut slot = MaybeUninit::uninit();
            let Some(controller) = Preinfusion::begin(
                &mut slot,
                true,
                r.start_percent,
                r.threshold,
                r.bloom,
                r.at,
                r.pressurized,
                r.abort_seconds,
            ) else {
                return false;
            };
            *controller
        } else {
            Preinfusion::default()
        };
        let idle =
            self.idle_request_valid != 0 && self.desired_valid != 0 && self.desired_percent <= 100;
        let target = self.desired_percent;
        let manual = idle && self.flow_enabled == 0 && !pre;
        let base = if idle && self.flow_enabled != 0 && !pre {
            target
        } else {
            r.percent as u8
        };
        self.shot_active = 1;
        self.flow_shot_revision = self.flow_revision;
        self.shot_id = r.shot_id;
        self.shot_recipe_percent = r.percent as u8;
        self.restore_calibration();
        self.active_override = manual as u8;
        self.active_override_percent = if manual { target } else { 0 };
        self.clear_pending();
        self.idle_request_valid = 0;
        self.idle_apply_pending = 0;
        self.flow
            .begin(Some(&self.flow_settings), r.grams, r.seconds, base);
        if manual {
            self.flow.manual(target);
        }
        self.reset_once = 0;
        self.set_target(if pre {
            r.start_percent
        } else if idle {
            target
        } else {
            self.shot_recipe_percent
        });
        if pre {
            preinfusion.generation = self.desired_generation;
        }
        self.preinfusion = preinfusion;
        next(&mut self.idle_generation);
        true
    }

    pub(super) fn bloom(&mut self, r: &Request) -> bool {
        if self.shot_active == 0
            || self.preinfusion.enabled == 0
            || !pre::coffee_preinfusion_observe(
                Some(&mut self.preinfusion),
                true,
                r.at,
                r.pressure_valid != 0,
                r.pressure_fresh != 0,
                r.pressure,
                r.bloom,
                r.pressurized,
            )
        {
            return false;
        }
        let target = match self.preinfusion.phase {
            pre::BLOOM | pre::FAILED => 0,
            pre::BREW if self.active_override == 0 => {
                if self.flow.limited == 0 {
                    self.flow.output = self.shot_recipe_percent as f32;
                }
                self.shot_recipe_percent
            }
            _ => self.desired_percent,
        };
        if target != self.desired_percent {
            self.set_target(target);
        }
        true
    }

    pub(super) fn bloom_drive(&mut self, percent: u32) -> bool {
        if self.shot_active == 0
            || self.preinfusion.enabled == 0
            || self.preinfusion.phase != pre::PRESSURIZED
            || percent > 100
        {
            return false;
        }
        if self.desired_percent != percent as u8 {
            self.set_target(percent as u8);
        }
        true
    }

    pub(super) fn end(&mut self, id: &Id, percent: u32) -> bool {
        if self.shot_active == 0 || self.shot_id != *id || percent > 100 {
            return false;
        }
        self.shot_active = 0;
        self.active_override = 0;
        self.active_override_percent = 0;
        self.idle_request_valid = 0;
        self.idle_apply_pending = 1;
        self.shot_id[0] = 0;
        self.preinfusion = Preinfusion::default();
        self.restore_calibration();
        self.flow.initialize();
        self.flow.status(if self.flow_enabled != 0 {
            flow::WAIT_SHOT
        } else {
            flow::DISABLED
        });
        self.reset_once = 0;
        self.set_target(if self.steam_mode != 0 {
            DEFAULT
        } else {
            percent as u8
        });
        next(&mut self.idle_generation);
        true
    }

    pub(super) fn configure(&mut self, v: &Settings, expected: u32) -> bool {
        if !v.valid() || self.flow_revision != expected || expected >= 0x7fff_fffe {
            return false;
        }
        self.flow_settings = *v;
        self.flow_enabled = v.enabled;
        self.flow_delay_ms = v.delay;
        self.flow_revision += 1;
        if self.shot_active == 0 {
            self.flow.status(if v.enabled != 0 {
                flow::WAIT_SHOT
            } else {
                flow::DISABLED
            });
        } else if v.enabled == 0 {
            let automated = self.flow.enabled != 0;
            self.flow.disable();
            if automated
                && self.active_override == 0
                && self.desired_percent != self.shot_recipe_percent
            {
                self.set_target(self.shot_recipe_percent);
            }
        } else if self.flow.enabled == 0 {
            self.flow.status(flow::NEXT_SHOT);
        }
        true
    }

    pub(super) fn promote(&mut self, id: &Id, expected: u32, shot: u32, v: &Learning) -> bool {
        if !valid(id)
            || !v.valid()
            || self.flow_revision != expected
            || self.flow_shot_revision != shot
            || (self.shot_active != 0 && self.shot_id == *id)
        {
            return false;
        }
        self.flow_settings.exponent = v.exponent;
        self.flow_settings.coefficient = v.coefficient;
        self.flow_settings.delay = v.delay;
        self.flow_delay_ms = v.delay;
        true
    }
}

// Check the ten calibration points and the learning evidence before the
// publisher takes the lock. A disabled model may have either curve missing.
#[unsafe(no_mangle)]
pub(super) extern "C" fn coffee_pump_calibration_valid(
    settings: Option<&Settings>,
    model: Option<&crate::pump::Model>,
    learning: Option<&Learning>,
) -> bool {
    let Some(s) = settings else {
        return false;
    };
    if let Some(prior) = learning {
        if !prior.valid()
            || (prior.exponent - s.exponent).abs() > 0.0001
            || (prior.coefficient - s.coefficient).abs() > 0.0001
            || prior.delay != s.delay
        {
            return false;
        }
    }
    model.is_none_or(|m| {
        m.flow_valid <= 1
            && m.pressure_valid <= 1
            && m.flow.iter().all(|v| *v <= 2000)
            && m.pressure.iter().all(|v| *v <= 12000)
    })
}

// The immutable inputs are borrowed by the caller through validation and
// publication. Recheck the live revision and publish all changes together.
#[unsafe(no_mangle)]
pub(super) extern "C" fn coffee_pump_configure(
    state: &mut State,
    calibration: &mut crate::pump::Model,
    prior: &mut Learning,
    revision: &mut u32,
    expected: u32,
    settings: &Settings,
    model: Option<&crate::pump::Model>,
    learning: Option<&Learning>,
    notify: &mut bool,
) -> bool {
    let old = state.flow_settings;
    let generation = state.desired_generation;
    if !state.configure(settings, expected) {
        return false;
    }
    if let Some(m) = model {
        *calibration = *m;
    }
    if let Some(l) = learning {
        *prior = *l;
    } else {
        prior.revise(&old, settings);
    }
    *revision = state.flow_revision;
    *notify = generation != state.desired_generation;
    true
}
