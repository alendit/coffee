//! Resolve detached status and recipe values without touching the model,
//! a shared publication, or any of the panel's device handles.
use super::{
    field as f,
    text::{Format, Template, Text, Words},
};
use crate::brew::profile::{DRIVE, FLOW, OFF, PRESSURE, TIME};
use crate::snapshots::{Frame, Goal, UiCommand, UiPayload};

use super::model::{BREW, PLAN, STATISTICS};

fn preinfusion_fault(code: f64) -> &'static [u8] {
    match code {
        1.0 => b"PRESSURE UNAVAILABLE",
        2.0 => b"PRESSURE TIMEOUT",
        3.0 => b"STOP REQUEST FAILED",
        4.0 => b"CONTROL CONFLICT",
        _ => b"",
    }
}

impl Frame {
    pub(super) fn thermal_warning(&self) -> &'static [u8] {
        let v = &self.value;
        if v[f::PREINFUSION_FAULT] > 0.0 {
            preinfusion_fault(v[f::PREINFUSION_FAULT])
        } else if v[f::PRESSURE_FAULT] == 1.0 && v[f::PUMP_FAULT] == 1.0 {
            b"Pump/sensor"
        } else if v[f::PRESSURE_FAULT] == 1.0 {
            b"Pressure fault"
        } else if v[f::PUMP_FAULT] == 1.0 {
            b"Pump fault"
        } else if v[f::FLOW_CONTROL] == 1.0 && v[f::FLOW_FAULT] == 1.0 {
            b"Flow hold"
        } else if v[f::BLUETOOTH_ENABLED] == 1.0 && v[f::BLUETOOTH] == 0.0 {
            b"Scale off"
        } else if v[f::LCC] == 0.0 || v[f::GICAR] == 0.0 {
            b"Link lost"
        } else if v[f::WIFI] == 0.0 {
            b"Wi-Fi off"
        } else {
            b""
        }
    }

    fn mode(&self) -> &'static [u8] {
        let v = &self.value;
        if self.view == PLAN {
            b"SHOT PLAN"
        } else if self.view == STATISTICS {
            b"STATISTICS"
        } else if v[f::CLEANING] != 0.0 {
            b"CLEANING"
        } else if v[f::STEAM] != 0.0 {
            b"STEAM"
        } else if v[f::FLUSHING] == 1.0 {
            b"FLUSHING"
        } else if v[f::BREW] != 0.0 {
            b"BREW"
        } else if v[f::RESULT] != 0.0 {
            b"LAST SHOT"
        } else if v[f::HISTORY] != 0.0 {
            b"HISTORY"
        } else {
            match self.temperature_state {
                1 => b"PREHEATING",
                2 => b"READY",
                6 => b"COOLING DOWN",
                _ => b"",
            }
        }
    }

    pub(super) fn pump_mode(&self) -> u32 {
        let pump = self.value[f::PROFILE_PUMP];
        if pump.is_finite() {
            pump as i32 as u32
        } else {
            u32::MAX
        }
    }

    pub(super) fn weight_target(&self) -> bool {
        self.pump_mode() == TIME
            || (self.view == BREW
                && self.stage_count == 0
                && self.value[f::SHOT_LOADING] != 1.0
                && self.value[f::BREWING_TIME].is_finite()
                && self.value[f::OUTPUT] > 0.0)
    }

    fn stages(&self, out: &mut Text, divider: &[u8]) {
        out.unsigned(u32::from(self.stage_entries));
        out.append(divider);
        out.unsigned(u32::from(self.stage_count));
    }

    fn recipe(&self, out: &mut Text) {
        let v = &self.value;
        if v[f::STAGED] == 1.0 {
            let mode = self.pump_mode();
            if (mode as i32) < 0 {
                return out.append(b"Target --");
            }
            if mode == OFF {
                return out.append(b"Pump off");
            }
            let n = if mode == TIME {
                v[f::PROFILE_GOAL_G]
            } else {
                v[f::PROFILE_TARGET]
            };
            if !n.is_finite() {
                return out.append(b"Target --");
            }
            out.append(b"Target ");
            out.fixed(n, 1);
            out.append(match mode {
                TIME => b" g",
                PRESSURE => b" bar",
                DRIVE => b" %",
                _ => b" mL/s",
            });
            return;
        }
        // Each component of the original recipe line has eleven visible bytes.
        for (field, unit) in [
            (f::DOSE, b'g'),
            (f::OUTPUT, b'g'),
            (f::DURATION, b's'),
            (f::RECIPE_TEMPERATURE, b'C'),
        ] {
            if field != f::DOSE {
                out.append(b" > ");
            }
            if out.full() {
                break;
            }
            let start = out.len;
            if let Some(&value) = v.get(field).filter(|n| n.is_finite()) {
                out.fixed(value, 0);
            } else {
                out.append(b"--");
            }
            out.push(unit);
            // Preserve the component's independent 11-byte cap even if
            // the enclosing label still has room after a large number.
            if out.len > start + 11 {
                out.len = start + 11;
                if let Some(tail) = out.bytes.get_mut(start + 11..) {
                    tail.fill(0);
                }
            }
        }
    }

    fn shot_target(&self, goal: Option<&Goal>, out: &mut Text) {
        let v = &self.value;
        if v[f::SHOT_LOADING] == 1.0 {
            let Some(g) = goal.filter(|g| g.value > 0.0) else {
                return out.append(b"Target --");
            };
            out.append(b"Target ");
            out.fixed(f64::from(g.value), 1);
            out.append(b" C");
            return;
        }
        if let Some(g) = goal {
            let ms = if g.target_ms != 0 {
                g.target_ms
            } else {
                g.exit_ms
            };
            if g.value.is_finite() {
                if ms == 0 {
                    out.append(b"Target ");
                }
                out.number(f64::from(g.value), Format::default(), true);
                out.append(if self.weight_target() {
                    b" g"
                } else {
                    match self.pump_mode() {
                        DRIVE => b" %",
                        FLOW => b" mL/s",
                        _ => b" bar",
                    }
                });
                if ms == 0 {
                    return;
                }
                out.append(b" / ");
            } else if ms != 0 {
                out.append(b"End ");
            }
            if ms != 0 {
                out.fixed(f64::from(ms) / 1000.0, 1);
                out.append(b" s");
                return;
            }
        }
        if v[f::STAGED] == 1.0 {
            self.recipe(out);
        } else if v[f::OUTPUT].is_finite() {
            out.append(b"Goal ");
            out.fixed(v[f::OUTPUT], 1);
            out.append(b" g");
        }
    }

    fn pressure(&self, out: &mut Text) {
        let n = self.value[f::PRESSURE];
        if n.is_finite() {
            out.fixed(n, 1);
        } else {
            out.append(b"--");
        }
        out.append(b" bar");
    }

    fn objective(&self, out: &mut Text) {
        let v = &self.value;
        let mode = self.pump_mode();
        let weight = self.weight_target();
        let n = match mode {
            DRIVE => v[f::PUMP],
            FLOW => v[f::ESTIMATED_FLOW],
            _ if weight => v[f::YIELD_G],
            _ => v[f::PRESSURE],
        };
        if !n.is_finite() || (weight && v[f::BLUETOOTH] != 1.0) {
            return out.append(b"--");
        }
        if mode == DRIVE {
            out.fixed(n, 0);
            out.append(b" %");
        } else {
            out.fixed(n, 1);
            out.append(if weight {
                b" g"
            } else if mode == FLOW {
                b" est. mL/s"
            } else {
                b" bar"
            });
        }
    }

    fn thermal_title(&self) -> &'static [u8] {
        let v = &self.value;
        if v[f::CLEANING] == 1.0 {
            b"Cleaning"
        } else if v[f::STEAM] == 1.0 {
            b"Steam"
        } else if v[f::FLUSHING] == 1.0 {
            b"Flushing"
        } else {
            match self.temperature_state {
                1 => b"Preheating",
                2 => b"Ready",
                6 => b"Cooling down",
                _ => b"Temperature",
            }
        }
    }

    fn thermal_override(&self) -> &'static [u8] {
        let v = &self.value;
        if v[f::STEAM] == 1.0 {
            if v[f::STEAM_OVERRIDE] != 1.0 {
                return b"Override off";
            }
            if v[f::STEAM_ACTIVE] != 1.0 {
                return b"Override paused";
            }
        } else if v[f::OVERRIDE] != 1.0 {
            return b"Override off";
        }
        b"Override on"
    }

    fn flow_label(&self) -> &'static [u8] {
        let v = &self.value;
        if v[f::FLOW_CONTROL] == 0.0 {
            return b"OFF";
        }
        if v[f::FLOW_FAULT] != 0.0 {
            return b"HOLD";
        }
        if v[f::BREW] == 0.0 {
            return b"ARM";
        }
        match v[f::FLOW_STATE] as i32 {
            5 => b"ON",
            9 => b"LIM",
            2..=4 => b"WAIT",
            14 => b"CAL",
            8 if v[f::FLOW_REASON] as i32 == 16 => b"P?",
            _ => b"HOLD",
        }
    }

    fn stage(&self, out: &mut Text) {
        let v = &self.value;
        if v[f::SHOT_LOADING] == 1.0 {
            out.append(b"Heat loading");
        } else if v[f::FINISHING_TIME].is_finite() {
            out.append(b"Finishing");
        } else if self.stage_entries != 0 {
            if self.review_stop[0] != 0 {
                return out.append(&self.review_stop);
            }
            out.append(b"Stage ");
            self.stages(out, b" / ");
        } else if self.stage_count != 0 {
            out.append(b"Awaiting stage");
        } else if v[f::PREINFUSION_TIME].is_finite() && !v[f::BREWING_TIME].is_finite() {
            out.append(b"Preinfusion");
        } else {
            out.append(b"Brewing");
        }
    }

    fn shot_warning(&self, out: &mut Text) {
        let v = &self.value;
        if v[f::PREINFUSION_FAULT] > 0.0 {
            out.append(preinfusion_fault(v[f::PREINFUSION_FAULT]));
        } else if v[f::PRESSURE_FAULT] == 1.0 {
            out.append(b"Pressure fault");
        } else if v[f::FLOW_CONTROL] == 1.0 && v[f::FLOW_FAULT] == 1.0 {
            out.append(b"Flow hold");
        } else if v[f::SHOT_LOADING] == 1.0 && v[f::STAGE_FRACTION].is_finite() {
            out.fixed(v[f::STAGE_FRACTION] * 100.0, 0);
            out.push(b'%');
        } else if self.stage_count != 0 && self.stage_entries != 0 {
            self.stages(out, b" / ");
        }
    }

    fn secondary(&self, goal: Option<&Goal>, out: &mut Text) {
        let v = &self.value;
        if v[f::SHOT_LOADING] == 1.0 {
            let Some(g) = goal.filter(|g| g.projected_c.is_finite()) else {
                return out.append(b"Projected --");
            };
            out.append(b"Projected ");
            out.fixed(f64::from(g.projected_c), 1);
            out.append(b" C");
        } else if v[f::BLUETOOTH] != 1.0 {
            out.append(b"Scale off");
        } else if self.weight_target() {
            self.pressure(out);
        } else if v[f::YIELD_G].is_finite() {
            out.fixed(v[f::YIELD_G], 1);
            out.append(b" g");
        } else {
            out.append(b"-- g");
        }
    }

    fn shot_pump(&self, out: &mut Text) {
        let v = &self.value;
        if v[f::PUMP_FAULT] == 1.0 {
            return out.append(b"Pump fault");
        }
        let n = if v[f::SHOT_LOADING] == 1.0 {
            if v[f::BLUETOOTH] != 1.0 {
                return out.append(b"Scale off");
            }
            out.append(b"Heat ");
            v[f::HEATER]
        } else if self.pump_mode() == DRIVE {
            return self.pressure(out);
        } else {
            out.append(b"Pump ");
            v[f::PUMP]
        };
        if !n.is_finite() {
            return out.append(b"--");
        }
        out.fixed(n, 0);
        out.push(b'%');
    }

    fn range(&self, out: &mut Text) {
        let (mut low, mut high) = (101, 0);
        for &sample in &self.graph.pump_trace {
            if sample <= 100 {
                low = low.min(sample);
                high = high.max(sample);
            }
        }
        if low > 100 {
            return out.append(b"--");
        }
        if low != high {
            out.unsigned(u32::from(low));
            out.append(b" - ");
        }
        out.unsigned(u32::from(high));
        out.push(b'%');
    }

    #[inline(never)]
    pub(super) fn plan_labels(
        &self,
        title: &mut UiPayload,
        footer: &mut UiPayload,
        words: &mut Words,
    ) {
        let mut mode = Text::new(words);
        self.mode_label(&mut mode);
        *title = mode.bytes;
        mode.clear();
        self.recipe(&mut mode);
        *footer = mode.bytes;
    }

    fn mode_label(&self, out: &mut Text) {
        if self.value[f::STAGED] == 1.0 {
            self.stages(out, b"/");
        } else {
            out.append(self.mode());
        }
    }

    #[inline(never)]
    fn label(&self, field: usize, goal: Option<&Goal>, version: &UiPayload, out: &mut Text) {
        let v = &self.value;
        match field {
            f::THERMAL_TITLE => out.append(self.thermal_title()),
            f::THERMAL_READING | f::OBJECTIVE_READING => {
                if field == f::OBJECTIVE_READING && v[f::SHOT_LOADING] != 1.0 {
                    return self.objective(out);
                }
                if !v[f::TEMPERATURE].is_finite() {
                    return out.append(b"-- C");
                }
                out.fixed(v[f::TEMPERATURE], 1);
                out.append(b" C");
            }
            f::THERMAL_WARNING => out.append(self.thermal_warning()),
            f::THERMAL_OVERRIDE => out.append(self.thermal_override()),
            f::REVIEW_STOP if v[f::PREINFUSION_FAULT] > 0.0 => {
                out.append(preinfusion_fault(v[f::PREINFUSION_FAULT]))
            }
            f::REVIEW_STOP => out.append(if self.review_stop[0] != 0 {
                &self.review_stop
            } else {
                b"Stop unavailable"
            }),
            f::REVIEW_HINT => out.append(if v[f::REVIEW_DETAILS] == 1.0 {
                b"Graphs"
            } else {
                b"Details"
            }),
            f::PUMP_RANGE => self.range(out),
            f::STAGE_CAPTION => self.stage(out),
            f::SHOT_TARGET => self.shot_target(goal, out),
            f::SHOT_WARNING => self.shot_warning(out),
            f::SHOT_SECONDARY => self.secondary(goal, out),
            f::SHOT_PUMP => self.shot_pump(out),
            f::RECIPE_NAME => out.append(if self.recipe_name[0] != 0 {
                &self.recipe_name
            } else {
                "—".as_bytes()
            }),
            f::TIMESTAMP => out.append(&self.timestamp),
            f::FIRMWARE => out.append(version),
            f::OVERRIDE_LABEL => out.append(if v[f::OVERRIDE] != 0.0 {
                b"OVR ON"
            } else {
                b"OVR OFF"
            }),
            f::TEMPERATURE_LABEL => {
                if v[f::REVIEW_PAGE] == 1.0 {
                    if !(v[f::TEMPERATURE_MIN].is_finite() && v[f::TEMPERATURE_MAX].is_finite()) {
                        return out.append(b"--/--C");
                    }
                    out.fixed(v[f::TEMPERATURE_MIN], 1);
                    out.push(b'/');
                    out.fixed(v[f::TEMPERATURE_MAX], 1);
                } else {
                    if !v[f::TEMPERATURE].is_finite() {
                        return out.append(b"--.-C");
                    }
                    out.fixed(v[f::TEMPERATURE], 1);
                }
                out.push(b'C');
            }
            f::FLOW_LABEL => out.append(self.flow_label()),
            f::SHOT_LABEL => {
                if v[f::SHOT_LOADING] == 1.0 {
                    return out.append(b"HEAT LOADING");
                }
                if !v[f::TOTAL_TIME].is_finite() {
                    return out.append(b"SHOT --");
                }
                out.append(b"SHOT ");
                out.fixed(v[f::TOTAL_TIME], 1);
                out.push(b's');
            }
            f::PREINFUSION_ERROR => out.append(preinfusion_fault(v[f::PREINFUSION_FAULT])),
            f::STEAM_LABEL => {
                if v[f::STEAM_OVERRIDE] == 0.0 {
                    return out.append(b"Temp OFF");
                }
                if v[f::STEAM_ACTIVE] == 0.0 {
                    return out.append(b"Temp ON - paused");
                }
                out.append(b"Temp ON ");
                out.fixed(v[f::STEAM_TARGET], 1);
                out.push(b'C');
            }
            f::CLEANING_LABEL => {
                out.append(b"Flushes ");
                out.fixed(v[f::CLEANING_COUNT], 0);
                if v[f::CLEANING_UNCERTAIN] != 0.0 {
                    out.push(b'+');
                }
            }
            f::MODE_LABEL => self.mode_label(out),
            f::FLOW_CAPTION => out.append(if v[f::STAGED] == 1.0 {
                b"CUP"
            } else if v[f::REVIEW_PAGE] != 0.0 {
                b"AVG"
            } else {
                b"FLOW"
            }),
            f::FLOW_READOUT if v[f::STAGED] == 1.0 => {
                if v[f::BLUETOOTH] == 0.0 {
                    return out.append(b"Scale off");
                }
                if !v[f::YIELD_G].is_finite() {
                    return out.append(b"-- g");
                }
                out.fixed(v[f::YIELD_G], 1);
                out.push(b'g');
            }
            f::FLOW_READOUT => {
                if !v[f::READING_FLOW].is_finite() {
                    return out.append(b"--g/s");
                }
                out.fixed(v[f::READING_FLOW], 2);
                out.append(b"g/s");
            }
            f::HISTORY_POSITION => {
                if !(v[f::INDEX].is_finite() && v[f::COUNT].is_finite()) {
                    return out.append(b"-- / --");
                }
                out.fixed(v[f::INDEX], 0);
                out.append(b" / ");
                out.fixed(v[f::COUNT], 0);
                if out.len > 6 {
                    out.clear();
                    out.fixed(v[f::INDEX], 0);
                    out.push(b'/');
                    out.fixed(v[f::COUNT], 0);
                }
            }
            f::CONTROL_LABEL => out.append(if v[f::STEAM] != 0.0 { b"TEMP" } else { b"OVR" }),
            f::CONTROL_VALUE if v[f::STEAM] != 0.0 => out.append(if v[f::STEAM_OVERRIDE] == 0.0 {
                b"OFF"
            } else if v[f::STEAM_ACTIVE] == 0.0 {
                b"PAUSED"
            } else {
                b"ON"
            }),
            f::CONTROL_VALUE => out.append(if v[f::OVERRIDE] != 0.0 { b"ON" } else { b"OFF" }),
            f::RECIPE_FOOTER => self.recipe(out),
            _ => (),
        }
    }

    #[inline(never)]
    pub(super) fn resolve(
        &self,
        command: &mut UiCommand,
        value: f64,
        goal: Option<&Goal>,
        version: &UiPayload,
        words: &mut Words,
    ) -> bool {
        let field = usize::from(command.binding);
        let text = field >= f::RECIPE_NAME;
        let Some(template) = Template::read(&command.payload, text) else {
            return false;
        };
        let mut out = Text::new(words);
        if text {
            self.label(field, goal, version, &mut out);
            let bytes = out.bytes;
            let len = out.len;
            out.clear();
            template.render(&mut out, 0.0, Some((&bytes, len)));
        } else if value.is_finite() {
            template.render(&mut out, value, None);
        } else {
            for c in command.args[2..]
                .iter()
                .flat_map(|x| x.to_le_bytes())
                .take_while(|c| *c != 0)
            {
                out.push(c);
            }
        }
        command.payload = out.bytes;
        command.args[2..].fill(0);
        true
    }
}
