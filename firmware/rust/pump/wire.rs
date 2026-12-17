//! Freeze the values stored at the two ends of a capture. Reserved V1
//! fields stay zero even when the live controller gains new settings.
#![forbid(unsafe_code)]
use crate::snapshots::{DebugSnapshot, SnapshotWire};
pub(crate) const VERSION: u16 = 1;
pub(crate) const READY: u8 = 2;

impl DebugSnapshot {
    pub(crate) fn record(&self, decisions: u32, commands: u32) -> SnapshotWire {
        SnapshotWire {
            format_version: self.format_version,
            flags: self.flags,
            runtime_id: self.runtime_id,
            recipe_revision: self.recipe_revision,
            flow_revision: self.flow_revision,
            model_revision: self.model_revision,
            shot_start_us: self.shot_start_us,
            captured_us: self.captured_us,
            delay_ms: self.settings.delay,
            max_pressure_mbar: self.settings.max_pressure,
            drive_slew_percent_per_s: 0.0,
            drive_exponent: self.settings.exponent,
            pressure_coefficient_per_bar: self.settings.coefficient,
            delay_learning_rate: self.settings.rate,
            log_flow_observation_noise_sd: self.settings.noise,
            posterior_process_noise_per_shot: 0.0,
            flow_valid: self.model.flow_valid,
            pressure_valid: self.model.pressure_valid,
            flow_cg_s: self.model.flow,
            pressure_mbar: self.model.pressure,
            independent_observations: self.posterior.independent,
            delay_observations: self.posterior.observations,
            completed_shots: self.posterior.shots,
            dropped_decisions: decisions,
            dropped_commands: commands,
            posterior_delay_ms: self.posterior.delay,
            posterior_mean_drive_exponent: self.posterior.exponent,
            posterior_mean_pressure_coefficient_per_bar: self.posterior.coefficient,
            covariance_nn: self.posterior.nn,
            covariance_nk: self.posterior.nk,
            covariance_kk: self.posterior.kk,
            delay_log_evidence: self.posterior.evidence,
        }
    }
}
