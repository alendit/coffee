use super::*;

impl Runtime {
    pub(super) fn retry_recorder_terminal(&mut self) -> bool {
        if !self.recorder_terminal_pending {
            return true;
        }
        if !(io::brew_lifecycle(
            self.recorder_terminal_kind,
            self.recorder_terminal_at_us,
            self.recorder_terminal_status,
            self.recorder_terminal_close_reason,
            Some(&self.recorder_terminal_reason),
        )) {
            return false;
        }
        self.recorder_terminal_pending = false;
        self.recorder_terminal_kind = 0;
        self.recorder_terminal_status = 0;
        self.recorder_terminal_close_reason = 0;
        self.recorder_terminal_at_us = 0;
        true
    }

    pub(super) fn reset_brew_demand(&mut self) {
        reset(&mut self.pid);
        self.last_pid_demand = 0.0;
        let zero = Output::default();
        self.update_demand(&zero);
    }

    pub(super) fn release_heater_output_only(&mut self, reason: &'static str) {
        self.preheat_warmup_consume();
        if self.claimed {
            let bridge_start_us = io::now();
            io::release(&self.arm_session, OWNER_ID);
            self.record_bridge_call(bridge_start_us);
            self.claimed = false;
        }
        self.last_control_sample_rx_us = 0;
        self.last_heater_on_us = 0;
        self.have_heater_program = false;
        self.reset_brew_demand();
        reset(&mut self.steam_pid);
        reset(&mut self.preheat_pid);

        self.status.engaged = 0;
        self.status.armed = u8::from(self.armed);
        self.status.control_mode = 0;
        self.status.steam_pid_demand = 0.0;
        self.status.preheat_target_temperature_c = 0.0;
        self.status.preheat_pid_demand = 0.0;
        self.changed();
        self.set_reason(
            reason,
            if self.shot_active {
                Phase::Controlling
            } else {
                Phase::WaitPath
            },
        );
    }

    pub(super) fn program_brew_path_off(&mut self) -> bool {
        let start_us = io::now();
        let accepted = io::output_program(&self.arm_session, self.arm_epoch, false, false);
        self.record_bridge_call(start_us);
        if accepted {
            self.path_on = false;
        }
        accepted
    }

    pub(super) fn release_output(&mut self, reason: &'static str, phase: Phase) {
        self.pending_shot_stop_reason = "";
        self.preheat_warmup_consume();
        let stop_us = io::now();
        if !self.flush_active {
            self.record_last_stop(reason, stop_us);
        }
        if self.status.output_stop_state == 1 {
            self.status.output_stop_state = 4;
            self.changed();
            crate::wake_adapter::control();
        }
        if self.recorder_started {
            self.retry_recorder_terminal();
            self.recorder_terminal_kind = if reason == "weight_stop" {
                LIFECYCLE_WEIGHT_STOP
            } else {
                LIFECYCLE_STOP
            };
            self.recorder_terminal_status =
                if matches!(reason, "manual_stop" | "weight_stop" | "profile_finish") {
                    SHOT_COMPLETE
                } else {
                    SHOT_INTERRUPTED
                };
            self.recorder_terminal_close_reason = thermal_close_reason_for_stop(reason);
            copy_text(
                &mut self.recorder_terminal_reason,
                if reason.is_empty() { "unknown" } else { reason },
            );
            self.recorder_terminal_at_us = stop_us;
            self.recorder_terminal_pending = true;
            self.retry_recorder_terminal();
        } else if self.request_us != 0 || self.shot_active && !self.recorder_started {
            io::brew_lifecycle(LIFECYCLE_CANCEL, stop_us, 0, SHOT_THERMAL_CLOSE_NONE, None);
        }
        if self.output_claimed && self.path_on {
            self.program_brew_path_off();
        }
        if self.output_claimed {
            let bridge_start_us = io::now();
            io::output_release(&self.arm_session);
            self.record_bridge_call(bridge_start_us);
            self.output_claimed = false;
            self.path_on = false;
        }
        if self.flush_active {
            io::brew_flush_override(false);
            self.flush_active = false;
        }
        if self.claimed {
            let bridge_start_us = io::now();
            io::release(&self.arm_session, OWNER_ID);
            self.record_bridge_call(bridge_start_us);
            self.claimed = false;
        }
        self.shot_active = false;
        self.thermal_model.active = 0;
        self.thermal_model.loading = 0;
        self.thermal_model.requested = 0;
        self.thermal_model.admission = 0;
        self.thermal_model.start = 0;
        self.thermal_model.end = 0;
        self.thermal_model.latched = 0;
        self.thermal_model.recipe[0] = 0;
        self.recorder_started = false;
        self.request_us = 0;
        self.shot_start_us = 0;
        self.first_pump_on_us = 0;
        self.window_start_us = 0;
        self.last_renew_us = 0;
        self.last_output_renew_us = 0;
        self.last_control_sample_rx_us = 0;
        self.last_heater_on_us = 0;
        self.have_heater_program = false;
        self.reset_brew_demand();
        reset(&mut self.steam_pid);
        reset(&mut self.preheat_pid);

        self.status.engaged = 0;
        self.status.armed = u8::from(self.armed);
        self.status.control_mode = 0;
        self.status.steam_pid_demand = 0.0;
        self.status.preheat_target_temperature_c = 0.0;
        self.status.preheat_pid_demand = 0.0;
        self.changed();
        self.publish_path_output(false);
        self.set_reason(reason, phase);
    }

