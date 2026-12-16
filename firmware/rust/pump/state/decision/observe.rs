use super::*;

impl Runtime {
    pub(super) fn detect(&mut self, i: &Input<'_>, target: f32, after: u64) -> Option<u64> {
        let m = i.m;
        flow::coffee_pump_flow_handoff_observe(
            Some(&mut self.handoff),
            Some(&self.candidate.flow.settings),
            target,
            after,
            i.now,
            m.pressure_sequence,
            m.pressure_received_us,
            m.filtered_pressure_mbar,
            i.fresh,
            m.scale_valid != 0,
            m.scale_flow_valid != 0,
            m.scale_sequence,
            m.scale_received_us,
            m.reported_flow_cg_s,
            None,
        )
        .then_some(self.handoff.at)
    }

    pub(super) fn victoria(&mut self, i: &Input<'_>, r: &mut Result) {
        let p = &self.candidate;
        let allowed = p.preinfusion.enabled == 0 || p.preinfusion.phase == pre::BREW;
        let m = i.m;
        let ramp = if allowed {
            let at = if p.preinfusion.enabled != 0 {
                p.preinfusion.brew_start
            } else {
                i.shot.start_monotonic_us
            };
            self.detect(i, p.flow.target, at)
        } else {
            self.handoff = Detector::default();
            self.learner.reset(
                p.flow_revision,
                m.scale_generation,
                i.shot.shot_scale_epoch,
                Some(&self.prior),
                Some(&p.flow_settings),
            );
            None
        };
        let f = &self.candidate.flow;
        let previous = f.sequence;
        let control = f.controlled;
        let normal = allowed && m.auto_stop_pending == 0;
        self.regulate(i, ramp, normal);
        if normal {
            let f = &self.candidate.flow;
            let scale_new = m.scale_valid != 0
                && m.scale_sequence != 0
                && previous != m.scale_sequence
                && f.sequence == m.scale_sequence;
            self.observe(i, r, scale_new, f.controlled != control);
        }
    }

    pub(super) fn regulate(&mut self, i: &Input<'_>, ramp: Option<u64>, normal: bool) {
        let p = &mut self.candidate;
        let m = i.m;
        let mut drive = flow::regulate(
            &mut p.flow,
            &flow::Regulation {
                active: p.shot_active != 0,
                manual: p.active_override != 0,
                current: p.desired_percent,
                epoch: i.shot.scale_flow_epoch,
                now: i.now,
                m,
                pressure_fresh: i.fresh,
                model: Some(&self.model),
                ramp,
                acknowledged: (p.acknowledged_valid != 0).then_some(p.acknowledged_percent),
                normal,
            },
        );
        if p.shot_active != 0 && p.flow_enabled != 0 && p.flow.enabled == 0 && p.flow.limited == 0 {
            p.flow.status(flow::NEXT_SHOT);
        }
        if p.active_override != 0 {
            if p.flow.released != 0 {
                drive = p.active_override_percent.min(p.flow.ceiling);
                p.flow.output = drive as f32;
            } else if p.flow.limited == 0 || drive >= p.desired_percent {
                return;
            }
        }
        if drive != p.desired_percent {
            p.set_target(drive);
        }
    }

    pub(super) fn observe(
        &mut self,
        i: &Input<'_>,
        r: &mut Result,
        scale_new: bool,
        capture: bool,
    ) {
        let p = &mut self.candidate;
        let f = &mut p.flow;
        let m = i.m;
        let shot = i.shot;
        let staged = r.status.profile_active != 0;
        let onset = shot.has_cup_onset != 0 && shot.cup_onset_us != 0;
        let eligible = p.active_override == 0
            && self.manual == 0
            && p.flow_revision == p.flow_shot_revision
            && onset
            && p.acknowledged_valid != 0
            && f.invalidated == 0
            && self.model.valid();
        let pressure = flow::coffee_pump_flow_controller_learning_prediction_allowed(
            Some(f),
            eligible,
            m.pressure_received_us,
        ) && i.fresh
            && m.pressure_sequence != 0;
        let threshold = (self.model.ceiling() - 500).max(0);
        // Keep a barrier for every candidate delay through an OPV crossing
        // or a pressure-limited staged request.
        let excluded =
            (threshold > 0 && m.filtered_pressure_mbar >= threshold) || (staged && f.limited != 0);
        let free = if pressure {
            self.model.flow_at(p.acknowledged_percent as f32)
        } else {
            f32::NAN
        };
        learn::coffee_pump_flow_learner_record_prediction(
            Some(&mut self.learner),
            free,
            m.filtered_pressure_mbar,
            m.pressure_received_us,
            m.pressure_sequence,
            p.flow_revision,
            m.scale_generation,
            shot.shot_scale_epoch,
            pressure,
            f.ramp != 0,
            excluded,
        );
        if scale_new && onset {
            let valid = m.scale_flow_valid != 0
                && flow::fresh(m.scale_received_us, i.now)
                && f.qualified != 0
                && m.scale_received_us >= f.qualified_at
                && eligible;
            let minimum = shot.cup_onset_us.wrapping_add(5_000_000);
            let observed = m.reported_flow_cg_s as f32 / 100.0;
            if valid && !staged {
                learn::coffee_pump_flow_error_observe(
                    Some(&mut f.error),
                    Some(&self.learner),
                    Some(&self.model),
                    Some(&f.settings),
                    Some(&self.prior),
                    observed,
                    m.scale_received_us,
                    minimum,
                    threshold,
                );
            }
            learn::coffee_pump_flow_learner_update(
                Some(&mut self.learner),
                Some(&f.settings),
                observed,
                m.scale_received_us,
                minimum,
                threshold,
                self.model.flow_at(100.0),
                p.flow_revision,
                m.scale_generation,
                shot.shot_scale_epoch,
                m.scale_sequence,
                valid,
                p.active_override != 0,
            );
        }
        if !capture {
            return;
        }
        let d = &mut r.debug;
        d.decision_us = if staged { i.now } else { f.controlled };
        d.pressure_sequence = m.pressure_sequence;
        d.scale_sequence = m.scale_sequence;
        d.independent_observations = self.learner.candidate.independent;
        d.pressure_received_us = m.pressure_received_us;
        d.scale_received_us = m.scale_received_us;
        d.pressure_mbar = m.filtered_pressure_mbar;
        d.reported_flow_cg_s = m.reported_flow_cg_s;
        d.target_flow_g_s = if !staged {
            f.target
        } else if matches!(r.status.profile_pump as u32, profile::FLOW | profile::TIME) {
            r.status.profile_target
        } else {
            f32::NAN
        };
        d.predicted_flow_g_s = f.predicted;
        d.target_drive_percent = if staged { f.base } else { f.drive };
        d.observed_prediction_error_g_s = f.observed - f.predicted;
        d.desired_percent = p.desired_percent;
        d.acknowledged_percent = p.acknowledged_percent;
        d.flow_error_percent = f.correction;
        d.flags = u16::from(i.fresh)
            | u16::from(f.observed_valid != 0) << 1
            | u16::from(f.ramp != 0) << 2
            | u16::from(f.limited != 0) << 3
            | u16::from(pressure && !excluded) << 5
            | u16::from(p.acknowledged_valid != 0) << 7;
        r.debug_valid = 1;
    }
}
