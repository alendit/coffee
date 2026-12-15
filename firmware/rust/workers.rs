//! Task-local worker state. Platform adapters borrow a single work item at
//! a time. No queue payload, SQLite object or screen buffer is copied here.
use crate::Context;
use core::ptr::NonNull;

#[cfg(target_arch = "xtensa")]
unsafe extern "C" {
    fn telemetry_service(turn: &mut Turn);
}

#[cfg(not(target_arch = "xtensa"))]
callback!(dispatch, Dispatch, () -> ());

#[repr(C)]
pub struct TelemetryDriver {
    context: Context,
    #[cfg(not(target_arch = "xtensa"))]
    service: Dispatch,
    chord_us: u64,
}

#[repr(u8)]
enum Phase {
    Initialize,
    Snapshot,
    Receive,
    Qualify,
    Reconcile,
    Publish,
}

// The telemetry adapter supplies the most recent snapshot, then consumes
// the bounded wait. It owns the detached input.
#[repr(C)]
struct Turn {
    now: u64,
    rise: u64,
    context: Context,
    wait_ms: u32,
    phase: Phase,
    drained: bool,
}

impl Turn {
    fn run(&mut self, _driver: &TelemetryDriver, phase: Phase) {
        self.phase = phase;
        // The adapter borrows this detached turn synchronously. Its context
        // belongs exclusively to this task for the duration of the loop.
        #[cfg(target_arch = "xtensa")]
        unsafe {
            telemetry_service(self)
        }
        #[cfg(not(target_arch = "xtensa"))]
        dispatch(_driver.service, (self as *mut Self).cast());
    }
}

fn wait_ms(now: u64, rise: u64, chord: u64) -> u32 {
    if rise == 0 {
        return 100;
    }
    let Some(deadline) = rise.checked_add(chord).and_then(|n| n.checked_add(1)) else {
        return 100;
    };
    deadline.saturating_sub(now).min(100_000).div_ceil(1000) as u32
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_telemetry_task(driver: &mut TelemetryDriver) {
    // Take the startup allocation once. The caller cannot retain an alias
    // through the driver table after this handoff.
    let Some(state) = NonNull::new(core::mem::replace(
        &mut driver.context,
        core::ptr::null_mut(),
    )) else {
        return;
    };
    let mut turn = Turn {
        now: 0,
        rise: 0,
        context: state.as_ptr(),
        wait_ms: 0,
        phase: Phase::Initialize,
        drained: false,
    };
    turn.run(driver, Phase::Initialize);
    loop {
        turn.run(driver, Phase::Snapshot);
        turn.wait_ms = wait_ms(turn.now, turn.rise, driver.chord_us);
        turn.run(driver, Phase::Receive);
        // A queued machine edge can still qualify the chord. Settle the
        // recorder only after dispatch, before publishing a detached view.
        if turn.drained {
            turn.run(driver, Phase::Qualify);
        }
        turn.run(driver, Phase::Reconcile);
        turn.run(driver, Phase::Publish);
    }
}

#[repr(u8)]
#[derive(Clone, Copy)]
enum Work {
    Start,
    Capture,
    Shots,
    Debug,
    Log,
    History,
    Ota,
    Flush,
    Mount,
    Database,
    Finish,
}

// Zero is the unique startup state. Subsequent transitions receive only
// the result of the operation just completed by the storage task.
pub struct Storage {
    retry: u64,
    flush: u64,
    now: u64,
    last: Work,
    mounted: bool,
    activity: u8,
}

const _: () = assert!(Work::Start as u8 == 0);
const _: () = assert!(size_of::<Storage>() <= 32 && align_of::<Storage>() <= 8);

#[repr(C)]
pub struct Receipt {
    clock: u64,
    database_retry: u64,
    work: u8,
    mounted: bool,
    database_ready: bool,
}

#[repr(C)]
pub struct Command {
    work: Work,
    mounted: bool,
    sample: bool,
    sleep: bool,
}

const HAD_RECORD: u8 = 1;
const DID_OPERATION: u8 = 2;

impl Storage {
    fn step(&mut self, reply: &Receipt) -> Work {
        use Work::*;
        match self.last {
            Start => {
                self.mounted = reply.mounted;
                self.retry = reply.clock.wrapping_add(5_000_000);
                self.flush = reply.clock.wrapping_add(1_000_000);
                return Capture;
            }
            Finish => {
                self.activity = 0;
                return Capture;
            }
            Capture => {
                self.activity = reply.work;
                return Shots;
            }
            Shots => {
                self.activity |= reply.work;
                return if self.mounted { Debug } else { Log };
            }
            Debug => {
                self.activity |= reply.work;
                return Log;
            }
            Log => {
                self.activity |= reply.work;
                return History;
            }
            History => {
                self.activity |= reply.work;
                return Ota;
            }
            Ota => {
                self.activity |= reply.work;
                self.now = reply.clock;
                if self.mounted && self.now >= self.flush {
                    return Flush;
                }
                if !self.mounted && self.now >= self.retry {
                    return Mount;
                }
            }
            Flush => {
                self.activity |= reply.work;
                if reply.work != 0 {
                    self.flush = self.now.wrapping_add(1_000_000);
                }
            }
            Mount => {
                self.mounted = reply.mounted;
                self.retry = reply.clock.wrapping_add(5_000_000);
                self.activity |= DID_OPERATION;
            }
            Database => {
                self.activity |= DID_OPERATION;
                return Finish;
            }
        }
        if self.mounted && !reply.database_ready && self.now >= reply.database_retry {
            Database
        } else {
            Finish
        }
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_storage_next(storage: &mut Storage, reply: &Receipt) -> Command {
    storage.last = storage.step(reply);
    Command {
        work: storage.last,
        mounted: storage.mounted,
        sample: storage.activity & DID_OPERATION != 0,
        sleep: storage.activity & HAD_RECORD == 0,
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn qualification_wait_is_strict_and_bounded() {
        assert_eq!(wait_ms(2000, 1000, 1000), 1);
        assert_eq!(wait_ms(2001, 1000, 1000), 0);
        assert_eq!(wait_ms(1, 0, 0), 100);
        assert_eq!(wait_ms(1, u64::MAX, 45), 100);
        assert_eq!(wait_ms(1, 10, 500_000), 100);
    }
}
