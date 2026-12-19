//! One projection of the two learning records, protected by the data-plane
//! lock. Multiple queued updates can contribute to one pending flag.
#![forbid(unsafe_code)]
#[cfg(any(feature = "machine-host", target_arch = "xtensa"))]
use crate::snapshots::StopLearning;
#[cfg(any(feature = "delivery-host", target_arch = "xtensa"))]
use crate::snapshots::TemperatureLearning;
use crate::snapshots::{Learning, StopStatus};
#[cfg(any(feature = "delivery-host", target_arch = "xtensa"))]
use core::ffi::CStr;

pub(crate) struct Corrections {
    pub(super) stop: StopStatus,
    pub(super) thermal: Learning,
    #[cfg(any(feature = "machine-host", target_arch = "xtensa"))]
    writes: u32,
    #[cfg(any(feature = "delivery-host", target_arch = "xtensa"))]
    resets: u32,
    #[cfg(any(feature = "delivery-host", target_arch = "xtensa"))]
    latest_reset: u32,
}
const _: () = assert!(size_of::<Corrections>() <= 896);

#[cfg(any(feature = "delivery-host", target_arch = "xtensa"))]
fn text(out: &mut [u8; 128], error: Option<&CStr>) {
    let src = error.map_or(&[][..], CStr::to_bytes);
    for (a, b) in out.iter_mut().zip(src).take(127) {
        *a = *b;
    }
    out[src.len().min(127)] = 0;
}

impl Corrections {
    pub(super) const EMPTY: Self = Self {
        stop: StopStatus::EMPTY,
        thermal: Learning {
            reset_epoch: 1,
            ..Learning::EMPTY
        },
        #[cfg(any(feature = "machine-host", target_arch = "xtensa"))]
        writes: 0,
        #[cfg(any(feature = "delivery-host", target_arch = "xtensa"))]
        resets: 0,
        #[cfg(any(feature = "delivery-host", target_arch = "xtensa"))]
        latest_reset: 0,
    };
    pub(crate) fn invalidate(&mut self) {
        let t = &mut self.thermal;
        t.reset_epoch = t.reset_epoch.wrapping_add(1).max(1);
    }

    #[cfg(any(feature = "machine-host", target_arch = "xtensa"))]
    fn reset(&mut self, job: u32) {
        self.invalidate();
        self.thermal.reset_pending = 1;
        self.latest_reset = job;
    }

    #[cfg(any(feature = "machine-host", target_arch = "xtensa"))]
    pub(super) fn unavailable(&mut self) {
        self.reset(0);
        text(
            &mut self.thermal.error,
            Some(c"temperature learning reset unavailable"),
        );
    }

    #[cfg(any(feature = "machine-host", target_arch = "xtensa"))]
    pub(super) fn reserve(
        &mut self,
        kind: super::request::Category,
        job: u32,
    ) -> Result<(), &'static CStr> {
        use super::request::Category::*;
        if kind == Temperature {
            self.reset(job);
        }
        let (count, pending, err, exhausted) = match kind {
            Stop => (
                &mut self.writes,
                &mut self.stop.pending,
                &mut self.stop.error,
                c"stop learning pending counter exhausted",
            ),
            Temperature => (
                &mut self.resets,
                &mut self.thermal.pending,
                &mut self.thermal.error,
                c"temperature learning pending counter exhausted",
            ),
            _ => return Ok(()),
        };
        let Some(next) = count.checked_add(1) else {
            text(err, Some(exhausted));
            return Err(exhausted);
        };
        *count = next;
        *pending = 1;
        err[0] = 0;
        Ok(())
    }

    #[cfg(any(feature = "machine-host", target_arch = "xtensa"))]
    pub(super) fn stop(
        &mut self,
        state: Option<&StopLearning>,
        error: Option<&CStr>,
        receipt: bool,
    ) {
        let s = &mut self.stop;
        if receipt {
            self.writes = self.writes.saturating_sub(1);
        }
        s.pending = (self.writes != 0).into();
        if let Some(v) = state {
            s.loaded = 1;
            s.available = v.available;
            s.revision = v.revision;
            if v.available != 0 {
                s.correction_cg = v.correction_cg;
                s.profile_key = v.profile_key;
                s.last_trained_shot_id = v.last_trained_shot_id;
            } else {
                s.correction_cg = 0;
                s.profile_key.fill(0);
                s.last_trained_shot_id.fill(0);
            }
        } else if !receipt {
            s.loaded = 0;
        }
        text(&mut s.error, error);
    }

    #[cfg(any(feature = "delivery-host", target_arch = "xtensa"))]
    pub(super) fn fit(&mut self, state: Result<&TemperatureLearning, &CStr>) {
        // A reset can arrive while a fit is inside SQLite. Never replace
        // its fence or diagnostic with the result of that older fit.
        if self.thermal.reset_pending == 0 {
            match state {
                Ok(model) => self.temperature(Some(model), None, None, true),
                Err(message) => text(&mut self.thermal.error, Some(message)),
            }
        }
    }

    #[cfg(any(feature = "delivery-host", target_arch = "xtensa"))]
    pub(super) fn temperature(
        &mut self,
        state: Option<&TemperatureLearning>,
        error: Option<&CStr>,
        receipt: Option<u32>,
        loaded: bool,
    ) {
        let t = &mut self.thermal;
        // A reopen can read the durable revision of a superseded fit.
        // Only a reset receipt can resolve that fence and its diagnostic.
        if receipt.is_none() && t.reset_pending != 0 {
            return;
        }
        // The last reset requested can fail while an older job is in
        // SQLite. Drain every receipt and publish durable state, but only
        // the matching job can resolve that fence or replace its error.
        if let Some(id) = receipt {
            self.resets = self.resets.saturating_sub(1);
            if id == self.latest_reset && state.is_some() {
                t.reset_pending = 0;
            }
        }
        t.pending = (self.resets != 0).into();
        t.loaded = (loaded || (receipt.is_some() && t.loaded != 0)).into();
        if let Some(v) = state {
            t.revision = v.revision;
            t.thermal_model_available = v.thermal_model_available;
            t.thermal_fit_reason = v.thermal_fit_reason;
            t.thermal_fit_support_count = v.thermal_fit_support_count;
            t.heater_gain_micro_c_s = v.heater_gain_micro_c_s;
            t.heater_delay_ms = v.heater_delay_ms;
            t.thermal_fit_rmse_milli_c = v.thermal_fit_rmse_milli_c;
            t.thermal_fit_sample_count = v.thermal_fit_sample_count;
            t.thermal_fit_delay_grid_index = v.thermal_fit_delay_grid_index;
            t.thermal_fit_recipe_revision = v.thermal_fit_recipe_revision;
            t.thermal_fit_shot_id = v.thermal_fit_shot_id;
            t.thermal_fit_recipe_id = v.thermal_fit_recipe_id;
            if v.thermal_model_available != 0 {
                t.profile_key = v.profile_key;
            } else {
                t.profile_key.fill(0);
            }
        }
        if receipt.is_none_or(|id| id == self.latest_reset) {
            text(&mut t.error, error);
        }
    }
}
