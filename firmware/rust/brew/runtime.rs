//! The permanent brew worker owns one session, the three PID histories,
//! shot progression, the delay line, and its detached input snapshots.
//! A turn services at most one management request before running control.
use super::decide_output_stop as output_stop_calculate;
use super::{Config, Decision, Input, Output, Pid, Scratch, input, snapshots::*, steam::Gains};
use crate::thermal::live::{
    Model, coast, feedforward as thermal_feedforward, project as thermal_project,
    update as thermal_update,
};

mod constants;
mod cycle;
mod io;
mod lifecycle;
pub(crate) mod mail;
mod mail_adapter;
mod preheat;
mod steam;
mod thermal;

use super::steam::step_filtered as steam_pid_step_filtered;
use constants::*;
use io::{pid_step, reset};
use preheat::preheat_timer_allowed;
use thermal::{thermal_bloom_end_us, thermal_model_request, thermal_model_select_parameters};

#[derive(Clone, Copy, PartialEq, Eq)]
#[repr(u8)]
enum Phase {
    Stock,
    Disarmed,
    WaitIdle,
    WaitStart,
    WaitPath,
    ClaimPending,
    Controlling,
    Blocked,
}

#[derive(Clone, Copy, PartialEq, Eq)]
enum Warmup {
    Undecided,
    Heating,
    Coasting,
    Hold,
}

struct Work {
    input: Snapshot,
    stop: StopInput,
}

struct OutputStop {
    runout_cg: i32,
    learned_correction_cg: i32,
    target_cg: i32,
    delay_ms: u32,
    run_generation: u32,
    lifecycle_epoch: u32,
    threshold_reached: bool,
    scale: Scale,
}

impl OutputStop {
    const EMPTY: Self = Self {
        runout_cg: 0,
        learned_correction_cg: 0,
        target_cg: 0,
        delay_ms: 0,
        run_generation: 0,
        lifecycle_epoch: 0,
        threshold_reached: false,
        scale: Scale::EMPTY,
    };
}

