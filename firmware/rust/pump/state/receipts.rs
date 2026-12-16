use super::*;
use port::copy;

impl State {
    pub(super) fn request(&mut self, mode: u8, idle: u32) -> bool {
        if !matches!(mode, port::UART | port::I2C)
            || idle == 0
            || self.shot_active != 0
            || self.steam_mode != 0
            || self.idle_generation != idle
            || self.interface_request_pending != 0
            || self.interface_request_active != 0
            || self.idle_request_valid != 0
            || self.idle_apply_pending != 0
            || self.active_override != 0
            || self.brew_flush_override != 0
            || self.set_ack_uncertain != 0
            || self.recovery_pending != 0
            || self.reset_once != 0
            || matches!(self.startup_calibration_state, 2..=VERIFYING)
        {
            return false;
        }
        self.interface_request_pending = 1;
        self.interface_request_mode = mode;
        self.interface_request_cancelled = 0;
        self.interface_switch_issued = 0;
        self.interface_request_idle_generation = idle;
        true
    }

    fn take(&mut self, t: &mut PumpTurn) -> i32 {
        if self.interface_request_pending == 0 {
            return 0;
        }
        self.interface_request_pending = 0;
        if self.shot_active != 0 || self.idle_generation != self.interface_request_idle_generation {
            self.interface_request_idle_generation = 0;
            return -1;
        }
        t.mode = self.interface_request_mode;
        self.interface_request_active = 1;
        self.interface_request_cancelled = 0;
        self.interface_switch_issued = 0;
        1
    }

    pub(super) fn preempt(&mut self) {
        if self.interface_request_active != 0 && self.interface_switch_issued == 0 {
            self.interface_request_cancelled = 1;
        }
    }

    fn available(&self) -> bool {
        self.interface_request_active != 0
            && self.interface_request_cancelled == 0
            && self.shot_active == 0
    }

    fn finish(&mut self, t: &PumpTurn) {
        self.interface_request_active = 0;
        self.interface_request_cancelled = 0;
        self.interface_switch_issued = 0;
        self.interface_request_idle_generation = 0;
        self.frequency_valid = 0;
        self.frequency_hz = 0;
        self.calibration_ready = 0;
        self.startup_calibration_state = if t.state != 0 { 0 } else { RETRY };
        self.startup_calibration_valid = 0;
        self.startup_calibration_frequency_valid = 0;
        self.startup_calibration_frequency_hz = 0;
        self.startup_calibration_get_valid = 0;
        self.startup_calibration_get_percent = 0;
        if t.state != 0 {
            self.error[0] = 0;
        } else {
            copy(&mut self.error, &t.error);
        }
        self.waiting();
    }

    pub(super) fn calibration(&mut self, t: &PumpTurn) {
        let confirmed = t.state == CALIBRATED
            && t.frequency_valid != 0
            && (45..=65).contains(&t.frequency)
            && t.level_valid != 0
            && t.level == 0;
        self.startup_calibration_state = if !confirmed && t.state == CALIBRATED {
            VERIFYING
        } else {
            t.state
        };
        self.startup_calibration_valid = confirmed as u8;
        self.startup_calibration_frequency_valid = t.frequency_valid;
        self.startup_calibration_frequency_hz = if t.frequency_valid != 0 {
            t.frequency
        } else {
            0
        };
        self.startup_calibration_get_valid = t.level_valid;
        self.startup_calibration_get_percent = if t.level_valid != 0 { t.level } else { 0 };
        self.frequency_valid = confirmed as u8;
        self.frequency_hz = if confirmed { t.frequency } else { 0 };
        self.calibration_ready = confirmed as u8;
        copy(&mut self.startup_calibration_error, &t.error);
        if confirmed && self.shot_active == 0 && self.idle_request_valid == 0 {
            self.desired_percent = DEFAULT;
            self.desired_valid = 1;
            self.idle_apply_pending = 1;
            self.reset_once = 0;
            self.waiting();
            next(&mut self.desired_generation);
        }
    }

    fn target(&self, t: &mut PumpTurn) -> bool {
        t.active = 0;
        t.uncertain = self.set_ack_uncertain;
        t.calibrated = self.startup_calibration_valid;
        t.receipt.desired_generation = self.desired_generation;
        if self.worker_available == 0 || self.desired_valid == 0 {
            return false;
        }
        if self.set_ack_uncertain != 0 {
            if self.recovery_pending == 0 {
                return false;
            }
        } else if self.reset_once == 0
            && self.idle_apply_pending == 0
            && ((self.shot_active == 0 && self.brew_flush_override == 0)
                || (self.acknowledged_valid != 0
                    && self.acknowledged_percent == self.desired_percent))
        {
            return false;
        }
        t.receipt.percent = self.desired_percent;
        t.shot_id = self.shot_id;
        t.active = (self.shot_active != 0) as u8;
        true
    }

    fn acknowledge(&mut self, percent: u8) -> bool {
        if percent > 100 {
            return false;
        }
        self.acknowledged_valid = 1;
        self.acknowledged_percent = percent;
        self.set_ack_uncertain = 0;
        self.recovery_pending = 0;
        self.error[0] = 0;
        if self.desired_percent == percent {
            self.readiness = READY;
            self.reset_once = 0;
            self.idle_apply_pending = 0;
        } else {
            // An older write succeeded while the next target was already published.
            self.waiting();
        }
        true
    }
}

#[cfg_attr(not(target_arch = "xtensa"), unsafe(no_mangle))]
pub(in crate::pump) extern "C" fn coffee_pump_receipt(
    s: &mut State,
    op: u8,
    t: &mut PumpTurn,
    idle: bool,
) -> i32 {
    match op {
        port::TARGET => {
            if s.set_ack_uncertain != 0 {
                s.recovery_pending = 1;
            }
            return s.target(t) as i32;
        }
        port::TAKE => return s.take(t),
        port::CURRENT | port::ISSUE => {
            // Issuing the switch and preemption by a new shot use the
            // same publication guard. After issue, cancellation is too late.
            let ok = idle
                && s.available()
                && s.interface_switch_issued == 0
                && s.idle_generation == s.interface_request_idle_generation;
            if ok && op == port::ISSUE {
                s.interface_switch_issued = 1;
            }
            return ok as i32;
        }
        port::COMMITTED => return (idle && s.available() && s.interface_switch_issued != 0) as i32,
        port::FINISH => s.finish(t),
        port::CANCELLED => copy(&mut s.error, &t.error),
        port::AVAILABLE => {
            s.worker_available = (t.state != 0) as u8;
            s.waiting();
            copy(&mut s.error, &t.error);
        }
        port::ACK => return s.acknowledge(t.receipt.percent) as i32,
        port::FAILED => {
            s.set_ack_uncertain = 1;
            s.recovery_pending = 1;
            s.readiness = ERROR;
            copy(&mut s.error, port::SET_NO_ACK);
        }
        port::STARTUP => s.calibration(t),
        _ => {}
    }
    0
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub(in crate::pump) extern "C" fn coffee_pump_inspect_target(s: &State, t: &mut PumpTurn) -> bool {
    s.target(t)
}
