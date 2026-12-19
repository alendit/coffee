//! Goals use the shot clock. Heat loading shifts the plot only.
#![forbid(unsafe_code)]
use super::field as f;
use crate::brew::profile::{ABORT, HOLD, LITERAL, OFF, STAGE_TIME, Stage, TIME};
use crate::snapshots::{Frame, Goal, Loading, Recipe, Request};

const SHOT_TIME: u32 = 2;

fn clock(axis: u32, seconds: f32, entry: u32) -> u32 {
    let base = match axis {
        STAGE_TIME => entry,
        SHOT_TIME => 0,
        _ => return 0,
    };
    let end = f64::from(seconds) * 1000.0 + f64::from(base);
    if end > 0.0 && end < f64::from(u32::MAX) {
        (end + 0.5) as u32
    } else {
        0
    }
}

fn stage_goal(frame: &mut Frame, stage: &Stage, counted: u16, goal: &mut Goal) {
    let Some(index) = frame.stage_entries.checked_sub(1).map(usize::from) else {
        return;
    };
    let Some(&entry) = frame.stage_start_ms.get(index) else {
        return;
    };
    if stage.pump == TIME {
        // Count only completed, selected intervals. A sensor exit can
        // change the remaining duration even when the profile is unchanged.
        let mut used = 0u32;
        for (i, pair) in frame.stage_start_ms.windows(2).take(index).enumerate() {
            if counted & (1 << i) != 0 {
                used = used.wrapping_add(pair[1].wrapping_sub(pair[0]));
            }
        }
        goal.value = stage.end;
        goal.target_ms = clock(STAGE_TIME, stage.span, entry.wrapping_sub(used));
        if goal.target_ms != 0 && goal.target_ms <= entry {
            goal.target_ms = entry;
            frame.value[f::STAGE_FRACTION] = 1.0;
        } else if goal.target_ms > entry && frame.stage_end_ms >= entry {
            // Bound elapsed milliseconds before division. Xtensa newlib
            // has no fminimum_num helper for a floating-point minimum.
            let end = frame.stage_end_ms.min(goal.target_ms);
            frame.value[f::STAGE_FRACTION] =
                f64::from(end - entry) / f64::from(goal.target_ms - entry);
        }
    } else if stage.pump != OFF {
        let hold = stage.curve == HOLD;
        goal.value = if hold && stage.source != LITERAL {
            frame.value[f::PROFILE_TARGET] as f32
        } else {
            stage.end
        };
        if !hold {
            goal.target_ms = clock(stage.axis, stage.span, entry);
        }
    }
    // A ramp is independent of the stage deadline. Abort rules and
    // sensor exits do not predict a planned transition.
    for rule in stage.exits.iter().take(stage.count as usize) {
        if rule.action == ABORT || !matches!(rule.comparator, 0 | 2) {
            continue;
        }
        let end = clock(rule.axis, rule.value, entry);
        if end != 0 && (goal.exit_ms == 0 || end < goal.exit_ms) {
            goal.exit_ms = end;
        }
    }
    if goal.exit_ms == goal.target_ms {
        goal.exit_ms = 0;
    }
}

fn heat(goal: &mut Goal, fraction: &mut f64, request: &Request, loading: &Loading) {
    *fraction = f64::NAN;
    if request.profile_entry_temperature_c > 0.0 {
        goal.value = request.profile_entry_temperature_c;
    } else if request.target_temperature_c > 0.0 {
        goal.value = request.target_temperature_c;
    }
    if request.requested_us == 0 || request.requested_us != loading.requested_us {
        return;
    }
    goal.value = loading.target_c;
    goal.projected_c = loading.projected_c;
    if loading.projected_c.is_finite() && loading.initial_c.is_finite() {
        if loading.projected_c >= goal.value {
            *fraction = 1.0;
        } else if goal.value > loading.initial_c {
            *fraction = f64::from(
                (loading.projected_c - loading.initial_c) / (goal.value - loading.initial_c),
            )
            .max(0.0);
        }
    }
}

pub(super) fn brew(
    frame: &mut Frame,
    recipe: &Recipe,
    request: &Request,
    loading: &Loading,
    stage: Option<&Stage>,
    counted: u16,
) {
    let mut goal = Goal {
        value: f32::NAN,
        projected_c: f32::NAN,
        ..Goal::EMPTY
    };
    let v = &mut frame.value;
    if v[f::SHOT_LOADING] == 1.0 {
        heat(&mut goal, &mut v[f::STAGE_FRACTION], request, loading);
    } else if !v[f::FINISHING_TIME].is_finite() {
        if frame.stage_count != 0 {
            if let Some(stage) = stage {
                stage_goal(frame, stage, counted, &mut goal);
            }
        } else if v[f::BREWING_TIME].is_finite() {
            let before = v[f::PREINFUSION_TIME];
            let entry = if before.is_finite() {
                (before * 1000.0 + 0.5) as u32
            } else {
                0
            };
            if recipe.target_output_g > 0.0 {
                goal.value = recipe.target_output_g;
            }
            if recipe.target_time_s > 0.0 {
                goal.target_ms = clock(STAGE_TIME, recipe.target_time_s, entry);
            }
        } else if recipe.preinfusion_enabled != 0 {
            if recipe.preinfusion_target_pressure_mbar > 0 {
                goal.value = f32::from(recipe.preinfusion_target_pressure_mbar) / 1000.0;
            }
            if v[f::BLOOM] == 1.0
                && frame.bloom_start_ms >= frame.pump_start_ms
                && recipe.bloom_duration_s > 0.0
            {
                goal.exit_ms = clock(
                    STAGE_TIME,
                    recipe.bloom_duration_s,
                    frame.bloom_start_ms - frame.pump_start_ms,
                );
            }
        }
    }
    frame.page.goal = goal;
}