struct Runtime {
    arm_session: [u8; 64],
    status: Status,
    pid: Pid,
    config: Config,
    steam_config: Gains,
    steam_pid: Pid,
    preheat_config: Gains,
    preheat_pid: Pid,
    preheat_warmup_stage: Warmup,
    preheat_maintenance_until_us: u64,
    preheat_power_epoch_us: u64,
    preheat_power_epoch_seen: bool,
    preheat_cold_sample_pending: bool,
    preheat_cold_epoch_eligible: bool,
    armed: bool,
    brew_enabled: bool,
    steam_enabled: bool,
    preheat_enabled: bool,
    claimed: bool,
    button_intercept_claimed: bool,
    output_claimed: bool,
    path_on: bool,
    cleaning_handoff_done: bool,
    idle_ready: bool,
    reset_after_us: u64,
    shot_active: bool,
    pending_shot_stop_reason: &'static str,
    pending_shot_stop_phase: Phase,
    recorder_started: bool,
    recorder_terminal_pending: bool,
    recorder_terminal_kind: u8,
    recorder_terminal_status: u8,
    recorder_terminal_close_reason: u8,
    recorder_terminal_reason: [u8; 64],
    recorder_terminal_at_us: u64,
    flush_active: bool,
    arm_epoch: u32,
    request_us: u64,
    shot_start_us: u64,
    first_pump_on_us: u64,
    window_start_us: u64,
    last_renew_us: u64,
    last_button_renew_us: u64,
    last_output_renew_us: u64,
    last_session_renew_us: u64,
    last_control_sample_rx_us: u64,
    gap_generation: u32,
    last_brew_rise_us: u64,
    last_resolved_brew_press_us: u64,
    machine_events: crate::transport::capture::subscription::Buttons,
    machine_event_cursor: u32,
    machine_event_cursor_valid: bool,
    machine_event_lost_seen: u32,
    machine_event_lost_seen_valid: bool,
    previous_step_end_us: u64,
    interval_total_us: u64,
    interval_count: u32,
    last_heater_on_us: u32,
    have_heater_program: bool,
    last_pid_demand: f32,
    output_stop: OutputStop,
    thermal_model: Model,
    bloom_active: bool,
    iteration_bridge_us: u64,
    #[cfg(feature = "brew-host")]
    thermal_projection_calculations: u32,
}
impl Runtime {
    const EMPTY: Self = Self {
        arm_session: [0; 64],
        status: Status::EMPTY,
        pid: Pid::EMPTY,
        config: Config::EMPTY,
        steam_config: Gains::STEAM,
        steam_pid: Pid::EMPTY,
        preheat_config: Gains::PREHEAT,
        preheat_pid: Pid::EMPTY,
        preheat_warmup_stage: Warmup::Undecided,
        preheat_maintenance_until_us: 0,
        preheat_power_epoch_us: 0,
        preheat_power_epoch_seen: false,
        preheat_cold_sample_pending: false,
        preheat_cold_epoch_eligible: false,
        armed: false,
        brew_enabled: false,
        steam_enabled: false,
        preheat_enabled: false,
        claimed: false,
        button_intercept_claimed: false,
        output_claimed: false,
        path_on: false,
        cleaning_handoff_done: false,
        idle_ready: false,
        reset_after_us: 0,
        shot_active: false,
        pending_shot_stop_reason: "",
        pending_shot_stop_phase: Phase::Stock,
        recorder_started: false,
        recorder_terminal_pending: false,
        recorder_terminal_kind: 0,
        recorder_terminal_status: 0,
        recorder_terminal_close_reason: 0,
        recorder_terminal_reason: [0; 64],
        recorder_terminal_at_us: 0,
        flush_active: false,
        arm_epoch: 0,
        request_us: 0,
        shot_start_us: 0,
        first_pump_on_us: 0,
        window_start_us: 0,
        last_renew_us: 0,
        last_button_renew_us: 0,
        last_output_renew_us: 0,
        last_session_renew_us: 0,
        last_control_sample_rx_us: 0,
        gap_generation: 0,
        last_brew_rise_us: 0,
        last_resolved_brew_press_us: 0,
        machine_events: crate::transport::capture::subscription::Buttons::EMPTY,
        machine_event_cursor: 0,
        machine_event_cursor_valid: false,
        machine_event_lost_seen: 0,
        machine_event_lost_seen_valid: false,
        previous_step_end_us: 0,
        interval_total_us: 0,
        interval_count: 0,
        last_heater_on_us: 0,
        have_heater_program: false,
        last_pid_demand: 0.0,
        output_stop: OutputStop::EMPTY,
        thermal_model: Model::EMPTY,
        bloom_active: false,
        iteration_bridge_us: 0,
        #[cfg(feature = "brew-host")]
        thermal_projection_calculations: 0,
    };
}

impl Runtime {
    fn preheat_warmup_consume(&mut self) {
        if self.preheat_warmup_stage == Warmup::Heating
            || self.preheat_warmup_stage == Warmup::Coasting
        {
            self.preheat_warmup_stage = Warmup::Hold;
        }
    }

    fn preheat_warmup_cancel_epoch(&mut self) {
        self.preheat_warmup_stage = Warmup::Hold;
        self.preheat_cold_sample_pending = false;
        self.preheat_cold_epoch_eligible = false;
    }
}

impl Runtime {
    fn initialize(&mut self, reason: &str) {
        self.status.steam_target_temperature_c = self.steam_config.target;
        self.status.sensor_age_ms = u32::MAX;
        copy_text(&mut self.status.reason, reason);
    }

    fn changed(&mut self) {
        self.status.sequence = self.status.sequence.wrapping_add(2);
    }

    fn set_reason(&mut self, reason: &str, phase: Phase) {
        self.status.phase = phase as u8;
        copy_text(&mut self.status.reason, reason);
        self.changed();
    }

    fn record_last_stop(&mut self, reason: &str, stop_us: u64) {
        if self.request_us == 0 && !self.shot_active {
            return;
        }
        let stop = &mut self.status.last_stop;
        *stop = LastStop::EMPTY;
        copy_text(&mut stop.reason, reason);
        stop.monotonic_us = stop_us;
        stop.requested_monotonic_us = if self.thermal_model.requested != 0 {
            self.thermal_model.requested
        } else {
            self.request_us
        };
        stop.recorder_started = self.recorder_started.into();
        stop.first_pump_on_us = self.first_pump_on_us;
    }

