use super::*;

pub(super) fn thermal_model_select_parameters(model: &mut Model, learned: &Learning) {
    model.heater_delay = THERMAL_HEATER_DELAY_SEED_US;
    model.heater_tau = THERMAL_HEATER_TAU_SEED_US;
    model.water_delay = THERMAL_WATER_DELAY_SEED_US;
    model.water_tau = THERMAL_WATER_TAU_SEED_US;
    model.gain = THERMAL_HEATER_GAIN_C_S;
    model.configured = 1;
    model.learned = 0;
    if learned.thermal_model_available != 0
        && learned.heater_delay_ms <= 30000
        && learned.heater_gain_micro_c_s != 0
    {
        model.heater_delay = learned.heater_delay_ms * 1000;
        model.gain = (learned.heater_gain_micro_c_s as f32) / 1000000.0;
        model.learned = 1;
    }
}

pub(super) fn thermal_model_request(
    model: &mut Model,
    request: Option<&Request>,
    learned: &Learning,
    config: &Config,
    shot_active: bool,
) {
    let Some(request) = request.filter(|r| r.valid != 0) else {
        if !shot_active {
            model.active = 0;
            model.loading = 0;
            model.requested = 0;
            model.admission = 0;
            model.start = 0;
            model.end = 0;
            model.latched = 0;
            model.cached = 0;
            model.recipe[0] = 0;
        }
        return;
    };
    // A changed target must be reflected even within the same request.
    model.target = if request.target_temperature_c > 0.0 && request.target_temperature_c.is_finite()
    {
        request.target_temperature_c
    } else {
        config.target_temperature_c
    } + config.e_c;
    if model.active == 0 || text(&model.recipe) != text(&request.shot_id) {
        model.cached = 0;
        model.active = 1;
        model.loading = 0;
        model.requested = request.requested_us;
        model.admission = request.admission_us;
        model.start = 0;
        model.end = 0;
        thermal_model_select_parameters(model, learned);
        model.revision = request.recipe_revision;
        model.output = request.target_output_g;
        model.time = request.target_time_s;
        model.bloom = request.bloom_duration_s;
        model.planned_water = if config.flow_ml_s.is_finite() && config.flow_ml_s > 0.0 {
            config.flow_ml_s
        } else {
            1.3
        };
        model.preinfusion = request.preinfusion_enabled;
        copy_text(&mut model.recipe, text(&request.shot_id));
        model.latched = 0;
    } else {
        if request.admission_us > model.admission {
            model.admission = request.admission_us;
            model.cached = 0;
        }
        model.loading = u8::from(model.admission != 0 && !shot_active);
    }
}

pub(super) fn thermal_bloom_end_us(live: &Live, bloom_duration_s: f32) -> u64 {
    if live.preinfusion.has_bloom_start_us == 0 || live.preinfusion.bloom_start_us == 0 {
        return 0;
    }
    if live.preinfusion.has_bloom_end_us != 0 && live.preinfusion.bloom_end_us != 0 {
        return live.preinfusion.bloom_end_us;
    }
    if !bloom_duration_s.is_finite() || bloom_duration_s <= 0.0 {
        return 0;
    }
    let duration_us = (bloom_duration_s * 1000000.0) as u64;
    live.preinfusion.bloom_start_us.saturating_add(duration_us)
}

