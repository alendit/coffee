//! A dimmer read has a discarded and an authoritative transfer. Preserve
//! their separate diagnostics, including signed driver errors.
use super::*;

const STATUS: u8 = 0;
const COMMAND: u8 = 1;
const ERROR: u8 = 2;
const VERSION: u8 = 3;
const LEVEL: u8 = 0x10;
const FREQUENCY: u8 = 0x20;
const CALIBRATION: u8 = 0x23;
const BAD_LEVEL: Error = b"invalid_dimmer_level";
const UNCONFIRMED: Error = b"i2c_version_unconfirmed";
const REPORTED: Error = b"dimmer_reported_error";
const NOT_READY: Error = b"dimmer_not_ready";
const NO_ACK: Error = b"interface_switch_no_ack";

impl Link {
    pub(super) fn error(&mut self, message: Error) {
        copy(&mut self.interface_error, message);
    }

    fn diagnostics_clear(&mut self) {
        self.i2c_version_transfer_result_valid = 0;
        self.i2c_version_transfer_result = 0;
        self.i2c_address_probe_result_valid = 0;
        self.i2c_address_probe_result = 0;
        self.i2c_status_discarded_valid = 0;
        self.i2c_status_discarded = 0;
        self.i2c_status_authoritative_valid = 0;
        self.i2c_status_authoritative = 0;
        self.i2c_status_rejected_valid = 0;
        self.i2c_status_rejected = 0;
    }

    fn clear_runtime(&mut self) {
        self.dimmer_status_valid = 0;
        self.dimmer_error_valid = 0;
        self.dimmer_calibration_valid = 0;
        self.dimmer_calibration_ready = 0;
        self.dimmer_level_valid = 0;
    }

    pub(super) fn clear(&mut self, version: bool) {
        self.diagnostics_clear();
        self.clear_runtime();
        if version {
            self.dimmer_version_valid = 0;
        }
    }

    fn reset(&mut self) {
        self.interface_mode = NONE;
        self.interface_connected = 0;
        self.interface_migration_ack_uncertain = 0;
        self.clear(true);
    }

    pub(super) fn confirmed(&self) -> bool {
        self.dimmer_version_valid != 0 && self.dimmer_version == 1
    }

    fn require_version(&self) -> Result<()> {
        self.confirmed().then_some(()).ok_or(UNCONFIRMED)
    }

    fn failure(&mut self, message: Error) -> Error {
        self.interface_connected = 0;
        message
    }

    pub(super) fn uart_failure(&mut self, connected: bool, message: Error) {
        self.interface_connected = u8::from(connected);
        self.interface_migration_ack_uncertain = 0;
        self.error(message);
    }

