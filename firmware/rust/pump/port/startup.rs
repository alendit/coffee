//! A prime lease is valid only for its generation. Recheck it and the
//! independent machine-idle gate after every wait and every exchange.
use super::*;

const DEFERRED: u8 = 1;
const PRIMING: u8 = 2;
const RETRY: u8 = 5;
const READY: u8 = 6;
const TIMEOUT: Error = b"calibration_timeout";
const OWNER_LOST: Error = b"owner_preempted";

enum Failure {
    Preempted(Error),
    Failed(Error),
}

fn interrupted(now: u64, deadline: u64, reason: Error, keep: bool) -> Failure {
    if now >= deadline {
        Failure::Failed(reason)
    } else {
        Failure::Preempted(if keep { reason } else { OWNER_LOST })
    }
}

impl Pump<'_> {
    pub(super) fn owned(&mut self) -> bool {
        self.io.turn.generation != 0 && self.send(OWNED) != 0
    }

    fn current(&mut self) -> bool {
        self.owned() && self.send(STARTUP_GATE) != 0
    }

    fn gap_owned(&mut self) -> bool {
        if !self.current() {
            return false;
        }
        self.gap();
        self.current() && self.current()
    }

    fn zero(&mut self) -> Result<()> {
        self.io.link.dimmer_level_valid = 0;
        match self.set(0) {
            Ok(()) => {
                self.connected();
                Ok(())
            }
            Err(e) => {
                if !self.i2c() {
                    self.io.link.uart_failure(false, e);
                }
                Err(e)
            }
        }
    }

    fn verify(&mut self, deadline: u64) -> core::result::Result<(), Failure> {
        let mut plausible = false;
        let mut failed = false;
        let mut zero_confirmed = false;
        let mut last: Error = b"frequency_no_ack";
        while self.now() < deadline {
            if !self.current() || !self.gap_owned() {
                return Err(interrupted(self.now(), deadline, last, failed));
            }
            let hz = match self.frequency() {
                Err(e) => {
                    last = e;
                    failed = true;
                    if !self.current() {
                        return Err(interrupted(self.now(), deadline, last, true));
                    }
                    continue;
                }
                Ok(hz) => hz,
            };
            self.connected();
            if !self.current() {
                return Err(Failure::Preempted(OWNER_LOST));
            }
            failed = false;
            self.io.turn.frequency_valid = 1;
            self.io.turn.frequency = hz;
            if !(45..=65).contains(&hz) {
                last = b"implausible_frequency";
                if self.i2c() {
                    self.io.link.error(last);
                } else {
                    self.io.link.uart_failure(true, last);
                }
                continue;
            }
            plausible = true;
            if !self.gap_owned() {
                return Err(interrupted(self.now(), deadline, last, false));
            }
            let level = match self.level() {
                Err(e) => {
                    last = e;
                    failed = true;
                    if !self.current() {
                        return Err(interrupted(self.now(), deadline, last, true));
                    }
                    continue;
                }
                Ok(level) => level,
            };
            if !self.current() {
                return Err(Failure::Preempted(OWNER_LOST));
            }
            self.io.turn.level_valid = 1;
            self.io.turn.level = level;
            // I²C requires a successful post-calibration SET and a subsequent
            // independent zero read. A pre-power SET cannot satisfy this.
            if level == 0 && (!self.i2c() || zero_confirmed) {
                return Ok(());
            }
            last = if level == 0 {
                b"zero_set_unconfirmed"
            } else {
                b"dimmer_not_zero"
            };
            if !self.gap_owned() {
                return Err(interrupted(self.now(), deadline, last, false));
            }
            match self.zero() {
                Ok(()) => {
                    zero_confirmed = true;
                    failed = false;
                }
                Err(e) => {
                    failed = true;
                    if self.i2c() {
                        last = e;
                    }
                }
            }
            if !self.current() {
                return Err(interrupted(self.now(), deadline, last, false));
            }
        }
        Err(Failure::Failed(if self.io.turn.frequency_valid == 0 {
            last
        } else if !plausible {
            b"implausible_frequency"
        } else if self.io.turn.level_valid == 0 {
            b"get_no_ack"
        } else {
            last
        }))
    }

    fn attempt(&mut self) -> core::result::Result<(), Failure> {
        if !self.current() || !self.gap_owned() {
            return Err(Failure::Preempted(OWNER_LOST));
        }
        // The dimmer may not yet be powered. This first SET is best effort.
        let zero = self.zero();
        if !self.current() {
            return Err(Failure::Preempted(zero.err().unwrap_or(OWNER_LOST)));
        }
        if self.send(START) == 0 {
            return Err(Failure::Preempted(b"prime_start_failed"));
        }
        let deadline = self.now().saturating_add(3_000_000);
        self.delay(200_000);
        if !self.current() || !self.gap_owned() {
            return Err(interrupted(self.now(), deadline, TIMEOUT, false));
        }
        if !self.recalibrate() {
            return Err(Failure::Failed(b"reset_write_failed"));
        }
        self.verify(deadline)
    }

    fn report(&mut self, state: u8, message: Error) {
        let t = &mut self.io.turn;
        t.state = state;
        copy(&mut t.error, message);
        self.send(STARTUP);
    }

    fn clear_readings(&mut self) {
        let t = &mut self.io.turn;
        t.frequency_valid = 0;
        t.frequency = 0;
        t.level_valid = 0;
        t.level = 0;
    }

    pub(super) fn mismatch(&mut self) {
        self.clear_readings();
        self.report(DEFERRED, b"interface_selection_mismatch");
    }

    pub(super) fn startup(&mut self) {
        if self.io.turn.calibrated != 0 {
            self.wait(u64::MAX, true);
            return;
        }
        self.clear_readings();
        let now = self.now();
        if self.send(STARTUP_GATE) == 0 {
            self.report(DEFERRED, b"machine_not_idle_or_stale");
            let deadline = if self.startup_retry > now {
                self.startup_retry
            } else {
                u64::MAX
            };
            self.wait(deadline, true);
            return;
        }
        if self.startup_retry > now {
            self.report(
                RETRY,
                if self.last_failure.is_empty() {
                    b"retry_interval"
                } else {
                    self.last_failure
                },
            );
            self.wait(self.startup_retry, true);
            return;
        }
        if self.send(CLAIM) == 0 {
            self.report(DEFERRED, b"control_owner_busy");
            self.wait(u64::MAX, true);
            return;
        }
        self.report(PRIMING, b"");
        let mut attempt = self.attempt();
        let owned = self.owned();
        if !self.current() && attempt.is_ok() {
            attempt = Err(Failure::Preempted(OWNER_LOST));
        }
        if attempt.is_err() && owned && self.owned() {
            self.gap();
            if self.owned() {
                let _ = self.zero();
            }
        }
        self.send(RELEASE);
        self.startup_retry = 0;
        match attempt {
            Ok(()) => {
                self.last_failure = b"";
                self.connected();
                self.report(READY, b"");
            }
            Err(Failure::Preempted(reason)) => {
                self.last_failure = reason;
                self.report(DEFERRED, reason);
            }
            Err(Failure::Failed(reason)) => {
                self.last_failure = reason;
                self.report(RETRY, reason);
                self.startup_retry = self.now().saturating_add(RETRY_US);
            }
        }
        self.publish();
    }
}
