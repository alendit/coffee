use super::*;

pub(super) fn preheat_timer_allowed(timer_state: u8) -> bool {
    timer_state != MACHINE_TIMER_OFF && input::timer_idle(timer_state)
}

impl Runtime {
    pub(super) fn preheat_observe_power_epoch(&mut self, input: &Signals, snapshot: &Snapshot) {
        if snapshot.machine_powered_at_us == 0 {
            self.preheat_maintenance_until_us = 0;
            self.preheat_power_epoch_seen = false;
            self.preheat_cold_sample_pending = false;
            self.preheat_cold_epoch_eligible = false;
            self.preheat_warmup_stage = Warmup::Hold;
            return;
        }
        if !self.preheat_power_epoch_seen
            || self.preheat_power_epoch_us != snapshot.machine_powered_at_us
        {
            self.preheat_maintenance_until_us = 0;
            self.preheat_power_epoch_us = snapshot.machine_powered_at_us;
            self.preheat_power_epoch_seen = true;
            self.preheat_cold_sample_pending = true;
            self.preheat_cold_epoch_eligible = false;
            self.preheat_warmup_stage = Warmup::Undecided;
        }
        if self.status.configured == 0
            || !self.preheat_cold_sample_pending
            || input.sensor_rx_us == 0
            || input.sensor_rx_us < snapshot.machine_powered_at_us
            || input.sensor_rx_us > input.now_us
            || (input.now_us - input.sensor_rx_us) > THERMAL_MAX_INPUT_AGE_US
            || !input.sensor_temperature_c.is_finite()
        {
            return;
        }
        self.preheat_cold_sample_pending = false;
        self.preheat_cold_epoch_eligible = (input.sensor_temperature_c - self.config.e_c) < 60.0;
        if !self.preheat_cold_epoch_eligible {
            self.preheat_warmup_stage = Warmup::Hold;
        }
    }

    pub(super) fn preheat_pid_step(
        &mut self,
        config: &Gains,
        input: &Signals,
        derivative_filter_s: f32,
        demand: &mut f32,
    ) -> i32 {
        let started_us = io::now();
        let result = steam_pid_step_filtered(
            &mut self.preheat_pid,
            config,
            input.sensor_rx_us,
            input.sensor_temperature_c,
            derivative_filter_s,
            demand,
        );
        let ended_us = io::now();
        let duration = ended_us.saturating_sub(started_us);

        self.status.last_step_us = duration;
        if duration > self.status.max_step_us {
            self.status.max_step_us = duration;
        }
        self.status.steps = self.status.steps.wrapping_add(1);
        if duration > 100000 {
            self.status.step_overruns = self.status.step_overruns.wrapping_add(1);
        }
        self.changed();
        result
    }

