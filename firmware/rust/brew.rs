//! Heater PID and output-stop prediction. See brew_pid.h and brew_output_stop_decision.h.
#[cfg(not(target_arch = "xtensa"))]
use core::mem::MaybeUninit;

#[cfg(all(target_arch = "xtensa", feature = "brew-host"))]
compile_error!("the simulated brew platform is only available to host witnesses");

pub(crate) mod input;
mod observation_adapter;
pub(crate) mod observations;
#[cfg(any(target_arch = "xtensa", feature = "pump-host"))]
mod owner;
mod recipe_adapter;
pub(crate) mod recipes;

#[cfg(any(target_arch = "xtensa", feature = "brew-host", feature = "pump-host"))]
struct Scratch {
    workspace: core::ptr::NonNull<crate::pump::state::decision::Workspace>,
    #[cfg(not(any(target_arch = "xtensa", feature = "pump-host")))]
    simulated: snapshots::PumpDecision,
}
pub(crate) mod preinfusion;
pub(crate) mod profile;
#[cfg(any(
    target_arch = "xtensa",
    feature = "brew-host",
    feature = "machine-host"
))]
mod runtime;
#[cfg(any(target_arch = "xtensa", feature = "machine-host"))]
pub(crate) use runtime::mail::{revoke_session as revoke, start as start_brew, submit_reset};
#[cfg(any(
    target_arch = "xtensa",
    feature = "workspace-host",
    feature = "brew-host"
))]
pub(crate) const CMD_RESET: u8 = 1;
mod steam;

use crate::snapshots;
use snapshots::Config;

#[derive(Default)]
#[cfg_attr(not(target_arch = "xtensa"), repr(C))]
pub struct Input {
    sample_rx_us: u64,
    sensor_temperature_c: f32,
    external_feedforward_demand: f32,
    idle_duty: f32,
    previous_total_demand: f32,
    previous_applied_duty: f32,
    #[cfg(not(target_arch = "xtensa"))]
    extraction_active: u8,
    previous_applied_valid: u8,
}

#[derive(Default)]
#[cfg_attr(not(target_arch = "xtensa"), repr(C))]
pub struct Output {
    pid_demand: f32,
    feedforward_demand: f32,
    total_demand: f32,
    estimated_flow_ml_s: f32,
}

#[derive(Default)]
#[cfg_attr(not(target_arch = "xtensa"), repr(C))]
pub struct Pid {
    previous_rx_us: u64,
    previous_temperature_c: f32,
    integral: f32,
    filtered_derivative: f32,
    initialized: u8,
}

