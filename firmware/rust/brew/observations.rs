//! Coherent measurements under the data-plane lock. Observation publication
//! and the brew commit fence share the same state and identity rules.
#![forbid(unsafe_code)]
use super::input::fresh;
use crate::{
    pressure::Status as Pressure,
    recorder::same_id,
    snapshots::{
        Changes, DriveStop, Live, Measurements, Signals, StopCache, StopInput, StopRun, StopSample,
    },
};

#[cfg(any(test, target_arch = "xtensa", feature = "screen-host"))]
pub(crate) struct Sound {
    pub known: bool,
    pub lifecycle_epoch: u32,
    pub normal_brew_start_us: u64,
}

#[repr(C)]
pub(crate) struct Observations {
    pub(super) input: Signals,
    pub(super) pump: Measurements,
    pub(super) cache: StopCache,
    pub(super) powered_at_us: u64,
}

const _: () = assert!(
    size_of::<Observations>()
        == size_of::<Signals>()
            + size_of::<Measurements>()
            + size_of::<StopCache>()
            + size_of::<u64>()
);

fn next(value: &mut u32) -> u32 {
    *value = value.wrapping_add(1).max(1);
    *value
}

impl StopCache {
    pub(super) fn begin(&mut self, generation: u32, at: u64, cutoff: u32) -> u32 {
        // A workspace handoff can be delayed across a supervisor retry.
        // Compare serials under the data-plane lock, before clearing the
        // live publication. A client can reattach on the same generation.
        if self.run_active != 0 && (generation.wrapping_sub(self.run_generation) as i32) < 0 {
            return self.lifecycle_epoch;
        }
        self.run_generation = generation;
        self.admission_us = at;
        self.capture_sequence_cutoff = cutoff;
        self.run_active = 1;
        self.snapshot_published = 0;
        next(&mut self.lifecycle_epoch)
    }
    pub(super) fn invalidate(&mut self, generation: u32) -> u32 {
        if self.run_generation != generation
            || (self.run_active == 0 && self.snapshot_published == 0)
        {
            return 0;
        }
        self.run_active = 0;
        self.snapshot_published = 0;
        next(&mut self.lifecycle_epoch)
    }
    pub(super) fn run(&self) -> StopRun {
        StopRun {
            run_generation: self.run_generation,
            lifecycle_epoch: self.lifecycle_epoch,
            capture_sequence_cutoff: self.capture_sequence_cutoff,
            admission_us: self.admission_us,
            run_active: self.run_active,
        }
    }

    pub(super) fn publish(
        &mut self,
        prepared: &mut StopInput,
        generation: u32,
        epoch: u32,
        sampled: u64,
        changes: &mut Changes,
    ) {
        let old = &self.snapshot;
        if prepared.scale_sample_valid != 0 {
            changes.observation_changed |= (self.snapshot_published == 0
                || old.run_generation != prepared.run_generation
                || old.lifecycle_epoch != prepared.lifecycle_epoch
                || old.ready != prepared.ready
                || old.telemetry_gap_generation != prepared.telemetry_gap_generation)
                as u8;
            let same = old.scale_generation == prepared.scale_generation
                && old.scale_sequence == prepared.scale_sequence
                && old.scale_received_us == prepared.scale_received_us;
            changes.scale_changed =
                (!same || old.scale_sample_valid != prepared.scale_sample_valid) as u8;
            // Keep the first publication timestamp across repeated observations.
            prepared.scale_published_us = if same && old.scale_sample_valid != 0 {
                old.scale_published_us
            } else {
                sampled
            };
        } else {
            prepared.scale_published_us = 0;
            if self.snapshot_published == 0 || old.scale_sample_valid != 0 {
                changes.scale_changed = 1;
            }
        }
        if self.run_active != 0
            && self.run_generation == generation
            && self.lifecycle_epoch == epoch
            && prepared.run_generation == generation
            && prepared.lifecycle_epoch == epoch
        {
            self.snapshot = *prepared;
            self.snapshot.publication_generation = next(&mut self.publication_generation);
            self.snapshot_published = 1;
        }
    }
    pub(super) fn read(&self, generation: u32) -> Option<&StopInput> {
        (self.run_active != 0 && self.snapshot_published != 0 && self.run_generation == generation)
            .then_some(&self.snapshot)
    }
    pub(super) fn flow(&self, now: u64) -> Option<(i32, u64)> {
        let s = &self.snapshot;
        (s.scale_sample_valid != 0 && fresh(now, s.scale_received_us))
            .then_some((s.shot_reported_flow_cg_s, s.scale_received_us))
    }
}