    pub(super) fn request_shot_stop(&mut self, reason: &'static str, phase: Phase) -> bool {
        if self.output_claimed && !self.program_brew_path_off() {
            self.pending_shot_stop_reason = reason;
            self.pending_shot_stop_phase = phase;
            return false;
        }
        self.release_output(reason, phase);
        true
    }

    pub(super) fn stop_runtime(&mut self, reason: &'static str, phase: Phase) {
        io::disarm();
        self.armed = false;

        self.release_output(reason, phase);
        if self.button_intercept_claimed {
            let bridge_start_us = io::now();
            io::button_release(&self.arm_session);
            self.record_bridge_call(bridge_start_us);
            self.button_intercept_claimed = false;
            self.path_on = false;
            self.last_button_renew_us = 0;
            self.publish_path_output(false);
        }

        self.arm_session[0] = 0;
    }

    pub(super) fn heater_output_failed(&mut self, reason: &'static str, epoch: u32) {
        if !current(epoch) || !io::session_valid(&self.arm_session) {
            self.stop_runtime("session_revoked", Phase::Disarmed);
        } else {
            self.release_heater_output_only(reason);
        }
    }

    pub(super) fn weight_stop(&mut self, shot_id: &[u8; 33], run: u32, lifecycle: u32) -> i32 {
        if !self.shot_active || !self.output_claimed {
            return -10;
        }
        if !current(self.arm_epoch) || !io::session_valid(&self.arm_session) {
            return -12;
        }
        let admitted_us = io::now();
        if !io::pump_strength_auto_stop_admit(shot_id, OWNER_ID, run, lifecycle, admitted_us) {
            return -13;
        }
        if !self.program_brew_path_off() {
            io::pump_strength_auto_stop_cancel(shot_id, OWNER_ID, run, lifecycle);
            return WEIGHT_STOP_PATH_REFUSED;
        }
        self.release_output("weight_stop", Phase::WaitStart);
        0
    }

