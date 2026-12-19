use super::*;

impl Runtime {
    pub(super) fn run_steam_temperature_control(&mut self, input: &Signals, epoch: u32) -> bool {
        if !input::coffee_brew_steam_input_safe(Some(input)) {
            self.release_output("steam_input_unsafe", Phase::Blocked);
            self.idle_ready = false;
            return false;
        }
        if self.status.control_mode != 2 {
            if self.claimed || self.shot_active {
                self.release_output("steam_mode", Phase::WaitStart);
            }
            reset(&mut self.steam_pid);
            self.last_control_sample_rx_us = 0;
            self.window_start_us = input.now_us;
        }
        if !self.claimed {
            self.set_reason("steam_claim_pending", Phase::ClaimPending);
            if !current(epoch) {
                self.stop_runtime("session_revoked", Phase::Disarmed);
                return false;
            }
            let bridge_start_us = io::now();
            let claimed = io::claim(&self.arm_session, OWNER_ID, epoch);
            self.record_bridge_call(bridge_start_us);
            if !claimed {
                self.heater_output_failed("heater_claim_failed", epoch);
                return false;
            }
            self.claimed = true;
            self.window_start_us = input.now_us;
            self.last_renew_us = input.now_us;
        }
        if !current(epoch) {
            self.stop_runtime("session_revoked", Phase::Disarmed);
            return false;
        }
        if input.sensor_rx_us == self.last_control_sample_rx_us {
            return self.renew_heater_owner_if_due(input.now_us, epoch);
        }
        if self.last_control_sample_rx_us != 0
            && input.sensor_rx_us < self.last_control_sample_rx_us
        {
            return self.renew_heater_owner_if_due(input.now_us, epoch);
        }
        if self.last_control_sample_rx_us != 0
            && (input.sensor_rx_us - self.last_control_sample_rx_us) > CONTROL_MAX_GAP_US
        {
            reset(&mut self.steam_pid);
        }
        let step_start = io::now();
        let mut demand: f32 = 0.0;
        let result = steam_pid_step_filtered(
            &mut self.steam_pid,
            &self.steam_config,
            input.sensor_rx_us,
            input.sensor_temperature_c,
            2.0,
            &mut demand,
        );
        let step_end = io::now();
        let duration = step_end.saturating_sub(step_start);
        self.last_control_sample_rx_us = input.sensor_rx_us;

        self.status.last_step_us = duration;
        if duration > self.status.max_step_us {
            self.status.max_step_us = duration;
        }
        self.status.steps = self.status.steps.wrapping_add(1);
        if duration > 100000 {
            self.status.step_overruns = self.status.step_overruns.wrapping_add(1);
        }
        self.changed();
        if result != 0 || !demand.is_finite() || demand < 0.0 || demand > 1.0 {
            reset(&mut self.steam_pid);
            let safe_output = Output::default();
            self.update_demand(&safe_output);
            if !self.have_heater_program || self.last_heater_on_us != 0 {
                let bridge_start_us = io::now();
                let programmed = io::program(
                    &self.arm_session,
                    OWNER_ID,
                    epoch,
                    self.window_start_us,
                    WINDOW_US as u32,
                    0,
                );
                self.record_bridge_call(bridge_start_us);
                if !programmed {
                    self.heater_output_failed("heater_program_failed", epoch);
                    return false;
                }
            }
            self.have_heater_program = true;
            self.last_heater_on_us = 0;
            self.thermal_model.previous_demand = THERMAL_IDLE_DUTY;
            self.thermal_model.previous_duty = 0.0;
            self.thermal_model.previous_valid = 1;

            self.status.armed = u8::from(self.armed);
            self.status.engaged = u8::from(self.claimed);
            self.status.control_mode = 2;
            self.status.steam_pid_demand = 0.0;
            self.changed();
            self.set_reason("steam_pid_recovered", Phase::Controlling);
            return self.renew_heater_owner_if_due(input.now_us, epoch);
        }
        let output = Output {
            pid_demand: demand,
            total_demand: demand,
            ..Output::default()
        };
        self.update_demand(&output);
        let on_us = duty_on_duration_us(demand);
        if !self.have_heater_program || on_us != self.last_heater_on_us {
            let bridge_start_us = io::now();
            let programmed = io::program(
                &self.arm_session,
                OWNER_ID,
                epoch,
                self.window_start_us,
                WINDOW_US as u32,
                on_us,
            );
            self.record_bridge_call(bridge_start_us);
            if !programmed {
                self.heater_output_failed("heater_program_failed", epoch);
                return false;
            }
            self.last_heater_on_us = on_us;
            self.have_heater_program = true;
        }
        if !(self.renew_heater_owner_if_due(input.now_us, epoch)) {
            return false;
        }

        self.status.armed = u8::from(self.armed);
        self.status.engaged = 1;
        self.status.phase = Phase::Controlling as u8;
        self.status.control_mode = 2;
        self.status.steam_pid_demand = demand;
        copy_text(&mut self.status.reason, "steam_controlling");
        self.changed();
        true
    }