    fn publish_path_output(&mut self, bloom_active: bool) {
        let owner = self.output_claimed && !self.cleaning_handoff_done;
        let on = owner && self.path_on;
        self.status.brew_path_owner_active = owner.into();
        self.status.brew_path_pump_on = (on && !bloom_active).into();
        self.status.brew_path_valve_on = on.into();
        self.status.brew_path_flushing = (on && self.flush_active).into();
        self.changed();
    }

    fn applied_duty(&self) -> f32 {
        if self.have_heater_program {
            self.last_heater_on_us as f32 / WINDOW_US as f32
        } else {
            0.0
        }
    }

    fn update_demand(&mut self, output: &Output) {
        self.status.pid_demand = output.pid_demand;
        self.status.feedforward_demand = output.feedforward_demand;
        self.status.total_demand = output.total_demand;
        self.status.estimated_flow_ml_s = output.estimated_flow_ml_s;
        self.changed();
    }

    fn record_bridge_call(&mut self, started_us: u64) {
        self.iteration_bridge_us = self
            .iteration_bridge_us
            .saturating_add(io::now().saturating_sub(started_us));
    }

    fn consume_machine_events(
        &mut self,
        input: &Signals,
        backlog: &mut bool,
        brew_rise_us: &mut u64,
    ) -> &'static str {
        if !self.machine_event_cursor_valid {
            self.machine_event_cursor = input.machine_event_sequence;
            self.machine_event_cursor_valid = true;
            self.machine_events.reset();
        }
        let cursor = self.machine_event_cursor;
        let Some(batch) = io::with_events(cursor, |batch| self.machine_events.read(batch, cursor))
        else {
            return "native_event_ring_unavailable";
        };
        if batch.lost {
            self.machine_event_cursor = batch.newest;
            self.machine_events.reset();
            return "telemetry_gap";
        }
        if !batch.valid {
            self.machine_event_cursor = batch.newest;
            self.machine_events.reset();
            return "machine_event_invalid";
        }
        self.machine_event_cursor = if batch.gap { batch.newest } else { batch.next };
        *brew_rise_us = batch.rise;
        if batch.gap || batch.button != 0 {
            self.machine_events.reset();
            return match batch.button {
                1 => "steam_button_event",
                2 => "hot_water_button_event",
                _ => "telemetry_gap",
            };
        }
        *backlog = batch.next < batch.newest;
        ""
    }

    fn turn(&mut self, work: &mut Work, scratch: &mut Scratch) {
        self.iteration_bridge_us = 0;
        let start = io::now();
        if let Some(command) = io::take_command() {
            let result = self.execute_command(work, &command);
            self.status.command_id = command.request_id;
            self.status.command_result = result;
            self.changed();
            command.complete(&self.status);
        }
        self.cycle(work, scratch);
        let duration = io::now().saturating_sub(start);
        self.status.last_cycle_us = duration;
        self.status.max_cycle_us = self.status.max_cycle_us.max(duration);
        self.status.last_bridge_us = self.iteration_bridge_us;
        self.status.max_bridge_us = self.status.max_bridge_us.max(self.iteration_bridge_us);
        self.changed();
        io::publish(&self.status);
    }
}

fn current(epoch: u32) -> bool {
    epoch == io::epoch()
}

fn duty_on_duration_us(duty: f32) -> u32 {
    (duty.clamp(0.0, 1.0) * WINDOW_US as f32 + 0.5) as u32
}

fn thermal_close_reason_for_stop(reason: &str) -> u8 {
    match reason {
        "manual_stop" | "weight_stop" | "profile_finish" => 0,
        "steam_button_event" | "steam_mode" | "steam_input_unsafe" | "steam_override_disabled" => 3,
        "hot_water_button_event" | "hot_water" => 4,
        "cleaning_cycle" => 5,
        "telemetry_gap" | "timer_state_uncertain" | "machine_power_lost" | "power_change" => 6,
        _ => 7,
    }
}

fn text(src: &[u8]) -> &[u8] {
    src.split(|x| *x == 0).next().unwrap_or_default()
}

fn copy_text(dst: &mut [u8], src: impl AsRef<[u8]>) {
    dst.fill(0);
    if let Some((_, body)) = dst.split_last_mut() {
        for (byte, value) in body.iter_mut().zip(src.as_ref()) {
            *byte = *value;
        }
    }
}

use input::reason as safety_name;