impl Pid {
    #[cfg(any(
        target_arch = "xtensa",
        feature = "brew-host",
        feature = "machine-host"
    ))]
    const EMPTY: Self = Self {
        previous_rx_us: 0,
        previous_temperature_c: 0.0,
        integral: 0.0,
        filtered_derivative: 0.0,
        initialized: 0,
    };

    fn step(&mut self, config: &Config, input: &Input) -> Result<Output, i32> {
        let ff = input.external_feedforward_demand;
        let actual = input.previous_applied_duty;
        if input.sample_rx_us == 0
            || !ff.is_finite()
            || !(0.0..=1.0).contains(&input.idle_duty)
            || !input.previous_total_demand.is_finite()
            || !(0.0..=1.0).contains(&actual)
        {
            return Err(-1);
        }

        let error = config.target_temperature_c + config.e_c - input.sensor_temperature_c;
        let proportional = config.kp * error;
        if self.initialized == 0 {
            self.initialized = 1;
            self.integral = 0.0;
            self.filtered_derivative = 0.0;
        } else {
            let elapsed = input.sample_rx_us.saturating_sub(self.previous_rx_us);
            if !(1..=500_000).contains(&elapsed) {
                return Err(-2);
            }
            let dt = elapsed as u32 as f32 / 1_000_000.0;
            let rate = -(input.sensor_temperature_c - self.previous_temperature_c) / dt;
            self.filtered_derivative += dt / (2.0 + dt) * (rate - self.filtered_derivative);
            if config.ki > 0.0 {
                let mut candidate = self.integral + error * dt;
                if config.ki * candidate > 1.0 {
                    candidate = 1.0 / config.ki;
                } else if config.ki * candidate < -1.0 {
                    candidate = -1.0 / config.ki;
                }
                let high = input.previous_applied_valid != 0
                    && actual >= 0.99999
                    && input.previous_total_demand > actual + 0.00001;
                let low = input.previous_applied_valid != 0
                    && actual <= 0.00001
                    && input.previous_total_demand < actual - 0.00001;
                let total = input.idle_duty
                    + proportional
                    + config.ki * candidate
                    + config.kd * self.filtered_derivative
                    + ff;
                let saturated =
                    ((high || total > 1.0) && error > 0.0) || ((low || total < 0.0) && error < 0.0);
                if !saturated {
                    self.integral = candidate;
                } else if self.integral * error < 0.0 {
                    // Unwind at the opposite rail, stopping at zero.
                    self.integral = if self.integral * candidate > 0.0 {
                        candidate
                    } else {
                        0.0
                    };
                }
            } else {
                self.integral = 0.0;
            }
        }
        self.previous_rx_us = input.sample_rx_us;
        self.previous_temperature_c = input.sensor_temperature_c;
        let pid = proportional + config.ki * self.integral + config.kd * self.filtered_derivative;
        Ok(Output {
            pid_demand: pid,
            feedforward_demand: ff,
            total_demand: (input.idle_duty + pid + ff).clamp(0.0, 1.0),
            estimated_flow_ml_s: 0.0,
        })
    }
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub extern "C" fn coffee_brew_pid_reset(pid: Option<&mut MaybeUninit<Pid>>) {
    if let Some(pid) = pid {
        pid.write(Pid::default());
    }
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub extern "C" fn coffee_brew_pid_step(
    pid: Option<&mut Pid>,
    config: Option<&Config>,
    input: Option<&Input>,
    output: Option<&mut MaybeUninit<Output>>,
) -> i32 {
    let (Some(pid), Some(config), Some(input), Some(output)) = (pid, config, input, output) else {
        return -1;
    };
    match pid.step(config, input) {
        Ok(value) => {
            output.write(value);
            0
        }
        Err(code) => code,
    }
}

#[derive(Default)]
#[cfg_attr(not(target_arch = "xtensa"), repr(C))]
pub struct Decision {
    target_valid: u8,
    output_valid: u8,
    prediction_valid: u8,
    threshold_crossed: u8,
    target_cg: i32,
    output_cg: i32,
    flow_cg_s: i32,
    predicted_mcg: i64,
    correction_mcg: i64,
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub extern "C" fn coffee_brew_output_stop_calculate(
    target_valid: bool,
    target_output_g: f32,
    has_delta: bool,
    output_cg: i32,
    flow_cg_s: i32,
    consumed_sample_matches: bool,
    runout_cg: i32,
    delay_ms: u32,
    learned_correction_cg: i32,
    decision: Option<&mut MaybeUninit<Decision>>,
) {
    let Some(out) = decision else { return };
    decide_output_stop(
        target_valid,
        target_output_g,
        has_delta,
        output_cg,
        flow_cg_s,
        consumed_sample_matches,
        runout_cg,
        delay_ms,
        learned_correction_cg,
        out.write(Decision::default()),
    );
}

#[allow(clippy::too_many_arguments)]
fn decide_output_stop(
    target_valid: bool,
    target_output_g: f32,
    has_delta: bool,
    output_cg: i32,
    flow_cg_s: i32,
    consumed_sample_matches: bool,
    runout_cg: i32,
    delay_ms: u32,
    learned_correction_cg: i32,
    out: &mut Decision,
) {
    let scaled = target_output_g * 100.0;
    if !target_valid
        || !target_output_g.is_finite()
        || target_output_g <= 0.0
        || scaled >= 2_147_483_648.0
    {
        return;
    }
    // Round half up without double-precision helpers on Xtensa. Below 2^23
    // the truncated integer is exactly representable. Above it every f32 is
    // already integral, so adding 0.5 in f32 could round an odd value up.
    let whole = scaled as i32;
    let target = (whole + i32::from(scaled - whole as f32 >= 0.5)).max(1);
    out.target_valid = 1;
    out.target_cg = target;
    out.output_valid = has_delta.into();
    out.flow_cg_s = flow_cg_s;
    if !has_delta {
        return;
    }
    out.output_cg = output_cg;
    if (1..=1000).contains(&flow_cg_s) && consumed_sample_matches {
        let correction = (i64::from(runout_cg) + i64::from(learned_correction_cg)) * 1000
            + i64::from(flow_cg_s) * i64::from(delay_ms);
        let limit = (i64::from(target) * 250).min(1_000_000);
        out.prediction_valid = 1;
        out.correction_mcg = correction.clamp(0, limit);
        out.predicted_mcg = i64::from(output_cg) * 1000 + out.correction_mcg;
    }
    out.threshold_crossed =
        (output_cg >= target || out.predicted_mcg >= i64::from(target) * 1000).into();
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn rejected_samples_do_not_move_the_derivative_window() {
        let config = Config {
            target_temperature_c: 93.0,
            kp: 0.1,
            ki: 0.2,
            kd: 0.4,
            e_c: 0.0,
            flow_ml_s: 0.0,
        };
        let mut input = Input {
            sensor_temperature_c: 92.0,
            sample_rx_us: 1_000_000,
            ..Input::default()
        };
        let mut state = Pid::default();
        state.step(&config, &input).unwrap();
        input.sensor_temperature_c = 88.0;
        for timestamp in [999_999, 1_000_000, 1_500_001, u64::MAX] {
            input.sample_rx_us = timestamp;
            assert_eq!(state.step(&config, &input).err(), Some(-2));
        }
        input.sample_rx_us = 1_500_000;
        input.previous_applied_duty = f32::NAN;
        assert_eq!(state.step(&config, &input).err(), Some(-1));
        input.previous_applied_duty = 0.0;
        input.sensor_temperature_c = 92.0;
        let output = state.step(&config, &input).unwrap();
        assert_eq!(output.total_demand, 0.2);
    }

    fn predict(target: f32, flow: i32, matched: bool) -> Decision {
        let mut decision = MaybeUninit::uninit();
        coffee_brew_output_stop_calculate(
            true,
            target,
            true,
            2700,
            flow,
            matched,
            i32::MAX,
            u32::MAX,
            i32::MAX,
            Some(&mut decision),
        );
        // The output pointer is present, so even a rejected target writes a decision.
        unsafe { decision.assume_init() }
    }

    #[test]
    fn stop_prediction_requires_a_matched_sample_and_caps_correction() {
        let valid = predict(36.0, 1000, true);
        assert_eq!(valid.correction_mcg, 900_000);
        assert_eq!(valid.threshold_crossed, 1);
        assert_eq!(predict(60.0, 1, true).correction_mcg, 1_000_000);
        for (flow, matched) in [(0, true), (1001, true), (1000, false)] {
            let stop = predict(36.0, flow, matched);
            assert_eq!(stop.threshold_crossed, 0);
            assert_eq!(stop.prediction_valid, 0);
        }
    }

    #[test]
    fn stop_target_rounds_once_and_rejects_unrepresentable_values() {
        for target in [f32::NAN, f32::INFINITY, 21_474_836.0, f32::MAX, -1.0, 0.0] {
            assert_eq!(predict(target, 1, true).target_valid, 0);
        }
        for g in [0.001, 0.005, 0.015, 36.125, 83_886.09, 21_474_834.0] {
            let expected = ((f64::from(g * 100.0) + 0.5) as i32).max(1);
            assert_eq!(predict(g, 1, true).target_cg, expected);
        }
    }
}