impl StopInput {
    pub(super) fn prepare(
        &mut self,
        run: &StopRun,
        input: &Signals,
        live: &Live,
        target: &crate::snapshots::DriveTelemetry,
        scale: &StopSample,
    ) -> bool {
        if run.run_active == 0
            || run.run_generation == 0
            || run.lifecycle_epoch == 0
            || run.admission_us == 0
        {
            return false;
        }
        self.run_generation = run.run_generation;
        self.lifecycle_epoch = run.lifecycle_epoch;
        self.telemetry_gap_generation = input.telemetry_gap_generation;
        self.admission_us = run.admission_us;
        self.brew_input = *input;
        self.shot_live = *live;
        self.ready = (input.gicar_known != 0
            && input.lcc_known != 0
            && input.timer_known != 0
            && input.last_gicar_rx_us >= run.admission_us
            && input.last_lcc_rx_us >= run.admission_us
            && input.brew_button_rx_us >= run.admission_us) as u8;
        self.target_valid = target.target_valid;
        if target.target_valid != 0 {
            self.target_output_g = target.target;
        }
        self.profile_yield_requested = target.profile_yield_requested;
        if scale.valid != 0 {
            self.scale_sample_valid = 1;
            self.scale_received_us = scale.received_us;
            self.scale_generation = scale.generation;
            self.scale_sequence = scale.sequence;
            self.scale_address_type = scale.address_type;
            self.scale_address = scale.address;
            self.shot_reported_flow_cg_s = scale.reported_flow_cg_s;
        }
        true
    }
}

impl Observations {
    pub(crate) fn signals(&self) -> Signals {
        self.input
    }

    pub(crate) fn reset_input(&mut self) {
        self.input = Signals::EMPTY;
        self.powered_at_us = 0;
    }

    #[cfg(any(test, target_arch = "xtensa", feature = "screen-host"))]
    pub(crate) fn sound(&self, live: &Live) -> Sound {
        let p = &live.preinfusion;
        Sound {
            known: self.input.timer_known != 0 && self.cache.run_active != 0,
            lifecycle_epoch: self.cache.lifecycle_epoch,
            normal_brew_start_us: if live.phase == crate::recorder::constants::LIVE_MACHINE
                && p.failure_reason == 0
                && p.has_normal_brew_start_us != 0
                && p.normal_brew_start_us >= self.input.brew_rise_rx_us
            {
                p.normal_brew_start_us
            } else {
                0
            },
        }
    }

