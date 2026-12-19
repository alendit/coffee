//! A stage supplies its own target even during pressure backoff.
//! Calculate it first, then apply the same guard as the Victoria policy.
use super::*;
use profile::{ADVANCE, FLOW, HOLD, OFF, PRESSURE, STAGE_TIME, Stage, TIME};
use stages::{Decision, Observation, SHOT_TIME, seconds, tracking};
use tracking::Forecast;

impl Result {
    fn stage(
        &mut self,
        stream: &Program,
        p: &Profile,
        stage: &Stage,
        o: &Observation,
        d: &Decision,
    ) {
        self.flow_valid = 1;
        let s = &mut self.status;
        s.profile_active = 1;
        s.profile_stage = d.stage;
        s.profile_pump = stage.pump as u8;
        s.profile_target = d.target;
        s.profile_goal_g = if stage.pump == TIME {
            stage.end
        } else {
            f32::NAN
        };
        s.profile_fraction = f32::NAN;
        s.profile_inlet_ml_s = o.water;
        let exit = &stage.exits[0];
        if stage.pump != TIME && stage.curve != HOLD && stage.span > 0.0 {
            s.profile_fraction = p.value(o, stage.axis, 0) / stage.span;
        } else if stage.count == 1 && exit.action == ADVANCE && exit.comparator == 0 {
            let span = exit.value
                - if exit.axis == SHOT_TIME {
                    seconds(p.shot, p.start)
                } else {
                    0.0
                };
            if span > 0.0 && matches!(exit.axis, SHOT_TIME | STAGE_TIME) {
                s.profile_fraction = seconds(p.start, o.now) / span;
            }
        }
        s.profile_temperature_c = stage.temperature;
        s.profile_water_ml = p.water;
        s.profile_exit = d.action;
        s.profile_exit_stage = d.from;
        s.profile_exit_rule = d.rule;
        s.profile_global_exit = d.global;
        s.profile_path_unavailable = p.unavailable;
        if d.exited != 0 || self.started != 0 {
            let t = &mut self.trace;
            t.stage = if d.exited != 0 { d.from } else { d.stage };
            if let Some(previous) = stream.stages.get(t.stage as usize) {
                t.pump = previous.pump as u8;
            }
            t.reason = if d.exited == 0 {
                1
            } else if d.global != 0 {
                3
            } else {
                2
            };
            t.rule = d.rule;
            t.action = d.action;
            t.target = if d.exited != 0 { d.prior } else { d.target };
            t.water_ml = p.water;
        }
    }
}

impl Runtime {
    fn observation(&self, i: &Input<'_>, pressure: f32) -> Observation {
        let c = &self.candidate;
        let m = i.m;
        let shot = i.shot;
        let scale = m.scale_valid != 0 && flow::fresh(m.scale_received_us, i.now);
        let settings = &c.flow.settings;
        let drive = if c.acknowledged_valid != 0 {
            c.acknowledged_percent as f32
        } else {
            f32::NAN
        };
        let sampled = if i.fresh && m.pressure_received_us >= shot.start_monotonic_us {
            m.pressure_received_us
        } else {
            0
        };
        let water = if sampled == 0 {
            f32::NAN
        } else if self.next_profile.off != 0 || drive == 0.0 {
            0.0
        } else {
            crate::pump::coffee_pump_flow_model_predict(
                Some(&self.model),
                drive,
                pressure,
                settings.exponent,
                settings.coefficient,
            )
        };
        Observation {
            now: i.now,
            sampled,
            pressure: pressure / 1000.0,
            water,
            drive,
            flow: if scale && m.scale_flow_valid != 0 {
                m.reported_flow_cg_s as f32 / 100.0
            } else {
                f32::NAN
            },
            weight: if scale && shot.scale_eligible != 0 && shot.has_last_weight_delta != 0 {
                shot.last_weight_delta_cg as f32 / 100.0
            } else {
                f32::NAN
            },
        }
    }

    fn samples(&mut self, i: &Input<'_>, steady: bool, target: f32) -> (bool, Option<u64>) {
        let m = i.m;
        let epoch = i.shot.scale_flow_epoch;
        let f = &mut self.candidate.flow;
        let current = m.scale_valid != 0
            && m.scale_flow_epoch != 0
            && m.scale_flow_epoch == epoch
            && i.shot.scale_eligible != 0
            && flow::fresh(m.scale_received_us, i.now);
        let changed = f.seen != 0 && (m.scale_generation != f.generation || epoch != f.epoch);
        if !steady || changed || !current {
            self.handoff = Detector::default();
            flow::coffee_pump_flow_reset_qualification(f);
        }
        let new = flow::coffee_pump_flow_observe_scale(
            f,
            &mut self.next_profile.scale_at,
            epoch,
            m.scale_flow_epoch,
            current,
            m.scale_flow_valid != 0,
            m.scale_generation,
            m.scale_sequence,
            m.scale_received_us,
            m.reported_flow_cg_s,
            i.now,
        );
        let ramp = if steady && current {
            self.detect(i, target, self.next_profile.start)
        } else {
            None
        };
        (new, ramp)
    }