    pub(super) fn run_preheat_temperature_control(
        &mut self,
        input: &Signals,
        snapshot: &Snapshot,
        epoch: u32,
    ) -> bool {
        if input.timer_known == 0 || !preheat_timer_allowed(input.timer_state) {
            self.release_output("preheat_input_unsafe", Phase::Blocked);
            self.idle_ready = false;
            return false;
        }
        let mut reference_c = self.config.target_temperature_c;
        if snapshot.selected_recipe_valid != 0
            && snapshot.selected_recipe_target_temperature_c.is_finite()
            && snapshot.selected_recipe_target_temperature_c > 0.0
        {
            reference_c = snapshot.selected_recipe_target_temperature_c;
        }
        let target_c = (reference_c - 1.0) + self.config.e_c;
        let warmup_target_c = 120.0 + self.config.e_c;
        if !target_c.is_finite()
            || target_c < 0.0
            || target_c > 150.0
            || !warmup_target_c.is_finite()
            || warmup_target_c > 150.0
        {
            if self.claimed && self.status.control_mode == 3 {
                self.release_heater_output_only("preheat_target_out_of_range");
            }

            self.status.preheat_target_temperature_c = 0.0;
            self.status.preheat_pid_demand = 0.0;
            self.changed();
            self.set_reason("preheat_target_out_of_range", Phase::Blocked);
            return false;
        }
        let mut config = self.preheat_config;
        config.target = target_c;
        if self.preheat_warmup_stage == Warmup::Hold
            && self.status.control_mode == 3
            && (self.status.preheat_target_temperature_c - target_c).abs() > 0.01
        {
            reset(&mut self.preheat_pid);
            self.last_control_sample_rx_us = 0;
        }
        if self.status.control_mode != 3 {
            if self.claimed || self.shot_active {
                self.release_output("preheat_mode", Phase::WaitStart);
            }
            reset(&mut self.preheat_pid);
            self.last_control_sample_rx_us = 0;
            self.window_start_us = input.now_us;
        }
        if self.preheat_warmup_stage == Warmup::Undecided && self.preheat_cold_sample_pending {
            if self.claimed || self.status.control_mode == 3 {
                self.release_heater_output_only("preheat_waiting_power_epoch_sample");
            } else {
                self.set_reason("preheat_waiting_power_epoch_sample", Phase::WaitStart);
            }
            return true;
        }
        if self.preheat_warmup_stage == Warmup::Undecided {
            if !self.preheat_power_epoch_seen
                || !self.preheat_cold_epoch_eligible
                || (input.sensor_temperature_c - self.config.e_c) >= 60.0
            {
                self.preheat_warmup_stage = Warmup::Hold;
            } else {
                thermal_model_select_parameters(
                    &mut self.thermal_model,
                    &snapshot.temperature_learning,
                );
                self.preheat_warmup_stage = Warmup::Heating;
                reset(&mut self.preheat_pid);
            }
        }
        if !self.claimed {
            self.set_reason("preheat_claim_pending", Phase::ClaimPending);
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
        let mut demand: f32 = 0.0;
        let mut effective_target_c = target_c;
        let mut effective_reason = "preheat_controlling";
        let mut hold_primed = false;
        let mut warmup_control = self.preheat_warmup_stage == Warmup::Heating
            || self.preheat_warmup_stage == Warmup::Coasting;
        if warmup_control {
            effective_target_c = warmup_target_c;
            effective_reason = if self.preheat_warmup_stage == Warmup::Heating {
                "preheat_warmup_heating"
            } else {
                "preheat_warmup_coasting"
            };
            if input.sensor_rx_us <= self.last_control_sample_rx_us {
                demand = self.applied_duty();
            } else {
                let forecast = coast(&self.thermal_model, input.now_us, None);
                let forecast_valid = forecast.is_some();
                let coast_peak_c = forecast.unwrap_or(f32::NAN);
                if self.preheat_warmup_stage == Warmup::Heating {
                    if input.sensor_temperature_c >= warmup_target_c
                        || forecast_valid && coast_peak_c >= warmup_target_c
                    {
                        self.preheat_warmup_stage = Warmup::Coasting;
                        effective_reason = "preheat_warmup_coasting";
                    } else if forecast_valid {
                        demand = 1.0;
                    }
                }
                if self.preheat_warmup_stage == Warmup::Coasting {
                    demand = 0.0;
                    let mut tracked_demand: f32 = 0.0;
                    let cooling_filter_s = if forecast_valid {
                        (self.thermal_model.heater_tau as f32) / 1000000.0
                    } else {
                        2.0
                    };
                    let tracked = self.preheat_pid_step(
                        &config,
                        input,
                        cooling_filter_s,
                        &mut tracked_demand,
                    );
                    let cooling_c_s = if tracked == 0 {
                        self.preheat_pid.filtered_derivative.max(0.0)
                    } else {
                        0.0
                    };
                    let heater_response_s = ((self.thermal_model.heater_delay as f32)
                        + (self.thermal_model.heater_tau as f32))
                        / 1000000.0;
                    if tracked == 0
                        && forecast_valid
                        && (coast_peak_c - (cooling_c_s * heater_response_s)) <= target_c
                    {
                        demand = (self.thermal_model.heater_lag
                            + (cooling_c_s / self.thermal_model.gain))
                            .clamp(0.0, 1.0);
                        self.preheat_maintenance_until_us = (input.sensor_rx_us
                            + (self.thermal_model.heater_delay as u64))
                            + (self.thermal_model.heater_tau as u64);
                        if config.ki > 0.0 {
                            self.preheat_pid.integral = demand / config.ki;
                        }
                        self.preheat_warmup_stage = Warmup::Hold;
                        self.last_control_sample_rx_us = input.sensor_rx_us;
                        hold_primed = true;
                        warmup_control = false;
                        effective_target_c = target_c;
                        effective_reason = "preheat_controlling";
                    } else if tracked != 0 {
                        reset(&mut self.preheat_pid);
                    }
                }
                if warmup_control {
                    self.last_control_sample_rx_us = input.sensor_rx_us;
                }
            }
        }
        if !warmup_control && !hold_primed {
            // The PID advances once per new sensor sample. In between, the
            // UART owner keeps switching at the existing window phase.
            if input.sensor_rx_us <= self.last_control_sample_rx_us {
                demand = self.applied_duty();
            } else {
                if self.last_control_sample_rx_us != 0
                    && (input.sensor_rx_us - self.last_control_sample_rx_us) > CONTROL_MAX_GAP_US
                {
                    reset(&mut self.preheat_pid);
                }
                if self.preheat_pid.initialized == 0 {
                    self.preheat_maintenance_until_us = 0;
                }
                let maintaining = input.sensor_rx_us < self.preheat_maintenance_until_us;
                if maintaining {
                    config.target = input.sensor_temperature_c;
                }
                let result = self.preheat_pid_step(&config, input, 2.0, &mut demand);
                if maintaining {
                    demand = (self.last_heater_on_us as f32) / (WINDOW_US as f32);
                }
                self.last_control_sample_rx_us = input.sensor_rx_us;
                if result != 0 || !demand.is_finite() || demand < 0.0 || demand > 1.0 {
                    reset(&mut self.preheat_pid);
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
                    self.status.control_mode = 3;
                    self.status.preheat_target_temperature_c = target_c;
                    self.status.preheat_pid_demand = 0.0;
                    self.changed();
                    self.set_reason("preheat_pid_recovered", Phase::Controlling);
                    return self.renew_heater_owner_if_due(input.now_us, epoch);
                }
            }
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
        self.thermal_model.previous_demand = demand;
        self.thermal_model.previous_duty = demand;
        self.thermal_model.previous_valid = 1;
        if !(self.renew_heater_owner_if_due(input.now_us, epoch)) {
            return false;
        }

        self.status.armed = u8::from(self.armed);
        self.status.engaged = 1;
        self.status.phase = Phase::Controlling as u8;
        self.status.control_mode = 3;
        self.status.preheat_target_temperature_c = effective_target_c;
        self.status.preheat_pid_demand = demand;
        self.status.steam_pid_demand = 0.0;
        copy_text(&mut self.status.reason, effective_reason);
        self.changed();
        true
    }
}