    #[inline(never)]
    pub(super) fn execute_command(&mut self, work: &mut Work, command: &Command) -> i32 {
        // Validate every string passed on to a C driver before it can read
        // the session or shot identity as a NUL-terminated string.
        if (matches!(command.kind, CMD_ARM | CMD_WEIGHT_STOP)
            && text(&command.session_id).len() == command.session_id.len())
            || (matches!(command.kind, CMD_WEIGHT_STOP | CMD_OUTPUT_STOP)
                && text(&command.stop_shot_id).len() == command.stop_shot_id.len())
        {
            return -3;
        }
        if command.kind == CMD_CONFIGURE {
            self.config = command.config;
            self.reset_brew_demand();
            if self.status.configured == 0 {
                self.brew_enabled = true;

                self.status.configured = 1;
                self.status.brew_override_enabled = 1;
                self.status.phase = Phase::Disarmed as u8;
                copy_text(&mut self.status.reason, "configured_disarmed");
                self.changed();
            }
            return 0;
        }
        if command.kind == CMD_STEAM_CONFIGURE {
            if self.status.configured == 0 {
                return -2;
            }
            let candidate = Gains {
                target: command.config.target_temperature_c,
                kp: command.config.kp,
                ki: command.config.ki,
                kd: command.config.kd,
            };
            if !super::super::steam::valid(&candidate)
                || command.brew_enabled > 1
                || command.steam_enabled > 1
            {
                return -3;
            }
            let disable_active_mode = self.claimed
                && (self.status.control_mode == 2 && command.steam_enabled == 0
                    || self.status.control_mode == 1 && command.brew_enabled == 0);
            let disable_brew_heat =
                disable_active_mode && self.status.control_mode == 1 && command.brew_enabled == 0;
            self.steam_config = candidate;
            self.brew_enabled = command.brew_enabled != 0;
            self.steam_enabled = command.steam_enabled != 0;
            reset(&mut self.steam_pid);
            if disable_brew_heat {
                self.release_heater_output_only("native_brew_temperature_override_off");
            } else if disable_active_mode {
                self.release_output("temperature_override_disabled", Phase::Disarmed);
            }

            self.status.brew_override_enabled = u8::from(self.brew_enabled);
            self.status.steam_override_enabled = u8::from(self.steam_enabled);
            self.status.steam_target_temperature_c = self.steam_config.target;
            self.status.steam_pid_demand = 0.0;
            self.changed();
            return 0;
        }
        if command.kind == CMD_PREHEAT_CONFIGURE {
            if self.status.configured == 0 {
                return -2;
            }
            let candidate = Gains {
                target: 0.0,
                kp: command.config.kp,
                ki: command.config.ki,
                kd: command.config.kd,
            };
            if !super::super::steam::valid(&candidate) || command.preheat_enabled > 1 {
                return -3;
            }
            if self.preheat_enabled && command.preheat_enabled == 0 {
                self.preheat_warmup_cancel_epoch();
            }
            let disable_active_mode =
                self.claimed && self.status.control_mode == 3 && command.preheat_enabled == 0;
            self.preheat_config = candidate;
            self.preheat_enabled = command.preheat_enabled != 0;
            reset(&mut self.preheat_pid);
            if disable_active_mode {
                self.release_heater_output_only("native_preheat_override_off");
            }

            self.status.preheat_override_enabled = u8::from(self.preheat_enabled);
            self.status.preheat_target_temperature_c = 0.0;
            self.status.preheat_pid_demand = 0.0;
            self.changed();
            return 0;
        }
        if command.kind == CMD_OUTPUT_STOP {
            if command.stop_enabled == 0 {
                self.status.output_stop_state = 0;
                self.changed();
                return 0;
            }

            if !self.shot_active
                || !io::stop_input_snapshot(command.stop_run_generation, &mut work.stop)
                || work.stop.ready == 0
                || work.stop.lifecycle_epoch != command.stop_lifecycle_epoch
                || text(&work.stop.shot_live.shot_id) != text(&command.stop_shot_id)
            {
                return -11;
            }
            if text(&self.status.output_stop_shot_id) == text(&command.stop_shot_id) {
                return if self.status.output_stop_state == 1 {
                    0
                } else {
                    -10
                };
            }
            if !io::ble_output_stop_snapshot(&mut self.output_stop.scale) {
                return -11;
            }
            if self.output_stop.scale.sample_generation != command.stop_scale_generation
                || self.output_stop.scale.connection_generation
                    != command.stop_connection_generation
            {
                return -11;
            }
            self.output_stop.runout_cg = command.stop_runout_cg;
            self.output_stop.learned_correction_cg = command.stop_learned_correction_cg;
            self.output_stop.delay_ms = command.stop_delay_ms;
            self.output_stop.run_generation = command.stop_run_generation;
            self.output_stop.lifecycle_epoch = command.stop_lifecycle_epoch;
            let mut decision = Decision::default();
            output_stop_calculate(
                work.stop.target_valid != 0,
                work.stop.target_output_g,
                false,
                0,
                0,
                false,
                0,
                0,
                0,
                &mut decision,
            );
            if decision.target_valid == 0 {
                return -11;
            }
            self.output_stop.target_cg = decision.target_cg;
            self.output_stop.threshold_reached = false;

            copy_text(
                &mut self.status.output_stop_shot_id,
                text(&command.stop_shot_id),
            );
            self.status.output_stop_state = 1;
            self.status.output_stop_decision_us = 0;
            self.status.output_stop_predicted_mcg = -1;
            self.status.output_stop_output_cg = 0;
            self.status.output_stop_flow_cg_s = 0;
            self.changed();
            return 0;
        }
        if command.kind == CMD_WEIGHT_STOP {
            if command.owner_id != OWNER_ID
                || command.stop_shot_id[0] == 0
                || command.stop_run_generation == 0
                || command.stop_lifecycle_epoch == 0
                || !self.shot_active
                || !self.output_claimed
            {
                return -10;
            }
            if !current(command.epoch)
                || text(&command.session_id) != text(&self.arm_session)
                || !io::session_valid(&command.session_id)
            {
                return -12;
            }
            return self.weight_stop(
                &command.stop_shot_id,
                command.stop_run_generation,
                command.stop_lifecycle_epoch,
            );
        }
        if command.kind == CMD_ARM {
            if self.status.configured == 0 {
                return -2;
            }
            if command.owner_id != OWNER_ID {
                return -6;
            }
            if !current(command.epoch) {
                return -4;
            }
            if !io::session_valid(&command.session_id) {
                return -5;
            }
            let bridge_start_us = io::now();
            let button_claimed = io::button_claim(&command.session_id, command.epoch);
            self.record_bridge_call(bridge_start_us);
            if !button_claimed {
                return -9;
            }
            let mut event_baseline = Signals::EMPTY;
            let have_event_baseline = io::brew_input(&mut event_baseline);

            // The UART claim ran outside the identity fence. A concurrent
            // revoke must also prevent publication of this session.
            if !io::arm(command) {
                io::button_release(&command.session_id);
                return -4;
            }
            self.arm_session = command.session_id;
            self.arm_epoch = command.epoch;
            self.machine_event_cursor = if have_event_baseline {
                event_baseline.machine_event_sequence
            } else {
                0
            };
            self.last_brew_rise_us = if have_event_baseline {
                event_baseline.brew_rise_rx_us
            } else {
                0
            };
            self.last_resolved_brew_press_us = self.last_brew_rise_us;
            self.machine_event_cursor_valid = true;
            self.machine_event_lost_seen = if have_event_baseline {
                event_baseline.machine_event_lost
            } else {
                0
            };
            self.machine_event_lost_seen_valid = have_event_baseline;
            self.machine_events.reset();
            self.armed = true;

            self.button_intercept_claimed = true;
            self.output_claimed = false;
            self.path_on = false;
            self.idle_ready = false;
            self.shot_active = false;
            self.flush_active = false;
            self.request_us = 0;
            self.last_session_renew_us = io::now();
            self.last_button_renew_us = self.last_session_renew_us;
            self.last_output_renew_us = 0;

            self.status.armed = 1;
            self.status.engaged = 0;
            self.status.phase = Phase::WaitIdle as u8;
            copy_text(&mut self.status.reason, "waiting_for_idle");
            self.changed();
            self.publish_path_output(false);
            return 0;
        }
        if command.kind == CMD_DISARM {
            self.stop_runtime("disarmed", Phase::Disarmed);
            return 0;
        }
        if command.kind == CMD_RESET {
            self.stop_runtime("awaiting_configuration", Phase::Stock);
            self.reset_after_us = io::now();
            self.brew_enabled = false;
            self.steam_enabled = false;
            self.preheat_enabled = false;
            self.config = Config::EMPTY;

            self.status.configured = 0;
            self.status.brew_override_enabled = 0;
            self.status.steam_override_enabled = 0;
            self.status.preheat_override_enabled = 0;
            self.changed();
            return 0;
        }
        -6
    }