    fn shadow(&self, forecast: &Forecast, d: &mut PumpDebug) {
        let p = &self.next_profile;
        let Some(stage) = self.program.stages.get(p.stage as usize) else {
            return;
        };
        let settings = &self.candidate.flow.settings;
        d.flags |= 1 << 8;
        d.stage = p.stage;
        d.profile_pump = stage.pump as u8;
        d.forecast_bar = forecast.pressure;
        d.preview_bar = forecast.target;
        d.shadow_drive_percent = f32::NAN;
        if forecast.ramp != 0 {
            d.flags |= 1 << 9;
            d.shadow_drive_percent = tracking::coffee_profile_shadow_drive(
                stage,
                &self.model,
                settings.exponent,
                settings.coefficient,
                forecast,
                d.pressure_mbar as f32,
            );
        }
    }

    #[inline(never)]
    pub(super) fn staged(&mut self, i: &Input<'_>, r: &mut Result) {
        let m = i.m;
        let pressure = if i.fresh {
            m.filtered_pressure_mbar as f32
        } else {
            f32::NAN
        };
        let o = self.observation(i, pressure);
        let p = &mut self.next_profile;
        let c = &mut self.candidate;
        let settings = &mut c.flow.settings;
        let d = stages::advance(
            &self.program,
            p,
            &o,
            i.shot.start_monotonic_us,
            &self.model,
            pressure,
            settings.exponent,
            settings.coefficient,
        );
        let Some(stage) = self.program.stages.get(d.stage as usize) else {
            return;
        };
        r.stage(&self.program, p, stage, &o, &d);
        if p.terminal != 0 || m.auto_stop_pending != 0 {
            return;
        }
        let kind = stage.pump;
        settings.max_pressure = c.flow_settings.max_pressure;
        if matches!(kind, FLOW | TIME) && stage.limited != 0 {
            settings.max_pressure = settings
                .max_pressure
                .min(nearest(stage.limit * 1000.0) as u16);
        }
        let previous = c.desired_percent;
        let mut forecast = Forecast::default();
        tracking::forecast(p, stage, &o, m.pressure_received_us, &mut forecast);
        if c.active_override == 0 {
            let requested = tracking::coffee_profile_drive(
                stage,
                p,
                &o,
                m.pressure_received_us,
                pressure,
                c.desired_percent,
                &self.model,
                settings.exponent,
                settings.coefficient,
                d.target,
                &forecast,
            );
            c.desired_percent = nearest(requested).min(100) as u8;
        }
        c.flow.base = c.desired_percent as f32;
        c.flow.output = c.flow.base;
        c.flow.previous_drive = c.desired_percent;
        let guard = kind != OFF;
        let steady = guard
            && c.desired_percent > 0
            && (stage.curve == HOLD || p.value(&o, stage.axis, 0) >= stage.span);
        let generation = c.desired_generation;
        let (new, ramp) = self.samples(i, steady, if kind == TIME { d.target } else { f32::NAN });
        if guard {
            self.regulate(i, ramp, false);
        }
        let c = &mut self.candidate;
        let f = &mut c.flow;
        let valid = ramp.is_some() && m.scale_flow_valid != 0 && f.invalidated == 0;
        flow::coffee_pump_flow_controller_learning_flow_observe(
            Some(f),
            valid,
            m.scale_sequence,
            m.scale_received_us,
            m.reported_flow_cg_s,
            i.now,
        );
        if kind == PRESSURE && c.active_override == 0 && (c.desired_percent as f32) < f.base {
            self.next_profile.drive = c.desired_percent as f32;
        }
        f.predicted = o.water;
        f.sampled = o.sampled;
        if guard && o.water.is_finite() {
            f.state = flow::TRACKING.0;
        }
        if previous != c.desired_percent && generation == c.desired_generation {
            next(&mut c.desired_generation);
        }
        r.status.profile_pump_on = (guard && c.desired_percent > 0) as u8;
        let decision = i.fresh && m.pressure_sequence != 0 && m.pressure_sequence != f.pressure_seq;
        if decision {
            f.pressure_seq = m.pressure_sequence;
        }
        self.observe(i, r, new, decision && self.debug_slot >= 0);
        if r.debug_valid != 0 {
            self.shadow(&forecast, &mut r.debug);
        }
    }
}
