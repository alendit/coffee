use super::*;

impl Runtime {
    #[inline(never)]
    pub(super) fn cycle(&mut self, work: &mut Work, scratch: &mut Scratch) {
        if !self.maintain_armed_session() {
            return;
        }
        self.retry_recorder_terminal();
        let temperature_snapshot = &mut work.input;
        if !io::brew_runtime_snapshot(temperature_snapshot) {
            if self.armed {
                self.release_output("native_input_unavailable", Phase::Blocked);
            }
            return;
        }
        temperature_snapshot.input.now_us = io::now();
        let input = &temperature_snapshot.input;
        if self.reset_after_us != 0 {
            if self.status.configured == 0
                || input.timer_known == 0
                || !input::timer_idle(input.timer_state)
                || temperature_snapshot.shot_live.phase == SHOT_LIVE_MACHINE
                || input.last_gicar_rx_us <= self.reset_after_us
                || input.last_lcc_rx_us <= self.reset_after_us
                || !input::fresh(input.now_us, input.last_gicar_rx_us)
                || !input::fresh(input.now_us, input.last_lcc_rx_us)
            {
                return;
            }
            self.reset_after_us = 0;
        }
        let armed = self.armed;
        let epoch = self.arm_epoch;
        if armed && !current(epoch) {
            self.stop_runtime("session_revoked", Phase::Disarmed);
            return;
        }
        let mut event_backlog = false;
        let mut event_brew_rise_us: u64 = 0;
        let mut event_reason = if armed {
            self.consume_machine_events(input, &mut event_backlog, &mut event_brew_rise_us)
        } else {
            ""
        };
        // The raw snapshot and the event ring can describe the same edge.
        let mut brew_rise_us = input.brew_rise_rx_us.max(event_brew_rise_us);
        if brew_rise_us <= self.last_brew_rise_us {
            brew_rise_us = 0;
        }
        if brew_rise_us != 0 && (self.shot_active || self.thermal_model.loading != 0) {
            self.last_resolved_brew_press_us = brew_rise_us;
        }
        let changing_mode = self.shot_active
            && (input.steam_mode != 0
                || input.steam_button != 0
                || input.hot_water_button != 0
                || input.timer_state == MACHINE_TIMER_CLEANING
                || matches!(
                    event_reason,
                    "steam_button_event" | "hot_water_button_event"
                ));
        let held_after_gap = event_reason == "telemetry_gap"
            && input.brew_button != 0
            && input::fresh(input.now_us, input.brew_button_rx_us)
            && input.brew_button_rx_us > self.shot_start_us;
        if self.shot_active && !changing_mode && (brew_rise_us != 0 || held_after_gap) {
            self.pending_shot_stop_reason = "manual_stop";
            self.pending_shot_stop_phase = Phase::WaitStart;
            if brew_rise_us != 0 {
                self.last_brew_rise_us = brew_rise_us;
            }
        }
        if !changing_mode && !self.pending_shot_stop_reason.is_empty() {
            if self.request_shot_stop(self.pending_shot_stop_reason, self.pending_shot_stop_phase) {
                self.idle_ready = input::timer_idle(input.timer_state);
            }
            return;
        }
        if armed && brew_rise_us != 0 {
            self.last_brew_rise_us = brew_rise_us;
        }
        let mut staged = temperature_snapshot.pump_recipe.profile_kind == RECIPE_STAGES;
        // A staged stop must preempt the next stage decision. Other recipes
        // account for this turn's flow ramp before evaluating the stop.
        if !changing_mode && staged && self.output_stop_step(&mut work.stop) {
            return;
        }
        let decision = if changing_mode {
            None
        } else {
            io::brew_pump_decision_step(scratch, temperature_snapshot)
        };
        if let Some(pump_decision) = decision {
            temperature_snapshot.pump_decision = *pump_decision;
            temperature_snapshot.shot_live.preinfusion = pump_decision.preinfusion;
            temperature_snapshot.native_request.flow_ramp_complete =
                pump_decision.flow_ramp_complete;
            temperature_snapshot.native_request.flow_ramp_complete_us =
                pump_decision.flow_ramp_complete_us;
        }
        let pump_decision = decision.unwrap_or(&PumpDecision::EMPTY);
        if !changing_mode && !staged && self.output_stop_step(&mut work.stop) {
            return;
        }
        if pump_decision.profile_active != 0 && pump_decision.profile_temperature_c > 0.0 {
            temperature_snapshot.native_request.target_temperature_c =
                pump_decision.profile_temperature_c;
        } else if staged
            && !self.shot_active
            && temperature_snapshot
                .native_request
                .profile_entry_temperature_c
                > 0.0
        {
            temperature_snapshot.native_request.target_temperature_c = temperature_snapshot
                .native_request
                .profile_entry_temperature_c;
        }
        if pump_decision.profile_active != 0
            && self.shot_active
            && self.output_claimed
            && (pump_decision.profile_path_unavailable != 0
                || pump_decision.profile_exit == PROFILE_FINISH
                || pump_decision.profile_exit == PROFILE_ABORT)
        {
            let reason = if pump_decision.profile_path_unavailable != 0 {
                "profile_brew_path_unavailable"
            } else if pump_decision.profile_exit == PROFILE_FINISH {
                "profile_finish"
            } else {
                "profile_abort"
            };
            if pump_decision.profile_path_unavailable != 0 {
                self.release_output(reason, Phase::Blocked);
            } else {
                self.request_shot_stop(reason, Phase::WaitStart);
            }
            return;
        }
        let live = &temperature_snapshot.shot_live;
        let preinfusion_enabled = if temperature_snapshot.native_request.valid != 0 {
            temperature_snapshot.native_request.preinfusion_enabled != 0
        } else {
            temperature_snapshot.preinfusion_enabled != 0
        };
        let bloom_duration_s = if temperature_snapshot.native_request.valid != 0 {
            temperature_snapshot.native_request.bloom_duration_s
        } else {
            self.thermal_model.bloom
        };
        let bloom_end_us = thermal_bloom_end_us(live, bloom_duration_s);
        let staged_pump_off = staged
            && self.shot_active
            && (if pump_decision.profile_active != 0 {
                (pump_decision.profile_pump_on == 0) as i32
            } else {
                self.bloom_active as i32
            }) != 0;
        if self.shot_active
            && self.output_claimed
            && pump_decision.profile_active != 0
            && (!self.path_on || self.bloom_active != ((if staged_pump_off { 1 } else { 0 }) != 0))
        {
            let start_us = io::now();
            let accepted = io::output_program(&self.arm_session, epoch, !staged_pump_off, true);
            self.record_bridge_call(start_us);
            if !accepted {
                self.release_output("profile_brew_path_unavailable", Phase::Blocked);
                return;
            }
            self.path_on = true;
        }
        let bloom_active = staged_pump_off
            || preinfusion_enabled
                && live.preinfusion.has_bloom_start_us != 0
                && live.preinfusion.bloom_start_us != 0
                && input.now_us >= live.preinfusion.bloom_start_us
                && (bloom_end_us == 0 || input.now_us < bloom_end_us);
        if self.bloom_active != ((if bloom_active { 1 } else { 0 }) != 0) {
            self.thermal_model.cached = 0;
        }
        self.bloom_active = bloom_active;
        self.thermal_model_update(input, temperature_snapshot, bloom_active);
        self.preheat_observe_power_epoch(input, temperature_snapshot);

        self.status.temperature_learning = temperature_snapshot.temperature_learning;
        self.status.active_heater_gain_micro_c_s =
            ((self.thermal_model.gain * 1000000.0) + 0.5) as u32;
        self.status.active_heater_delay_ms = self.thermal_model.heater_delay / 1000;
        self.status.active_model_source = if self.thermal_model.learned != 0 {
            2
        } else {
            1
        };
        self.status.loading_active = self.thermal_model.loading;
        self.status.horizon_latched = self.thermal_model.latched;
        self.status.latched_horizon_us = self.thermal_model.end;
        self.changed();

        self.status.telemetry_gap_generation = input.telemetry_gap_generation;
        self.status.machine_event_sequence = input.machine_event_sequence;
        self.status.machine_event_lost = input.machine_event_lost;
        self.status.sensor_temperature_c = input.sensor_temperature_c;
        self.status.sensor_age_ms = if input.sensor_rx_us != 0 && input.now_us >= input.sensor_rx_us
        {
            ((input.now_us - input.sensor_rx_us) / 1000) as u32
        } else {
            u32::MAX
        };
        self.changed();
        if !armed {
            return;
        }
        if input.machine_event_sequence == u32::MAX {
            let saturated_loss = input.machine_event_lost == u32::MAX
                || self.machine_event_lost_seen_valid
                    && input.machine_event_lost != self.machine_event_lost_seen;
            self.machine_event_lost_seen = input.machine_event_lost;
            self.machine_event_lost_seen_valid = true;
            if saturated_loss {
                self.release_output("telemetry_gap", Phase::Blocked);
                self.idle_ready = false;
                return;
            }
        } else {
            self.machine_event_lost_seen = input.machine_event_lost;
            self.machine_event_lost_seen_valid = true;
        }
        let steam_mode_active = input.steam_mode_known != 0 && input.steam_mode != 0;
        if self.shot_active && event_reason == "telemetry_gap" {
            self.gap_generation = input.telemetry_gap_generation;
            event_reason = "";
        }
        if steam_mode_active
            && self.steam_enabled
            && !event_reason.is_empty()
            && (event_reason == "steam_button_event" || event_reason == "hot_water_button_event")
        {
            event_reason = "";
        }
        if input.timer_state == MACHINE_TIMER_CLEANING {
            self.preheat_warmup_cancel_epoch();
            let gap_changed = input.telemetry_gap_generation != self.gap_generation;
            if event_reason == "telemetry_gap" || gap_changed {
                self.gap_generation = input.telemetry_gap_generation;
                self.release_output("cleaning_cycle", Phase::WaitStart);
                self.idle_ready = false;
                return;
            }
            self.release_output("cleaning_cycle", Phase::WaitStart);
            if self.button_intercept_claimed && !self.cleaning_handoff_done {
                let bridge_start_us = io::now();
                let handed_off = io::cleaning_handoff(&self.arm_session, epoch);
                self.record_bridge_call(bridge_start_us);
                if !handed_off {
                    self.set_reason("cleaning_handoff_failed", Phase::Blocked);
                    self.idle_ready = false;
                    return;
                }
                self.path_on = false;
                self.cleaning_handoff_done = true;
                self.publish_path_output(false);
            }
            self.idle_ready = false;
            return;
        }
        if !event_reason.is_empty()
            && !self.shot_active
            && self.thermal_model.loading == 0
            && !self.flush_active
            && event_reason == "hot_water_button_event"
        {
            event_reason = "";
        }
        if !event_reason.is_empty() {
            if event_reason != "telemetry_gap" {
                self.preheat_warmup_cancel_epoch();
            }
            if event_reason == "telemetry_gap" {
                self.gap_generation = input.telemetry_gap_generation;
            }
            let steam_event = event_reason == "steam_button_event";
            let mode_event = steam_event || event_reason == "hot_water_button_event";
            self.release_output(
                event_reason,
                if mode_event {
                    Phase::WaitStart
                } else {
                    Phase::Blocked
                },
            );
            if steam_event && self.button_intercept_claimed {
                let bridge_start_us = io::now();
                io::button_release(&self.arm_session);
                self.record_bridge_call(bridge_start_us);
                self.button_intercept_claimed = false;
                self.path_on = false;
                self.last_button_renew_us = 0;
                self.publish_path_output(false);
            }
            self.idle_ready = false;
            return;
        }
        if self.flush_active {
            let safety = input.safety();
            let flush_inputs_fresh = safety == input::Reason::Safe && input.timer_known != 0;
            if !flush_inputs_fresh
                || !input::timer_idle(input.timer_state)
                || input.brew_gesture != GESTURE_FLUSH
                || input.brew_rise_rx_us != self.last_resolved_brew_press_us
            {
                self.release_output(
                    if flush_inputs_fresh {
                        "ready_flush_released"
                    } else {
                        if safety == input::Reason::Safe {
                            "timer_state_uncertain"
                        } else {
                            safety_name(safety as u32)
                        }
                    },
                    if flush_inputs_fresh {
                        Phase::WaitStart
                    } else {
                        Phase::Blocked
                    },
                );
                self.idle_ready = flush_inputs_fresh && input::timer_idle(input.timer_state);
                return;
            }
            self.set_reason("ready_flush", Phase::Controlling);
            return;
        }
        if event_backlog {
            if brew_rise_us > self.request_us && self.thermal_model.loading != 0 {
                self.release_output("brew_request_cancelled", Phase::WaitStart);
            }
            self.set_reason(
                "machine_event_backlog",
                if self.claimed {
                    Phase::Controlling
                } else {
                    Phase::WaitPath
                },
            );
            return;
        }
        if input.telemetry_gap_generation != self.gap_generation {
            self.gap_generation = input.telemetry_gap_generation;
            if !self.shot_active {
                self.release_output("telemetry_gap", Phase::Blocked);
                self.idle_ready = false;
                return;
            }
        }
        if steam_mode_active {
            self.preheat_warmup_cancel_epoch();
            if self.thermal_model.loading != 0 || self.shot_active || self.output_claimed {
                self.release_output("steam_mode", Phase::WaitStart);
            }
            if self.button_intercept_claimed {
                let bridge_start_us = io::now();
                io::button_release(&self.arm_session);
                self.record_bridge_call(bridge_start_us);
                self.button_intercept_claimed = false;
                self.path_on = false;
                self.last_button_renew_us = 0;
                self.publish_path_output(false);
            }
            self.shot_active = false;
            if !self.steam_enabled {
                self.release_output("steam_override_disabled", Phase::Blocked);
                self.idle_ready = false;
                return;
            }
            self.run_steam_temperature_control(input, epoch);
            return;
        }
        let inputs = input.safety();
        let temperature_fresh = inputs != input::Reason::Sensor;
        if inputs != input::Reason::Safe && temperature_fresh || input.timer_known == 0 {
            self.release_output(
                if input.timer_known == 0 {
                    "timer_state_uncertain"
                } else {
                    safety_name(inputs as u32)
                },
                Phase::Blocked,
            );
            self.idle_ready = false;
            return;
        }
        self.idle_ready = input::timer_idle(input.timer_state);
        if !self.button_intercept_claimed && self.idle_ready {
            let bridge_start_us = io::now();
            let claimed = io::button_claim(&self.arm_session, epoch);
            self.record_bridge_call(bridge_start_us);
            if !claimed {
                self.stop_runtime("brew_button_claim_failed", Phase::Blocked);
                return;
            }
            self.button_intercept_claimed = true;
            self.last_button_renew_us = input.now_us;
        }
        if self.idle_ready && self.button_intercept_claimed && self.cleaning_handoff_done {
            let bridge_start_us = io::now();
            let programmed = io::button_suppress(&self.arm_session, epoch);
            self.record_bridge_call(bridge_start_us);
            if !programmed {
                self.stop_runtime("brew_button_suppress_failed", Phase::Blocked);
                return;
            }
            self.cleaning_handoff_done = false;
        }
        if input.timer_state == MACHINE_TIMER_SHOT && !self.shot_active {
            self.preheat_warmup_cancel_epoch();
            if self.status.control_mode == 3 {
                self.release_heater_output_only("preheat_stock_extraction");
            }
            self.idle_ready = false;
            self.set_reason("waiting_for_stock_extraction_to_end", Phase::WaitStart);
            return;
        }
        if brew_rise_us != 0 && self.thermal_model.loading != 0 {
            self.release_output("brew_request_cancelled", Phase::WaitStart);
            return;
        }
        let tap = input.brew_gesture == GESTURE_TAP;
        let flush = input.brew_gesture == GESTURE_FLUSH;
        if ((self.idle_ready
            && self.button_intercept_claimed
            && !self.shot_active
            && self.thermal_model.loading == 0
            && (tap || flush))
            && input.brew_rise_rx_us > self.last_resolved_brew_press_us)
            && input::fresh(input.now_us, input.brew_gesture_rx_us)
        {
            self.last_resolved_brew_press_us = input.brew_rise_rx_us;
            self.preheat_warmup_cancel_epoch();
            if self.status.control_mode == 3 {
                self.release_heater_output_only(if flush {
                    "ready_flush"
                } else {
                    "thermal_loading"
                });
            }
            if !self.output_claimed {
                let bridge_start_us = io::now();
                let claimed = io::output_claim(&self.arm_session, epoch);
                self.record_bridge_call(bridge_start_us);
                if !claimed {
                    self.release_output(
                        if flush {
                            "ready_flush_output_claim_failed"
                        } else {
                            "brew_output_claim_failed"
                        },
                        Phase::Blocked,
                    );
                    return;
                }
                self.output_claimed = true;
                self.path_on = false;
                self.last_output_renew_us = input.now_us;
                self.publish_path_output(false);
            }
            if flush {
                if !io::brew_flush_override(true) {
                    self.release_output("ready_flush_pump_target_failed", Phase::Blocked);
                    return;
                }
                self.flush_active = true;
                let bridge_start_us = io::now();
                let path_started = io::output_program(&self.arm_session, epoch, true, true);
                self.record_bridge_call(bridge_start_us);
                if !path_started {
                    self.release_output("ready_flush_path_failed", Phase::Blocked);
                    return;
                }
                self.path_on = true;
                self.idle_ready = false;
                self.publish_path_output(false);
                self.set_reason("ready_flush", Phase::Controlling);
                return;
            }
            if !io::brew_lifecycle(
                LIFECYCLE_REQUEST,
                input.brew_rise_rx_us,
                0,
                SHOT_THERMAL_CLOSE_NONE,
                None,
            ) {
                self.release_output("recipe_request_unavailable", Phase::Blocked);
                return;
            }
            self.request_us = input.brew_rise_rx_us;
            if !io::brew_lifecycle(
                LIFECYCLE_ADMISSION,
                input.now_us,
                0,
                SHOT_THERMAL_CLOSE_NONE,
                None,
            ) {
                self.release_output("recipe_request_unavailable", Phase::Blocked);
                return;
            }
            let request = &mut temperature_snapshot.native_request;
            io::brew_request_snapshot(request);
            staged = request.profile_kind == RECIPE_STAGES;
            if staged && request.profile_entry_temperature_c > 0.0 {
                request.target_temperature_c = request.profile_entry_temperature_c;
            }
            thermal_model_request(
                &mut self.thermal_model,
                Some(request),
                &temperature_snapshot.temperature_learning,
                &self.config,
                false,
            );
            self.thermal_model.loading = 1;
        }
        // Loading heats before admitting the path. Honor a cancellation
        // even while waiting for an admissible temperature forecast.
        if self.thermal_model.loading != 0 {
            if self.thermal_model.active == 0 || self.thermal_model.requested != self.request_us {
                self.set_reason("thermal_loading", Phase::WaitPath);
                return;
            }
            let projected = self.thermal_project_at_heater_delay(
                input.now_us,
                live.preinfusion.bloom_start_us,
                bloom_end_us,
            );
            let thermal_ready = !self.brew_enabled
                || temperature_fresh
                    && projected.is_finite()
                    && projected >= self.thermal_model.target;

            if self.status.loading.requested_us != self.request_us {
                self.status.loading.requested_us = self.request_us;
                self.status.loading.initial_c = f32::NAN;
            }
            self.status.loading.target_c = self.thermal_model.target - self.config.e_c;
            self.status.loading.projected_c = if temperature_fresh {
                projected - self.config.e_c
            } else {
                f32::NAN
            };
            if !self.status.loading.initial_c.is_finite() {
                self.status.loading.initial_c = self.status.loading.projected_c;
            }
            self.changed();
            if !thermal_ready {
                self.set_reason("thermal_loading", Phase::WaitPath);
            } else {
                self.thermal_model.loading = 0;
                self.shot_active = true;
                self.shot_start_us = input.now_us;
                self.first_pump_on_us = 0;
                self.idle_ready = false;
                if staged {
                    self.recorder_started = io::brew_lifecycle(
                        LIFECYCLE_START,
                        self.shot_start_us,
                        0,
                        SHOT_THERMAL_CLOSE_NONE,
                        None,
                    );
                    self.set_reason("profile_start", Phase::Controlling);
                    return;
                }
                let bridge_start_us = io::now();
                let path_started = io::output_program(&self.arm_session, epoch, true, true);
                self.record_bridge_call(bridge_start_us);
                if !path_started {
                    io::brew_lifecycle(
                        LIFECYCLE_CANCEL,
                        input.now_us,
                        0,
                        SHOT_THERMAL_CLOSE_NONE,
                        None,
                    );
                    self.stop_runtime("brew_path_program_failed", Phase::Blocked);
                    return;
                }
                self.path_on = true;
                self.publish_path_output(false);
            }
        }
        if !self.shot_active && self.thermal_model.loading == 0 {
            if temperature_fresh
                && self.idle_ready
                && self.preheat_enabled
                && preheat_timer_allowed(input.timer_state)
            {
                self.run_preheat_temperature_control(input, temperature_snapshot, epoch);
                return;
            }
            if self.status.control_mode == 3 {
                self.release_heater_output_only("preheat_idle_exit");
            }
            self.set_reason(
                if temperature_fresh {
                    "waiting_for_start"
                } else {
                    "stale_temperature"
                },
                Phase::WaitStart,
            );
            return;
        }
        let input = &mut temperature_snapshot.input;
        if self.shot_active {
            input.timer_state = MACHINE_TIMER_SHOT;
            input.timer_known = 1;
        }
        if input.timer_state != MACHINE_TIMER_SHOT && self.thermal_model.loading == 0 {
            if self.claimed || self.shot_active {
                self.release_output("extraction_stopped", Phase::WaitStart);
            }
            self.idle_ready = input::timer_idle(input.timer_state);
            if self.idle_ready {
                self.set_reason("waiting_for_start", Phase::WaitStart);
            }
            return;
        }
        let path_active = input.path_active(self.shot_start_us);
        if path_active && self.first_pump_on_us == 0 && self.shot_active {
            let actual_start_us = if input.pump_rx_us > input.valve_rx_us {
                input.pump_rx_us
            } else {
                input.valve_rx_us
            };
            self.first_pump_on_us = actual_start_us;
            if staged {
                io::brew_lifecycle(
                    LIFECYCLE_PUMP_ON,
                    actual_start_us,
                    0,
                    SHOT_THERMAL_CLOSE_NONE,
                    None,
                );
            } else {
                self.recorder_started = io::brew_lifecycle(
                    LIFECYCLE_START,
                    actual_start_us,
                    0,
                    SHOT_THERMAL_CLOSE_NONE,
                    None,
                );
            }
        }
        if self.shot_active
            && temperature_snapshot.preinfusion_failure_reason != 0
            && temperature_snapshot.preinfusion_generation != 0
            && text(&if temperature_snapshot.native_request.valid != 0 {
                temperature_snapshot.native_request.shot_id
            } else {
                live.shot_id
            }) == text(&temperature_snapshot.preinfusion_shot_id)
        {
            self.request_shot_stop("preinfusion_failure", Phase::Blocked);
            self.idle_ready = false;
            return;
        }
        self.publish_path_output(bloom_active);
        if !temperature_fresh && self.brew_enabled {
            if self.claimed {
                self.release_heater_output_only("stale_temperature");
            } else {
                self.set_reason(
                    "stale_temperature",
                    if self.shot_active {
                        Phase::Controlling
                    } else {
                        Phase::WaitPath
                    },
                );
            }
            return;
        }
        if !self.brew_enabled {
            if !path_active && !staged_pump_off {
                self.set_reason("waiting_for_native_brew_path", Phase::WaitPath);
                return;
            }

            self.status.engaged = 1;
            self.status.phase = Phase::Controlling as u8;
            self.status.control_mode = 0;
            copy_text(
                &mut self.status.reason,
                "native_brewing_temperature_override_off",
            );
            self.changed();
            return;
        }
        let mut effective_config = self.config;
        if !self.claimed && !path_active && !staged_pump_off && self.thermal_model.loading == 0 {
            self.set_reason("waiting_for_pump_and_valve", Phase::WaitPath);
            return;
        }
        if !self.claimed {
            self.set_reason("claim_pending", Phase::ClaimPending);
            if !current(epoch) {
                self.stop_runtime("session_revoked", Phase::Disarmed);
                return;
            }
            let bridge_start_us = io::now();
            let claimed = io::claim(&self.arm_session, OWNER_ID, epoch);
            self.record_bridge_call(bridge_start_us);
            if !claimed {
                self.heater_output_failed("heater_claim_failed", epoch);
                return;
            }
            self.claimed = true;
            self.window_start_us = input.now_us;
            self.last_renew_us = input.now_us;
        }
        if !current(epoch) {
            self.stop_runtime("session_revoked", Phase::Disarmed);
            return;
        }
        if input.sensor_rx_us == self.last_control_sample_rx_us {
            let mut scheduled_output = Output::default();
            scheduled_output.pid_demand = self.last_pid_demand;
            scheduled_output.feedforward_demand = thermal_feedforward(
                &self.thermal_model,
                input.now_us,
                live.preinfusion.bloom_start_us,
                bloom_end_us,
            );
            scheduled_output.total_demand = ((THERMAL_IDLE_DUTY + scheduled_output.pid_demand)
                + scheduled_output.feedforward_demand)
                .clamp(0.0, 1.0);
            scheduled_output.estimated_flow_ml_s = 0.0;
            self.update_demand(&scheduled_output);
            let on_us = duty_on_duration_us(scheduled_output.total_demand);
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
                    return;
                }
                self.last_heater_on_us = on_us;
                self.have_heater_program = true;
            }
            self.thermal_model.previous_demand = (THERMAL_IDLE_DUTY + scheduled_output.pid_demand)
                + scheduled_output.feedforward_demand;
            self.thermal_model.previous_duty = (self.last_heater_on_us as f32) / (WINDOW_US as f32);
            self.thermal_model.previous_valid = u8::from(self.have_heater_program);
            self.renew_heater_owner_if_due(input.now_us, epoch);
            return;
        }
        if self.last_control_sample_rx_us != 0
            && input.sensor_rx_us < self.last_control_sample_rx_us
        {
            self.renew_heater_owner_if_due(input.now_us, epoch);
            return;
        }
        if self.last_control_sample_rx_us != 0
            && (input.sensor_rx_us - self.last_control_sample_rx_us) > CONTROL_MAX_GAP_US
        {
            reset(&mut self.pid);
            self.last_pid_demand = 0.0;
        }
        let predicted_temperature = self.thermal_project_at_heater_delay(
            input.now_us,
            live.preinfusion.bloom_start_us,
            bloom_end_us,
        );
        if self.thermal_model.active != 0
            && self.thermal_model.target.is_finite()
            && (staged || self.config.e_c != 0.0)
        {
            effective_config.target_temperature_c = self.thermal_model.target - self.config.e_c;
        }
        let pid_input = Input {
            sample_rx_us: input.sensor_rx_us,
            // A projection may be unavailable before the model has a baseline.
            sensor_temperature_c: if predicted_temperature.is_finite() {
                predicted_temperature
            } else {
                input.sensor_temperature_c
            },
            external_feedforward_demand: thermal_feedforward(
                &self.thermal_model,
                input.now_us,
                live.preinfusion.bloom_start_us,
                bloom_end_us,
            ),
            idle_duty: THERMAL_IDLE_DUTY,
            previous_total_demand: self.thermal_model.previous_demand,
            previous_applied_duty: self.applied_duty(),
            previous_applied_valid: self.have_heater_program.into(),
            #[cfg(not(target_arch = "xtensa"))]
            extraction_active: path_active.into(),
        };
        let mut output = Output::default();
        let step_start = io::now();
        let success = (pid_step(&mut self.pid, &effective_config, &pid_input, &mut output)) == 0;
        let step_end = io::now();
        let duration = step_end.saturating_sub(step_start);
        if success {
            self.last_pid_demand = output.pid_demand;
        }
        self.last_control_sample_rx_us = input.sensor_rx_us;

        self.status.last_step_us = duration;
        if duration > self.status.max_step_us {
            self.status.max_step_us = duration;
        }
        self.status.steps = self.status.steps.wrapping_add(1);
        if duration > 100000 {
            self.status.step_overruns = self.status.step_overruns.wrapping_add(1);
        }
        if self.previous_step_end_us != 0 && step_end >= self.previous_step_end_us {
            let interval = step_end - self.previous_step_end_us;
            if self.interval_count == 0 {
                self.interval_total_us = interval;
            } else if self.interval_count != u32::MAX {
                let average = self.interval_total_us;
                let divisor = (self.interval_count as u64) + 1;
                if interval >= average {
                    self.interval_total_us += (interval - average) / divisor;
                } else {
                    self.interval_total_us -= (average - interval) / divisor;
                }
            }
            self.status.average_interval_us = self.interval_total_us;
            if self.interval_count != u32::MAX {
                self.interval_count = self.interval_count.wrapping_add(1);
            }
        }
        self.previous_step_end_us = step_end;
        self.status.step_interval_count = self.interval_count;
        self.changed();
        if !current(epoch) {
            self.stop_runtime("session_revoked", Phase::Disarmed);
            return;
        }
        if !success
            || !output.pid_demand.is_finite()
            || !output.feedforward_demand.is_finite()
            || !output.total_demand.is_finite()
            || !output.estimated_flow_ml_s.is_finite()
            || output.total_demand < 0.0
            || output.total_demand > 1.0
        {
            self.reset_brew_demand();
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
                    return;
                }
                self.last_heater_on_us = 0;
                self.have_heater_program = true;
            }
            self.thermal_model.previous_demand = THERMAL_IDLE_DUTY;
            self.thermal_model.previous_duty = 0.0;
            self.thermal_model.previous_valid = 1;

            self.status.armed = u8::from(self.armed);
            self.status.engaged = u8::from(self.claimed);
            self.status.control_mode = 1;
            self.status.steam_pid_demand = 0.0;
            self.changed();
            self.set_reason(
                "algorithm_step_recovered",
                if self.thermal_model.loading != 0 {
                    Phase::WaitPath
                } else {
                    Phase::Controlling
                },
            );
            if !(self.renew_heater_owner_if_due(input.now_us, epoch)) {
                return;
            }
            return;
        }
        self.update_demand(&output);
        if !current(epoch) {
            self.stop_runtime("session_revoked", Phase::Disarmed);
            return;
        }
        let on_us = duty_on_duration_us(output.total_demand);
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
                return;
            }
            self.last_heater_on_us = on_us;
            self.have_heater_program = true;
        }
        self.thermal_model.previous_demand =
            (THERMAL_IDLE_DUTY + output.pid_demand) + output.feedforward_demand;
        self.thermal_model.previous_duty = (self.last_heater_on_us as f32) / (WINDOW_US as f32);
        self.thermal_model.previous_valid = u8::from(self.have_heater_program);
        if !(self.renew_heater_owner_if_due(input.now_us, epoch)) {
            return;
        }

        self.status.armed = u8::from(self.armed);
        self.status.engaged = 1;
        self.status.phase = Phase::Controlling as u8;
        self.status.control_mode = 1;
        self.status.steam_pid_demand = 0.0;
        copy_text(&mut self.status.reason, "controlling");
        self.changed();
    }
}