    fn level(&mut self, percent: u8) {
        self.dimmer_level_valid = 1;
        self.dimmer_level_percent = percent;
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_pump_link_pending(link: &mut Link) {
    link.clear(link.interface_mode != I2C);
    link.error(b"");
    link.interface_transition_pending = 1;
}

impl Pump<'_> {
    pub(super) fn connected(&mut self) {
        let mode = if self.i2c() { I2C } else { UART };
        let l = &mut self.io.link;
        if mode == UART {
            l.diagnostics_clear();
        }
        l.interface_mode = mode;
        l.interface_connected = 1;
        l.interface_migration_ack_uncertain = 0;
        l.error(b"");
    }

    fn read_register(&mut self, reg: u8) -> core::result::Result<u8, i32> {
        let d = &self.driver.bus;
        let Port::Ready(_, dimmer, _) = &self.port else {
            return Err(d.invalid_state);
        };
        let mut byte = 0;
        for discard in [true, false] {
            let code = read(d.read, dimmer.0.as_ptr(), reg, &mut byte);
            self.last_tx = self.now();
            if code != 0 {
                return Err(code);
            }
            if reg == STATUS {
                let l = &mut self.io.link;
                if discard {
                    l.i2c_status_discarded_valid = 1;
                    l.i2c_status_discarded = byte;
                } else {
                    l.i2c_status_authoritative_valid = 1;
                    l.i2c_status_authoritative = byte;
                }
            }
        }
        Ok(byte)
    }

    fn register(&mut self, reg: u8, message: Error) -> Result<u8> {
        self.read_register(reg)
            .map_err(|_| self.io.link.failure(message))
    }

    fn write_register(&mut self, reg: u8, value: u8) -> bool {
        let Port::Ready(_, dimmer, _) = &self.port else {
            return false;
        };
        let result = write(self.driver.bus.write, dimmer.0.as_ptr(), reg, value);
        self.last_tx = self.now();
        result == 0
    }

    fn status(&mut self) -> Result<(bool, bool)> {
        let l = &mut self.io.link;
        l.dimmer_status_valid = 0;
        l.i2c_status_discarded_valid = 0;
        l.i2c_status_authoritative_valid = 0;
        let status = self.register(STATUS, b"i2c_status_no_ack")?;
        let l = &mut self.io.link;
        if status & 0xfc != 0 {
            l.i2c_status_rejected_valid = 1;
            l.i2c_status_rejected = status;
            return Err(l.failure(b"invalid_i2c_status"));
        }
        l.dimmer_status_valid = 1;
        l.dimmer_status = status;
        l.dimmer_error_valid = 0;
        let error = self.register(ERROR, b"i2c_error_no_ack")?;
        let l = &mut self.io.link;
        if !matches!(error, 0 | 0xf9 | 0xfc..=0xfe) {
            return Err(l.failure(b"invalid_i2c_error"));
        }
        l.dimmer_error_valid = 1;
        l.dimmer_error_code = error;
        Ok((status & 1 != 0, status & 2 != 0 || error != 0))
    }

    fn check(&mut self) -> Result<bool> {
        let (ready, failed) = self.status()?;
        if failed {
            self.io.link.interface_connected = 1;
            return Err(REPORTED);
        }
        Ok(ready)
    }

    fn calibrated(&mut self) -> Result<bool> {
        let value = self
            .register(CALIBRATION, b"i2c_calibration_no_ack")
            .inspect_err(|_| {
                self.io.link.dimmer_calibration_valid = 0;
                self.io.link.dimmer_calibration_ready = 0;
            })?;
        let l = &mut self.io.link;
        if value > 1 {
            return Err(l.failure(b"invalid_i2c_calibration"));
        }
        l.dimmer_calibration_valid = 1;
        l.dimmer_calibration_ready = value;
        Ok(value != 0)
    }

    fn readback(&mut self, after_write: bool, message: Error) -> Result<u8> {
        let level = self.register(LEVEL, message)?;
        if level > 100 {
            self.io.link.interface_connected = u8::from(after_write);
            self.io.link.dimmer_level_valid = 0;
            return Err(BAD_LEVEL);
        }
        self.connected();
        self.io.link.level(level);
        Ok(level)
    }

    fn i2c_probe(&mut self) -> Result<()> {
        self.io.link.interface_connected = 0;
        self.io.link.clear(true);
        if !self.open() {
            return Err(b"i2c_init_failed");
        }
        let version = self.read_register(VERSION);
        self.io.link.i2c_version_transfer_result_valid = 1;
        self.io.link.i2c_version_transfer_result = version.err().unwrap_or(0);
        match version {
            Ok(1) => (),
            Ok(_) => return Err(b"invalid_dimmer_version"),
            Err(_) => {
                if let Port::Ready(bus, _, _) = &self.port {
                    self.io.link.i2c_address_probe_result =
                        probe(self.driver.bus.probe, bus.0.as_ptr(), 0x50);
                    self.last_tx = self.now();
                    self.io.link.i2c_address_probe_result_valid = 1;
                }
                return Err(b"i2c_version_no_ack");
            }
        }
        self.io.link.dimmer_version_valid = 1;
        self.io.link.dimmer_version = 1;
        let (_, failed) = self.status()?;
        self.calibrated()?;
        self.readback(false, b"i2c_level_no_ack")?;
        if failed {
            self.io.link.error(REPORTED);
        }
        Ok(())
    }

    fn i2c_set(&mut self, percent: u8) -> Result<()> {
        if percent > 100 {
            return Err(BAD_LEVEL);
        }
        self.io.link.require_version()?;
        self.io.link.dimmer_level_valid = 0;
        if !self.write_register(LEVEL, percent) {
            self.io.link.clear_runtime();
            return Err(self.io.link.failure(b"i2c_set_no_ack"));
        }
        let ready = self.check()?;
        if percent != 0 && (!self.calibrated()? || !ready) {
            self.io.link.interface_connected = 1;
            return Err(NOT_READY);
        }
        // SET acceptance and measured level are independent observations.
        self.readback(true, b"i2c_level_no_ack")?;
        Ok(())
    }

    fn i2c_frequency(&mut self) -> Result<u8> {
        self.io.link.require_version()?;
        self.io.link.dimmer_calibration_valid = 0;
        self.io.link.dimmer_calibration_ready = 0;
        let ready = self.check()?;
        if !self.calibrated()? {
            return Err(b"calibration_in_progress");
        }
        if !ready {
            return Err(NOT_READY);
        }
        let frequency = self.register(FREQUENCY, b"i2c_frequency_no_ack")?;
        if !matches!(frequency, 50 | 60) {
            return Err(b"invalid_frequency_register");
        }
        Ok(frequency)
    }

    fn tx(&mut self, data: &[u8]) -> bool {
        if !matches!(self.port, Port::Uart) || self.uart(TX, data, data.len() as u32) == 0 {
            return false;
        }
        self.last_tx = self.now();
        true
    }

    fn rx(&self, deadline: u64) -> Option<u8> {
        let now = self.now();
        if now >= deadline {
            return None;
        }
        let ms = (deadline - now).div_ceil(1000);
        u8::try_from(self.uart(RX, &[], ms as u32)).ok()
    }

    fn reply(&self, payload: bool) -> Option<u8> {
        let deadline = self.now().saturating_add(200_000);
        for _ in 0..32 {
            if self.rx(deadline)? == 0 {
                return if payload { self.rx(deadline) } else { Some(0) };
            }
        }
        None
    }

    fn request(&mut self, data: &[u8], payload: bool) -> Option<u8> {
        if !matches!(self.port, Port::Uart) || self.uart(FLUSH, &[], 0) == 0 || !self.tx(data) {
            return None;
        }
        self.reply(payload)
    }

    fn uart_level(&mut self) -> Result<u8> {
        match self.request(&[2, b'G', 0], true) {
            Some(level @ 0..=100) => {
                self.connected();
                self.io.link.level(level);
                Ok(level)
            }
            Some(_) => Err(BAD_LEVEL),
            None => Err(b"get_no_ack"),
        }
    }

    pub(super) fn level(&mut self) -> Result<u8> {
        let result = if self.i2c() {
            self.io
                .link
                .require_version()
                .and_then(|_| self.readback(false, b"i2c_get_no_ack"))
        } else {
            self.uart_level()
                .inspect_err(|&e| self.io.link.uart_failure(e == BAD_LEVEL, e))
        };
        result.inspect_err(|&e| {
            self.io.link.dimmer_level_valid = 0;
            self.io.link.error(e);
        })
    }

    pub(super) fn frequency(&mut self) -> Result<u8> {
        if self.i2c() {
            self.i2c_frequency().inspect_err(|&e| self.io.link.error(e))
        } else {
            self.request(&[2, b'R'], true)
                .ok_or(b"frequency_no_ack" as Error)
                .inspect_err(|&e| self.io.link.uart_failure(false, e))
        }
    }

    pub(super) fn recalibrate(&mut self) -> bool {
        if !self.i2c() {
            if self.tx(&[2, b'X']) {
                return true;
            }
            self.io.link.uart_failure(false, b"reset_write_failed");
            return false;
        }
        if !self.io.link.confirmed() {
            self.io.link.error(UNCONFIRMED);
            return false;
        }
        if !self.write_register(COMMAND, 2) {
            self.io.link.interface_connected = 0;
            self.io.link.error(b"i2c_recalibrate_no_ack");
            return false;
        }
        self.io.link.dimmer_calibration_valid = 0;
        self.io.link.dimmer_calibration_ready = 0;
        self.io.link.error(b"");
        true
    }

    pub(super) fn set(&mut self, percent: u8) -> Result<()> {
        if self.i2c() {
            self.i2c_set(percent)
                .inspect_err(|&e| self.io.link.error(e))
        } else if percent <= 100 && self.request(&[2, b'S', 0, percent], false).is_some() {
            Ok(())
        } else {
            Err(SET_NO_ACK)
        }
    }

    pub(super) fn probe(&mut self, mode: u8) -> bool {
        if mode == I2C {
            self.i2c_probe()
                .inspect_err(|&e| self.io.link.error(e))
                .is_ok()
        } else if !self.begin(mode) {
            self.io.link.error(b"uart_init_failed");
            false
        } else {
            self.gap();
            self.uart_level()
                .inspect_err(|_| {
                    self.io.link.uart_failure(false, b"uart_get_no_fresh_reply");
                })
                .is_ok()
        }
    }

    pub(super) fn boot(&mut self) {
        let mode = self.io.link.selected_interface_mode;
        self.io.link.reset();
        self.io.link.error(b"");
        if !self.probe(mode) && !self.probe(other(mode)) {
            self.begin(mode);
            self.io.link.interface_mode = NONE;
            self.io.link.interface_connected = 0;
        }
    }

    fn check_idle(&mut self) -> Result<()> {
        (self.owned() && self.send(CURRENT) != 0 && self.send(SWITCH_GATE) != 0)
            .then_some(())
            .ok_or(PREEMPTED)
    }

    fn committed(&mut self) -> bool {
        self.owned() && self.send(COMMITTED) != 0 && self.owned()
    }

    // None means no byte could have left the port. Once issued, reconcile
    // both modes, even on a lost ACK. Never send a second switch command.
    fn switch_once(&mut self, source: u8) -> Option<bool> {
        if !self.committed() {
            return None;
        }
        if source == UART {
            if !matches!(self.port, Port::Uart)
                || self.uart(FLUSH, &[], 0) == 0
                || !self.committed()
            {
                return None;
            }
            Some(self.tx(&[2, 0x5b]) && self.reply(false).is_some())
        } else if self.i2c() && self.committed() {
            Some(self.write_register(COMMAND, 3))
        } else {
            None
        }
    }

    pub(super) fn select(&mut self, target: u8) -> Result<()> {
        self.check_idle()?;
        if selection(self.driver.selection, target) == 0 {
            return Err(b"selection_persist_failed");
        }
        let l = &mut self.io.link;
        l.selected_interface_mode = target;
        l.interface_selection_persisted = 1;
        self.publish();
        let l = &self.io.link;
        if l.interface_connected == 0
            || l.interface_mode == NONE
            || (l.interface_mode == I2C && !l.confirmed())
        {
            if self.probe(target) {
                return Ok(());
            }
            self.probe(other(target));
        }
        let l = &self.io.link;
        let source = l.interface_mode;
        if source == target && l.interface_connected != 0 {
            return Ok(());
        }
        if source == NONE || l.interface_connected == 0 {
            self.begin(target);
            return Err(b"active_interface_unconfirmed");
        }
        if source == I2C && !l.confirmed() {
            self.begin(target);
            return Err(UNCONFIRMED);
        }
        self.check_idle()?;
        self.gap();
        self.check_idle()?;
        self.set(0)
            .map_err(|_| b"interface_quiesce_failed" as Error)?;
        self.check_idle()?;
        self.gap();
        self.check_idle()?;
        if self.send(ISSUE) == 0 {
            return Err(PREEMPTED);
        }

        self.io.link.reset();
        let Some(ack) = self.switch_once(source) else {
            if !self.probe(source) {
                self.io.link.interface_mode = NONE;
                self.io.link.interface_connected = 0;
                self.begin(target);
            }
            return Err(PREEMPTED);
        };
        if !ack {
            self.io.link.interface_migration_ack_uncertain = 1;
            self.io.link.error(NO_ACK);
        }
        if self.probe(target) {
            return Ok(());
        }
        if self.probe(source) {
            return Err(if ack {
                b"interface_target_probe_failed"
            } else {
                NO_ACK
            });
        }
        self.io.link.interface_mode = NONE;
        self.io.link.interface_connected = 0;
        self.io.link.interface_migration_ack_uncertain = u8::from(!ack);
        self.begin(target);
        Err(if ack {
            b"interface_target_unconfirmed"
        } else {
            b"interface_switch_unconfirmed"
        })
    }
}

fn other(mode: u8) -> u8 {
    if mode == I2C { UART } else { I2C }
}
