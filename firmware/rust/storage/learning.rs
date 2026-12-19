//! Learning is durable only after COMMIT. Repeated shot notifications
//! return the previous result. A reset keeps the last trained shot ID.
#![forbid(unsafe_code)]
use super::{
    recipes::entity,
    sqlite_adapter::{Cursor, Store},
};
use crate::{
    recorder::same_id,
    snapshots::{ModelFit, StopLearning, StopUpdate, TemperatureLearning},
};
use core::ffi::CStr;
include!(concat!(env!("OUT_DIR"), "/learning_constants.rs"));
const RANGE: i32 = 25;
const FULL: i32 = 13;
const CORRUPT: i32 = 11;
type Result<T = ()> = core::result::Result<T, i32>;

fn copy(dest: &mut [u8], src: &[u8]) {
    dest.fill(0);
    for (to, &b) in dest.iter_mut().zip(src) {
        if b == 0 {
            break;
        }
        *to = b;
    }
}

fn key_valid(key: &[u8], allow_empty: bool) -> bool {
    for (i, &byte) in key.iter().enumerate() {
        match byte {
            0 => return allow_empty || i > 0,
            32..=126 => (),
            _ => return false,
        }
    }
    false
}

impl Cursor<'_> {
    fn bounded<T: TryFrom<i64>>(&self, n: i32, min: i64, max: i64) -> Option<T> {
        let value = self.column(n);
        if value < min || value > max {
            return None;
        }
        T::try_from(value).ok()
    }
    fn field<T: TryFrom<i64>>(&self, n: i32) -> Option<T> {
        T::try_from(self.column(n)).ok()
    }
}