    pub(super) fn output_stop_step(&mut self, stop: &mut StopInput) -> bool {
        if self.status.output_stop_state != 1 {
            return false;
        }

        let mut scale = Scale::EMPTY;
        let mut now: u64 = 0;
        for _ in 0..2 {
            if self.output_stop.threshold_reached {
                break;
            }
            if !self.shot_active
                || !io::stop_input_snapshot(self.output_stop.run_generation, stop)
                || !io::ble_output_stop_snapshot(&mut scale)
            {
                return false;
            }
            now = io::now();
            if stop.ready != 0 && stop.lifecycle_epoch != self.output_stop.lifecycle_epoch
                || scale.selected != 0
                    && (scale.address_type != self.output_stop.scale.address_type
                        || scale.address != self.output_stop.scale.address)
            {
                self.status.output_stop_state = 4;
                self.changed();
                crate::wake_adapter::control();
                return false;
            }
            let mut valid = stop.ready != 0
                && stop.lifecycle_epoch == self.output_stop.lifecycle_epoch
                && text(&stop.shot_live.shot_id) == text(&self.status.output_stop_shot_id)
                && stop.shot_live.phase == SHOT_LIVE_MACHINE;
            let input = &mut stop.brew_input;
            input.now_us = now;
            valid = valid
                && input.gicar_known != 0
                && input.lcc_known != 0
                && input.timer_known != 0
                && input.timer_state == MACHINE_TIMER_SHOT
                && input::fresh(input.now_us, input.last_gicar_rx_us)
                && input::fresh(input.now_us, input.last_lcc_rx_us)
                && input::fresh(input.now_us, input.brew_button_rx_us)
                && input.brew_button == 0
                && scale.selected != 0
                && scale.connected != 0
                && scale.sample_valid != 0
                && scale.sample_received_us != 0
                && scale.sample_received_us <= now
                && (now - scale.sample_received_us) <= MAX_INPUT_AGE_US
                && scale.address_type == self.output_stop.scale.address_type
                && scale.address == self.output_stop.scale.address;
            let consumed_matches = valid
                && stop.scale_sample_valid != 0
                && stop.scale_generation == scale.sample_generation
                && stop.scale_address_type == scale.address_type
                && stop.scale_address == scale.address
                && stop.scale_received_us != 0
                && stop.scale_received_us <= now
                && (now - stop.scale_received_us) <= MAX_INPUT_AGE_US;
            let mut decision = Decision::default();
            output_stop_calculate(
                stop.target_valid != 0,
                stop.target_output_g,
                stop.shot_live.has_last_weight_delta != 0,
                stop.shot_live.last_weight_delta_cg,
                stop.shot_reported_flow_cg_s,
                consumed_matches,
                self.output_stop.runout_cg,
                self.output_stop.delay_ms,
                self.output_stop.learned_correction_cg,
                &mut decision,
            );
            valid = valid
                && decision.target_valid != 0
                && decision.target_cg == self.output_stop.target_cg
                && (stop.shot_live.has_last_weight_delta == 0 || consumed_matches);
            if !valid {
                return false;
            }
            let output_changed = self.status.output_stop_output_cg != decision.output_cg
                || self.status.output_stop_predicted_mcg
                    != (if decision.prediction_valid != 0 {
                        decision.predicted_mcg
                    } else {
                        -1
                    })
                || self.status.output_stop_flow_cg_s != decision.flow_cg_s;

            self.status.output_stop_output_cg = decision.output_cg;
            self.status.output_stop_predicted_mcg = if decision.prediction_valid != 0 {
                decision.predicted_mcg
            } else {
                -1
            };
            self.status.output_stop_flow_cg_s = decision.flow_cg_s;
            self.changed();
            if output_changed {
                crate::wake_adapter::control();
            }
            if stop.shot_live.scale_eligible == 0 || decision.threshold_crossed == 0 {
                return false;
            }
        }
        if !self.output_stop.threshold_reached {
            self.output_stop.threshold_reached = true;

            self.status.output_stop_decision_us = now;
            self.status.output_stop_scale_generation = stop.scale_generation;
            self.status.output_stop_scale_sequence = stop.scale_sequence;
            self.status.output_stop_scale_received_us = stop.scale_received_us;
            self.changed();
        }
        let result = self.weight_stop(
            &{ self.status.output_stop_shot_id },
            self.output_stop.run_generation,
            self.output_stop.lifecycle_epoch,
        );
        if result != 0 {
            return result == WEIGHT_STOP_PATH_REFUSED;
        }

        self.status.output_stop_state = 2;
        self.changed();
        crate::wake_adapter::control();
        true
    }
}