impl Runtime {
    pub(super) fn thermal_model_update(
        &mut self,
        input: &Signals,
        snapshot: &Snapshot,
        bloom_active: bool,
    ) {
        let model = &mut self.thermal_model;
        if input.now_us == 0
            || input.sensor_rx_us == 0
            || input.sensor_rx_us > input.now_us
            || (input.now_us - input.sensor_rx_us) > THERMAL_MAX_INPUT_AGE_US
            || !input.sensor_temperature_c.is_finite()
        {
            return;
        }
        if model.configured == 0 {
            thermal_model_select_parameters(model, &snapshot.temperature_learning);
        }
        let request_owner_active = self.shot_active || model.loading != 0;
        thermal_model_request(
            model,
            request_owner_active.then_some(&snapshot.native_request),
            &snapshot.temperature_learning,
            &self.config,
            self.shot_active,
        );
        let owner = self.output_claimed && !self.cleaning_handoff_done;
        let native_path = owner && self.path_on;
        let pump_on = if owner {
            native_path && !bloom_active
        } else {
            input.pump != 0 && input.valve != 0
        };
        let valve_on = if owner { native_path } else { input.valve != 0 };
        let heater_valid = input.heater_actual_valid != 0
            && input.heater_actual_rx_us != 0
            && input.heater_actual_rx_us <= input.now_us
            && (input.now_us - input.heater_actual_rx_us) <= THERMAL_MAX_INPUT_AGE_US;
        let heater_duty = if heater_valid {
            (input.heater_actual_permille as f32) / 1000.0
        } else {
            THERMAL_IDLE_DUTY
        };
        let mut water_valid = !pump_on || !valve_on;
        let mut water_g_s: f32 = 0.0;
        if pump_on && valve_on {
            let cup_onset = snapshot.shot_live.has_cup_onset != 0
                && snapshot.shot_live.cup_onset_us != 0
                && input.now_us >= snapshot.shot_live.cup_onset_us;
            let reported_fresh = input.reported_output_flow_valid != 0
                && input.reported_output_flow_rx_us != 0
                && input.reported_output_flow_rx_us <= input.now_us
                && (input.now_us - input.reported_output_flow_rx_us) <= THERMAL_MAX_INPUT_AGE_US
                && input.reported_output_flow_cg_s >= 0;
            let pump_model_fresh = input.pump_model_flow_valid != 0
                && input.pump_model_flow_rx_us != 0
                && input.pump_model_flow_rx_us <= input.now_us
                && (input.now_us - input.pump_model_flow_rx_us) <= THERMAL_MAX_INPUT_AGE_US
                && input.pump_model_flow_milli_g_s >= 0;
            if !cup_onset {
                water_g_s = 1.3;
                water_valid = true;
            } else if reported_fresh {
                water_g_s = (input.reported_output_flow_cg_s as f32) / 100.0;
                water_valid = water_g_s.is_finite() && water_g_s >= 0.0;
            } else if pump_model_fresh {
                water_g_s = (input.pump_model_flow_milli_g_s as f32) / 1000.0;
                water_valid = water_g_s.is_finite() && water_g_s >= 0.0;
            } else {
                water_g_s = 1.3;
                water_valid = true;
            }
        }
        if pump_on && valve_on && water_valid && water_g_s > 0.0 {
            model.planned_water = water_g_s;
        }
        thermal_update(
            model,
            input.now_us,
            input.sensor_rx_us,
            input.sensor_temperature_c,
            heater_duty,
            water_g_s,
            heater_valid,
            water_valid,
        );
        model.loading = u8::from(model.active != 0 && model.admission != 0 && !self.shot_active);
        let normal_start = if snapshot.native_request.preinfusion_enabled != 0 {
            snapshot.shot_live.preinfusion.normal_brew_start_us
        } else {
            self.shot_start_us
        };
        if self.shot_active && normal_start != 0 && model.start == 0 {
            model.cached = 0;
            model.start = normal_start;
            if model.latched == 0 && model.time > 0.0 {
                model.end = normal_start + ((model.time * 1000000.0) as u64);
            }
        }
        if self.shot_active
            && snapshot.native_request.flow_ramp_complete != 0
            && snapshot.native_request.flow_ramp_complete_us != 0
            && model.latched == 0
            && snapshot.native_request.target_flow_g_s > 0.0
            && snapshot.native_request.target_flow_g_s.is_finite()
        {
            let output_g = if snapshot.shot_live.has_last_weight_delta != 0
                && snapshot.shot_live.last_weight_delta_cg > 0
            {
                (snapshot.shot_live.last_weight_delta_cg as f32) / 100.0
            } else {
                0.0
            };
            let mut remaining = model.output - output_g;
            if remaining < 0.0 {
                remaining = 0.0;
            }
            model.end = snapshot.native_request.flow_ramp_complete_us
                + (((remaining / snapshot.native_request.target_flow_g_s) * 1000000.0) as u64);
            model.latched = 1;
            model.cached = 0;
        }
    }

    pub(super) fn thermal_project_at_heater_delay(
        &mut self,
        now_us: u64,
        bloom_start_us: u64,
        bloom_end_us: u64,
    ) -> f32 {
        let model = &mut self.thermal_model;
        #[cfg(feature = "brew-host")]
        if model.initialized != 0 && now_us != 0 && (model.cached == 0 || now_us >= model.expires) {
            self.thermal_projection_calculations =
                self.thermal_projection_calculations.wrapping_add(1);
        }
        thermal_project(model, now_us, bloom_start_us, bloom_end_us)
    }
}