impl Store {
    fn learning_row(
        &mut self,
        query: &CStr,
        op: &CStr,
        validation: &CStr,
        decode: impl FnOnce(&mut Cursor<'_>) -> Option<()>,
    ) -> Result {
        let valid = self.statement(query, op, op, |row| {
            Ok(!row.next()? || decode(row).is_some())
        })?;
        if valid {
            Ok(())
        } else {
            Err(self.failed(validation, CORRUPT))
        }
    }
    pub(super) fn load_stop(&mut self, s: &mut StopLearning) -> Result {
        s.schema_version = 1;
        self.learning_row(
            READ_STOP,
            c"read stop learning state",
            c"validate stop learning state",
            |q| {
                if q.column(0) != 1
                    || !q.copy_text(2, &mut s.profile_key)
                    || !q.copy_text(4, &mut s.last_trained_shot_id)
                {
                    return None;
                }
                s.revision = q.bounded(1, 1, u32::MAX.into())?;
                s.correction_cg = q.bounded(3, -300, 300)?;
                s.available = 1;
                Some(())
            },
        )
    }

    pub(super) fn stop_update(
        &mut self,
        s: &mut StopLearning,
        key: &[u8],
        update: Option<&StopUpdate>,
    ) -> Result {
        if !key_valid(key, update.is_none())
            || update
                .is_some_and(|u| !entity(&u.shot_id) || u.target_cg <= 0 || u.final_yield_cg < 0)
        {
            return Err(RANGE);
        }
        self.write_transaction(|db| {
            db.load_stop(s)?;
            if let Some(u) = update {
                if s.available != 0 && same_id(&s.last_trained_shot_id, &u.shot_id) {
                    return Ok(());
                }
                let base = if s.available != 0 && same_id(&s.profile_key, key) {
                    s.correction_cg
                } else {
                    0
                };
                let error = (u.final_yield_cg - u.target_cg).clamp(-100, 100);
                let delta = (error + 2 * error.signum()) / 4;
                s.correction_cg = (base + delta).clamp(-300, 300);
                copy(&mut s.last_trained_shot_id, &u.shot_id);
            } else {
                s.correction_cg = 0;
            }
            s.available = 1;
            s.revision = s.revision.checked_add(1).ok_or(FULL)?;
            copy(&mut s.profile_key, key);
            db.statement(
                WRITE_STOP,
                c"prepare stop learning state write",
                c"write stop learning state",
                |q| {
                    q.int(1, s.revision.into());
                    q.text(2, &s.profile_key);
                    q.int(3, s.correction_cg.into());
                    q.text(4, &s.last_trained_shot_id);
                    q.write()
                },
            )
        })
    }

    pub(super) fn load_temperature(&mut self, s: &mut TemperatureLearning) -> Result {
        s.seed();
        self.learning_row(
            READ_MODEL,
            c"read temperature learning state",
            c"validate temperature learning state",
            |q| {
                if q.column(0) != 1
                    || !q.copy_text(2, &mut s.profile_key)
                    || !q.copy_text(4, &mut s.last_trained_shot_id)
                    || !q.copy_text(21, &mut s.thermal_fit_shot_id)
                    || !q.copy_text(22, &mut s.thermal_fit_recipe_id)
                {
                    return None;
                }
                s.revision = q.bounded(1, 1, u32::MAX.into())?;
                s.multiplier_ppm = q.bounded(3, 500_000, 1_250_000)?;
                s.last_target_milli_c = q.bounded(5, -50_000, 200_000)?;
                s.last_mean_error_milli_c = q.bounded(6, -200_000, 200_000)?;
                s.last_peak_temperature_milli_c = q.bounded(7, -50_000, 200_000)?;
                s.last_change_ppm = q.bounded(8, -30_000, 30_000)?;
                s.last_sample_count = q.field(9)?;
                s.last_saturation_permille = q.bounded(10, 0, 1000)?;
                s.last_duration_us = q.field(11)?;
                s.update_reason = q.field(12)?;
                s.thermal_model_available = q.bounded(13, 0, 1)?;
                s.heater_gain_micro_c_s = q.bounded(14, 1, u32::MAX.into())?;
                s.heater_delay_ms = q.bounded(15, 0, 30_000)?;
                s.thermal_fit_rmse_milli_c = q.bounded(16, 0, i32::MAX.into())?;
                s.thermal_fit_support_count = q.field(17)?;
                s.thermal_fit_sample_count = q.field(18)?;
                s.thermal_fit_delay_grid_index = q.bounded(19, 0, 30)?;
                s.thermal_fit_reason = q.bounded(20, 0, DELAY_UNIDENTIFIABLE.into())?;
                s.thermal_fit_recipe_revision = q.field(23)?;
                s.available = 1;
                Some(())
            },
        )
    }

    pub(super) fn update_temperature(
        &mut self,
        s: &mut TemperatureLearning,
        fit: Option<&ModelFit>,
        key: &[u8],
    ) -> Result {
        if !key_valid(key, true) || fit.is_some_and(|f| !f.admissible()) {
            return Err(RANGE);
        }
        self.write_transaction(|db| {
            db.load_temperature(s)?;
            if let Some(f) = fit {
                if same_id(&s.thermal_fit_shot_id, &f.shot_id) {
                    return Ok(());
                }
                s.promote(f);
            } else {
                let last = s.last_trained_shot_id;
                let rev = s.revision;
                *s = TemperatureLearning::EMPTY;
                s.seed();
                s.available = 1;
                s.revision = rev;
                s.last_trained_shot_id = last;
                copy(&mut s.profile_key, key);
            }
            s.revision = s.revision.checked_add(1).ok_or(FULL)?;
            db.statement(
                WRITE_MODEL,
                c"prepare temperature learning state write",
                c"write temperature learning state",
                |q| {
                    q.int(1, s.revision.into());
                    q.text(2, &s.profile_key);
                    q.int(3, s.multiplier_ppm.into());
                    q.text(4, &s.last_trained_shot_id);
                    q.int(5, s.last_target_milli_c.into());
                    q.int(6, s.last_mean_error_milli_c.into());
                    q.int(7, s.last_peak_temperature_milli_c.into());
                    q.int(8, s.last_change_ppm.into());
                    q.int(9, s.last_sample_count.into());
                    q.int(10, s.last_saturation_permille.into());
                    q.int(11, s.last_duration_us as i64);
                    q.int(12, s.update_reason.into());
                    q.int(13, s.thermal_model_available.into());
                    q.int(14, s.heater_gain_micro_c_s.into());
                    q.int(15, s.heater_delay_ms.into());
                    q.int(16, s.thermal_fit_rmse_milli_c.into());
                    q.int(17, s.thermal_fit_support_count.into());
                    q.int(18, s.thermal_fit_sample_count.into());
                    q.int(19, s.thermal_fit_delay_grid_index.into());
                    q.int(20, s.thermal_fit_reason.into());
                    q.text(21, &s.thermal_fit_shot_id);
                    q.text(22, &s.thermal_fit_recipe_id);
                    q.int(23, s.thermal_fit_recipe_revision.into());
                    q.write()
                },
            )
        })
    }
}
impl ModelFit {
    fn promotes(&self) -> bool {
        matches!(self.reason, ACCEPTED | DELAY_UNIDENTIFIABLE)
    }
    fn admissible(&self) -> bool {
        entity(&self.shot_id)
            && entity(&self.recipe_id)
            && self.recipe_revision != 0
            && self.reason <= DELAY_UNIDENTIFIABLE
            && self.delay_grid_index <= 30
            && self.rmse_milli_c >= 0
            && (!self.promotes()
                || (self.heater_gain_micro_c_s != 0
                    && self.heater_delay_ms <= 30_000
                    && self.sample_count > 2))
    }
}
impl TemperatureLearning {
    fn seed(&mut self) {
        self.schema_version = 1;
        self.multiplier_ppm = 1_000_000;
        self.heater_gain_micro_c_s = SEED_GAIN_MICRO_C_S;
        self.heater_delay_ms = SEED_DELAY_MS;
    }
    fn promote(&mut self, f: &ModelFit) {
        self.thermal_fit_reason = f.reason;
        self.thermal_fit_support_count = f.support_count;
        self.thermal_fit_sample_count = f.sample_count;
        self.thermal_fit_rmse_milli_c = f.rmse_milli_c;
        self.thermal_fit_delay_grid_index = f.delay_grid_index;
        self.thermal_fit_recipe_revision = f.recipe_revision;
        copy(&mut self.thermal_fit_shot_id, &f.shot_id);
        copy(&mut self.thermal_fit_recipe_id, &f.recipe_id);
        copy(&mut self.profile_key, MODEL_KEY);
        if f.promotes() {
            self.available = 1;
            self.thermal_model_available = 1;
            self.multiplier_ppm = 1_000_000;
            self.heater_gain_micro_c_s = f.heater_gain_micro_c_s;
            // An unidentifiable delay may promote the gain only.
            if f.reason == ACCEPTED {
                self.heater_delay_ms = f.heater_delay_ms;
            }
            copy(&mut self.last_trained_shot_id, &f.shot_id);
        }
    }
}

const READ_STOP: &CStr = c"SELECT schema_version,revision,profile_key,correction_cg,\
    last_trained_shot_id FROM stop_learning_state WHERE id=1";
const WRITE_STOP: &CStr = c"INSERT OR REPLACE INTO stop_learning_state(id,schema_version,\
    revision,profile_key,correction_cg,last_trained_shot_id)\
     VALUES(1,1,?,?,?,?)";
const READ_MODEL: &CStr = c"SELECT schema_version,revision,profile_key,multiplier_ppm,\
    last_trained_shot_id,last_target_milli_c,last_mean_error_milli_c,\
    last_peak_temperature_milli_c,last_change_ppm,last_sample_count,\
    last_saturation_permille,last_duration_us,update_reason,\
    thermal_model_available,heater_gain_micro_c_s,heater_delay_ms,\
    thermal_fit_rmse_milli_c,thermal_fit_support_count,\
    thermal_fit_sample_count,thermal_fit_delay_grid_index,\
    thermal_fit_reason,thermal_fit_shot_id,thermal_fit_recipe_id,\
    thermal_fit_recipe_revision \
    FROM temperature_learning_state WHERE id=1";
const WRITE_MODEL: &CStr = c"INSERT OR REPLACE INTO temperature_learning_state(id,schema_version,\
    revision,profile_key,multiplier_ppm,last_trained_shot_id,\
    last_target_milli_c,last_mean_error_milli_c,\
    last_peak_temperature_milli_c,last_change_ppm,last_sample_count,\
    last_saturation_permille,last_duration_us,update_reason,\
    thermal_model_available,heater_gain_micro_c_s,heater_delay_ms,\
    thermal_fit_rmse_milli_c,thermal_fit_support_count,\
    thermal_fit_sample_count,thermal_fit_delay_grid_index,\
    thermal_fit_reason,thermal_fit_shot_id,thermal_fit_recipe_id,\
    thermal_fit_recipe_revision)\
     VALUES(1,1,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)";