    pub(super) fn maintain_armed_session(&mut self) -> bool {
        if !self.armed {
            return true;
        }
        let epoch = self.arm_epoch;
        if !current(epoch) {
            self.stop_runtime("session_revoked", Phase::Disarmed);
            return false;
        }
        let now_us = io::now();
        if (now_us - self.last_session_renew_us) >= ((SESSION_RENEW_MS as u64) * 1000) {
            let bridge_start_us = io::now();
            let renewed = io::session_renew(&self.arm_session, epoch);
            self.record_bridge_call(bridge_start_us);
            if !renewed {
                let reason = if current(epoch) {
                    "session_expired"
                } else {
                    "session_revoked"
                };
                self.stop_runtime(reason, Phase::Disarmed);
                return false;
            }
            if !current(epoch) {
                self.stop_runtime("session_revoked", Phase::Disarmed);
                return false;
            }
            self.last_session_renew_us = now_us;
        }
        if self.button_intercept_claimed
            && now_us >= self.last_button_renew_us
            && (now_us - self.last_button_renew_us) >= PATH_RENEW_US
        {
            let bridge_start_us = io::now();
            let renewed = io::button_renew(&self.arm_session, epoch);
            self.record_bridge_call(bridge_start_us);
            if !renewed {
                self.stop_runtime("brew_button_lease_renew_failed", Phase::Blocked);
                return false;
            }
            self.last_button_renew_us = now_us;
        }
        if self.output_claimed
            && now_us >= self.last_output_renew_us
            && (now_us - self.last_output_renew_us) >= PATH_RENEW_US
        {
            let bridge_start_us = io::now();
            let renewed = io::output_renew(&self.arm_session, epoch);
            self.record_bridge_call(bridge_start_us);
            if !renewed {
                self.stop_runtime("brew_output_lease_renew_failed", Phase::Blocked);
                return false;
            }
            self.last_output_renew_us = now_us;
        }
        true
    }

    pub(super) fn renew_heater_owner_if_due(&mut self, now_us: u64, epoch: u32) -> bool {
        if !self.claimed || (now_us - self.last_renew_us) < ((RENEW_MS as u64) * 1000) {
            return true;
        }
        let bridge_start_us = io::now();
        let renewed = io::renew(&self.arm_session, OWNER_ID, epoch);
        self.record_bridge_call(bridge_start_us);
        if !renewed {
            self.heater_output_failed("heater_lease_renew_failed", epoch);
            return false;
        }
        self.last_renew_us = now_us;
        true
    }
}