    #[cfg(any(target_arch = "xtensa", feature = "pump-host"))]
    pub(crate) fn matches(
        &self,
        live: &Live,
        view: &crate::snapshots::Snapshot,
        closing: bool,
    ) -> bool {
        let (a, b) = (&self.input, &view.input);
        let (m, n) = (&self.pump, &view.pump_measurements);
        let was = &view.shot_live;
        let (p, q) = (&live.preinfusion, &was.preinfusion);
        let identity = live.phase == was.phase
            && live.has_machine_end == was.has_machine_end
            && live.has_cup_onset == was.has_cup_onset
            && live.scale_flow_epoch == was.scale_flow_epoch
            && live.shot_scale_epoch == was.shot_scale_epoch
            && live.cup_onset_epoch == was.cup_onset_epoch
            && live.start_monotonic_us == was.start_monotonic_us
            && live.machine_end_us == was.machine_end_us
            && live.cup_onset_us == was.cup_onset_us
            && same_id(&live.shot_id, &was.shot_id)
            && p.bloom_start_us == q.bloom_start_us
            && p.bloom_end_us == q.bloom_end_us
            && p.normal_brew_start_us == q.normal_brew_start_us
            && p.failure_reason == q.failure_reason
            && p.stop_request_failed == q.stop_request_failed;
        let control = a.brew_button == b.brew_button
            && a.brew_rise_rx_us == b.brew_rise_rx_us
            && a.timer_known == b.timer_known
            && a.timer_state == b.timer_state
            && a.steam_mode_known == b.steam_mode_known
            && a.steam_mode == b.steam_mode
            && self.cache.run_generation == view.stop_input_run_generation
            && self.cache.lifecycle_epoch == view.stop_input_lifecycle_epoch;
        let stop = m.machine_stop_observed == n.machine_stop_observed
            && m.auto_stop_owner_id == n.auto_stop_owner_id
            && m.auto_stop_run_generation == n.auto_stop_run_generation
            && m.auto_stop_lifecycle_epoch == n.auto_stop_lifecycle_epoch
            && m.auto_stop_admitted_us == n.auto_stop_admitted_us
            && m.auto_stop_pending == n.auto_stop_pending
            && m.auto_stop_complete == n.auto_stop_complete;
        // A terminal decision still belongs to the same shot and stop.
        // It consumes no pressure or scale sequence that may have advanced.
        if closing || !identity || !control || !stop {
            return identity && control && stop;
        }
        live.scale_eligible == was.scale_eligible
            && live.has_last_weight_delta == was.has_last_weight_delta
            && (live.has_last_weight_delta == 0
                || live.last_weight_delta_cg == was.last_weight_delta_cg)
            && m.pressure_received_us == n.pressure_received_us
            && m.scale_received_us == n.scale_received_us
            && m.pressure_sequence == n.pressure_sequence
            && m.scale_generation == n.scale_generation
            && m.scale_sequence == n.scale_sequence
            && m.scale_flow_epoch == n.scale_flow_epoch
            && m.filtered_pressure_mbar == n.filtered_pressure_mbar
            && m.reported_flow_cg_s == n.reported_flow_cg_s
            && m.pressure_valid == n.pressure_valid
            && m.pressure_fresh == n.pressure_fresh
            && m.scale_valid == n.scale_valid
            && m.scale_flow_valid == n.scale_flow_valid
    }

    #[allow(clippy::too_many_arguments)]
    pub(super) fn publish(
        &mut self,
        previous: &mut Live,
        input: &Signals,
        live: &Live,
        at: u64,
        pressure: &Pressure,
        scale: &StopSample,
        stopped: bool,
        stop: &DriveStop,
        complete: bool,
    ) -> Changes {
        let old = &self.input;
        let changed = previous.phase != live.phase
            || !same_id(&previous.shot_id, &live.shot_id)
            || previous.completed.available != live.completed.available
            || previous.completed.sequence != live.completed.sequence
            || previous.has_last_weight_delta != live.has_last_weight_delta
            || (live.has_last_weight_delta != 0
                && previous.last_weight_delta_cg != live.last_weight_delta_cg)
            || previous.scale_quality_flags != live.scale_quality_flags
            || old.last_gicar_rx_us != input.last_gicar_rx_us
            || old.last_lcc_rx_us != input.last_lcc_rx_us
            || old.brew_button_rx_us != input.brew_button_rx_us
            || old.brew_button != input.brew_button
            || old.timer_state != input.timer_state
            || old.telemetry_gap_generation != input.telemetry_gap_generation;
        self.input = *input;
        *previous = *live;
        let m = &mut self.pump;
        m.captured_us = at;
        m.pressure_received_us = pressure.received_us;
        m.scale_received_us = scale.received_us;
        m.pressure_sequence = pressure.sample_sequence;
        m.scale_generation = scale.generation;
        m.scale_sequence = scale.sequence;
        m.scale_flow_epoch = scale.flow_epoch;
        m.filtered_pressure_mbar = pressure.filtered_pressure_millibar;
        m.reported_flow_cg_s = scale.reported_flow_cg_s;
        m.pressure_valid = pressure.sample_valid;
        m.pressure_fresh = pressure.sample_fresh;
        m.scale_valid = scale.valid;
        m.scale_flow_valid = scale.flow_valid;
        m.machine_stop_observed = stopped as u8;
        m.auto_stop_pending = stop.pending;
        m.auto_stop_complete = complete as u8;
        m.auto_stop_owner_id = stop.owner_id;
        m.auto_stop_run_generation = stop.run_generation;
        m.auto_stop_lifecycle_epoch = stop.lifecycle_epoch;
        m.auto_stop_admitted_us = stop.admitted_us;
        Changes {
            observation_changed: changed as u8,
            scale_changed: 0,
        }
    }
}
