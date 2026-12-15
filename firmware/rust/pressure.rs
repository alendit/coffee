//! ADS1110 sampling and quality events. The Port A owner supplies synchronous
//! bus operations and runs the state machine at its next requested deadline.
use core::{ffi::c_void, mem::MaybeUninit};

const PERIOD_US: u64 = 66_667;
const TIMEOUT_US: u64 = 166_667;
const RETRY_US: u64 = 10_000;
const STALE_US: u64 = 500_000;
const CALIBRATION_VERSION: u16 = 3;

const UNAVAILABLE: u8 = 0;
const CONNECTING: u8 = 1;
const CONNECTED: u8 = 2;
const STALE: u8 = 3;
const FAULT: u8 = 4;
const SUSPENDED: u8 = 5;

const I2C_ERROR: u8 = 1;
const TIMEOUT: u8 = 2;
const BUS_SUSPENDED: u8 = 3;
const BUS_RESUMED: u8 = 4;
const OUT_OF_RANGE: u32 = 1;
const I2C_FLAG: u32 = 2;
const BUS_FLAG: u32 = 8;
const I2C_START: u8 = 1;
const I2C_READ: u8 = 2;

#[repr(C)]
pub struct Io {
    pub(crate) context: *mut c_void,
    pub(crate) start: Option<unsafe extern "C" fn(*mut c_void) -> i32>,
    pub(crate) read: Option<unsafe extern "C" fn(*mut c_void, *mut u8) -> i32>,
}

struct Reading {
    code: i16,
    uv: i32,
    mbar: i32,
    in_range: bool,
}

fn decode([hi, lo, flags]: [u8; 3]) -> Option<Reading> {
    if flags & 0x80 != 0 {
        return None;
    }
    let code = i16::from_be_bytes([hi, lo]);
    // ADS1110 gain 1 and the board's 6.1 divider. Round ties away from zero.
    let numerator = i32::from(code) * 1525;
    let uv = (numerator + if code < 0 { -2 } else { 2 }) / 4;
    let pressure = (uv - 500_000) as f32 * (11_000.0 / 2_500_000.0);
    Some(Reading {
        code,
        uv,
        mbar: ((pressure + 0.5) as i32).max(0),
        in_range: uv <= 4_500_000,
    })
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub extern "C" fn coffee_pressure_decode_conversion(
    bytes: Option<&[u8; 3]>,
    code: Option<&mut MaybeUninit<i16>>,
    uv: Option<&mut MaybeUninit<i32>>,
    mbar: Option<&mut MaybeUninit<i32>>,
    in_range: Option<&mut MaybeUninit<bool>>,
) -> bool {
    let (Some(reading), Some(code), Some(uv), Some(mbar), Some(in_range)) =
        (bytes.and_then(|b| decode(*b)), code, uv, mbar, in_range)
    else {
        return false;
    };
    code.write(reading.code);
    uv.write(reading.uv);
    mbar.write(reading.mbar);
    in_range.write(reading.in_range);
    true
}

#[derive(Default, Clone, Copy)]
#[repr(C)]
pub struct Event {
    kind: u8,
    reason: u8,
    pressure_valid: u8,
    has_sample: u8,
    sequence: u32,
    generation: u32,
    quality_flags: u32,
    count: u32,
    i2c_error_code: i32,
    received_us: u64,
    loss_first_us: u64,
    loss_last_us: u64,
    adc_code: i16,
    calibration_version: u16,
    sensor_voltage_uv: i32,
    raw_pressure_millibar: i32,
    filtered_pressure_millibar: i32,
    has_filtered_pressure: u8,
    i2c_operation: u8,
    reserved: [u8; 2],
}

#[derive(Default, Clone, Copy)]
#[repr(C)]
struct I2cDiagnostics {
    last_error_us: u64,
    start_errors: u32,
    read_errors: u32,
    last_error_code: i32,
    last_operation: u8,
}

#[derive(Default, Clone, Copy)]
#[repr(C)]
pub struct Status {
    state: u8,
    bus_available: u8,
    connected: u8,
    sample_valid: u8,
    sample_fresh: u8,
    has_sample: u8,
    has_filtered_pressure: u8,
    reserved: u8,
    sequence: u32,
    sample_sequence: u32,
    generation: u32,
    quality_flags: u32,
    sample_age_ms: u32,
    received_us: u64,
    quality_received_us: u64,
    adc_code: i16,
    calibration_version: u16,
    sensor_voltage_uv: i32,
    raw_pressure_millibar: i32,
    filtered_pressure_millibar: i32,
    consecutive_errors: u32,
    last_reason: u8,
    reserved2: [u8; 3],
    i2c: I2cDiagnostics,
}

#[derive(Default)]
#[cfg_attr(not(target_arch = "xtensa"), repr(C))]
pub struct Acquisition {
    bus_available: u8,
    conversion_pending: u8,
    connected: u8,
    fault_latched: u8,
    next_sequence: u32,
    generation: u32,
    quality_flags: u32,
    consecutive_errors: u32,
    last_reason: u8,
    filter_count: u8,
    filter_next: u8,
    #[cfg(not(target_arch = "xtensa"))]
    reserved: u8,
    conversion_started_us: u64,
    conversion_ready_us: u64,
    conversion_deadline_us: u64,
    next_start_us: u64,
    received_us: u64,
    quality_received_us: u64,
    sequence: u32,
    sample_sequence: u32,
    adc_code: i16,
    sensor_voltage_uv: i32,
    raw_pressure_millibar: i32,
    filtered_pressure_millibar: i32,
    filter_values: [i32; 3],
    sample_valid: u8,
    has_sample: u8,
    has_filtered_pressure: u8,
    #[cfg(not(target_arch = "xtensa"))]
    reserved2: u8,
    i2c: I2cDiagnostics,
}

const _: () = {
    use core::mem::offset_of;
    assert!(size_of::<Event>() == 72);
    assert!(offset_of!(Event, i2c_error_code) == 20);
    assert!(offset_of!(Event, i2c_operation) == 65);
    assert!(size_of::<I2cDiagnostics>() == 24);
    assert!(offset_of!(Status, i2c) == 72);
    #[cfg(not(target_arch = "xtensa"))]
    assert!(offset_of!(Acquisition, i2c) == 112);
};

impl Status {
    fn age(&mut self, now: u64) {
        let age = now.checked_sub(self.received_us);
        self.sample_fresh = (self.sample_valid != 0
            && self.received_us != 0
            && age.is_some_and(|us| us <= STALE_US))
        .into();
        self.sample_age_ms = age
            .filter(|_| self.has_sample != 0)
            .map_or(u32::MAX, |us| (us / 1000).min(u64::from(u32::MAX)) as u32);
    }

    fn offline(&self) -> u8 {
        if self.generation == 0 {
            UNAVAILABLE
        } else {
            SUSPENDED
        }
    }
}

impl Acquisition {
    fn status(&self, now: u64, out: &mut Status) {
        out.bus_available = self.bus_available;
        out.connected = self.connected;
        out.has_sample = self.has_sample;
        out.sample_valid = self.sample_valid;
        out.has_filtered_pressure = self.has_filtered_pressure;
        out.sequence = self.sequence;
        out.sample_sequence = self.sample_sequence;
        out.generation = self.generation;
        out.quality_flags = self.quality_flags;
        out.received_us = self.received_us;
        out.quality_received_us = self.quality_received_us;
        out.adc_code = self.adc_code;
        out.calibration_version = CALIBRATION_VERSION;
        out.sensor_voltage_uv = self.sensor_voltage_uv;
        out.raw_pressure_millibar = self.raw_pressure_millibar;
        out.filtered_pressure_millibar = self.filtered_pressure_millibar;
        out.consecutive_errors = self.consecutive_errors;
        out.last_reason = self.last_reason;
        out.i2c = self.i2c;
        out.age(now);
        out.state = if self.bus_available == 0 {
            out.offline()
        } else if self.fault_latched != 0
            && (self.has_sample != 0 || self.connected != 0 || self.last_reason == TIMEOUT)
        {
            FAULT
        } else if out.sample_fresh != 0 && self.connected != 0 {
            CONNECTED
        } else if self.has_sample != 0 && self.sample_valid != 0 {
            STALE
        } else if self.connected == 0 {
            UNAVAILABLE
        } else {
            CONNECTING
        };
    }

    fn invalidate(&mut self, reason: u8, flags: u32, now: u64, fault: bool) {
        self.sample_valid = 0;
        self.fault_latched = fault.into();
        self.last_reason = reason;
        self.quality_flags = flags;
        self.quality_received_us = now;
        self.filter_count = 0;
        self.filter_next = 0;
        self.has_filtered_pressure = 0;
    }

    fn quality(&self, reason: u8, flags: u32, now: u64, out: &mut Event) {
        *out = Event {
            kind: 2,
            reason,
            sequence: self.sequence,
            generation: self.generation,
            quality_flags: flags,
            count: 1,
            received_us: now,
            loss_first_us: now,
            loss_last_us: now,
            ..Event::default()
        };
    }

    fn fail(&mut self, reason: u8, now: u64, out: &mut Event) -> bool {
        self.conversion_pending = 0;
        self.next_start_us = now.wrapping_add(PERIOD_US);
        let flags = if reason == I2C_ERROR { I2C_FLAG } else { 4 };
        self.invalidate(reason, flags, now, true);
        self.consecutive_errors = self.consecutive_errors.saturating_add(1);
        if self.consecutive_errors != 1 {
            return false;
        }
        self.quality(reason, flags, now, out);
        true
    }

    fn fail_i2c(&mut self, operation: u8, result: Option<i32>, now: u64, out: &mut Event) -> bool {
        let changed = self.quality_flags != I2C_FLAG
            || self.i2c.last_operation != operation
            || Some(self.i2c.last_error_code) != result;
        let first = self.fail(I2C_ERROR, now, out);
        // A missing callback makes the sample unavailable without a driver error.
        let Some(code) = result else { return first };
        let errors = if operation == I2C_START {
            &mut self.i2c.start_errors
        } else {
            &mut self.i2c.read_errors
        };
        *errors = errors.saturating_add(1);
        self.i2c.last_operation = operation;
        self.i2c.last_error_code = code;
        self.i2c.last_error_us = now;
        // Count all retries, but only publish a change during an outage.
        if !first {
            if !changed {
                return false;
            }
            self.quality(I2C_ERROR, I2C_FLAG, now, out);
        }
        out.i2c_operation = operation;
        out.i2c_error_code = code;
        true
    }

    fn sample(&mut self, reading: Reading, now: u64, out: &mut Event) {
        self.conversion_pending = 0;
        self.next_start_us = self.conversion_started_us.wrapping_add(PERIOD_US).max(now);
        self.received_us = now;
        self.adc_code = reading.code;
        self.sensor_voltage_uv = reading.uv;
        self.raw_pressure_millibar = reading.mbar;
        self.has_sample = 1;
        self.sample_sequence = self.sequence;
        self.consecutive_errors = 0;
        *out = Event {
            kind: 1,
            sequence: self.sequence,
            generation: self.generation,
            received_us: now,
            has_sample: 1,
            adc_code: reading.code,
            calibration_version: CALIBRATION_VERSION,
            sensor_voltage_uv: reading.uv,
            raw_pressure_millibar: reading.mbar,
            ..Event::default()
        };
        if !reading.in_range {
            self.invalidate(0, OUT_OF_RANGE, now, true);
            out.quality_flags = OUT_OF_RANGE;
            return;
        }
        self.quality_flags = 0;
        self.quality_received_us = 0;
        self.sample_valid = 1;
        self.fault_latched = 0;
        self.last_reason = 0;
        let slot = self.filter_next % 3;
        self.filter_values[usize::from(slot)] = reading.mbar;
        self.filter_next = (slot + 1) % 3;
        self.filter_count = self.filter_count.saturating_add(1).min(3);
        let [a, b, c] = self.filter_values;
        self.filtered_pressure_millibar = match self.filter_count {
            1 => a,
            2 => (a + b) / 2, // both calibrated readings are in 0..=60_000
            _ => crate::median3(a, b, c),
        };
        self.has_filtered_pressure = 1;
        out.pressure_valid = 1;
        out.has_filtered_pressure = 1;
        out.filtered_pressure_millibar = self.filtered_pressure_millibar;
    }
    fn step(&mut self, io: Option<&Io>, bus: bool, now: u64, event: &mut Event) -> bool {
        if !bus {
            let suspended = self.bus_available != 0;
            if suspended {
                self.quality(BUS_SUSPENDED, BUS_FLAG, now, event);
            }
            self.bus_available = 0;
            self.conversion_pending = 0;
            self.connected = 0;
            self.invalidate(BUS_SUSPENDED, BUS_FLAG, now, false);
            return suspended;
        }

        let mut resumed = false;
        if self.bus_available == 0 {
            resumed = self.last_reason == BUS_SUSPENDED;
            self.bus_available = 1;
            self.generation = self.generation.saturating_add(1);
            self.conversion_pending = 0;
            self.connected = 0;
            self.invalidate(0, 0, if resumed { now } else { 0 }, false);
            self.next_start_us = now;
            if resumed {
                self.quality(BUS_RESUMED, BUS_FLAG, now, event);
            }
        }

        if self.conversion_pending != 0 {
            if now < self.conversion_ready_us {
                return false;
            }
            if now >= self.conversion_deadline_us {
                return self.fail(TIMEOUT, now, event);
            }
            let mut bytes = [0; 3];
            // The synchronous callback writes at most three bytes before returning.
            let result = io.and_then(|io| {
                io.read
                    .map(|read| unsafe { read(io.context, bytes.as_mut_ptr()) })
            });
            if result != Some(0) {
                return self.fail_i2c(I2C_READ, result, now, event);
            }
            self.connected = 1;
            let Some(reading) = decode(bytes) else {
                self.conversion_ready_us =
                    now.wrapping_add(RETRY_US).min(self.conversion_deadline_us);
                return false;
            };
            self.sample(reading, now, event);
            return true;
        }

        if now < self.next_start_us {
            return resumed;
        }
        self.sequence = self.next_sequence.max(1);
        self.next_sequence = self.sequence.wrapping_add(1).max(1);
        // Only the owning task may drive the bus with this context.
        let result = io.and_then(|io| io.start.map(|start| unsafe { start(io.context) }));
        if result != Some(0) {
            self.connected = 0;
            return self.fail_i2c(I2C_START, result, now, event);
        }
        self.conversion_pending = 1;
        self.conversion_started_us = now;
        self.conversion_ready_us = now.wrapping_add(PERIOD_US);
        self.conversion_deadline_us = now.wrapping_add(TIMEOUT_US);
        self.next_start_us = self.conversion_ready_us;
        self.connected = 1;
        if self.has_sample == 0 {
            self.last_reason = 0;
        }
        resumed
    }
}

impl Acquisition {
    pub(crate) fn new() -> Self {
        Self {
            next_sequence: 1,
            ..Self::default()
        }
    }

    // A close and reopen can both happen between samples. In that case the
    // normal suspended step never ran. Discard its conversion and force the
    // same generation change and filter reset on the next sample.
    pub(crate) fn attached(&mut self) {
        if self.bus_available != 0 {
            self.bus_available = 0;
            self.conversion_pending = 0;
            self.last_reason = BUS_SUSPENDED;
        }
    }

    pub(crate) fn wakeup(&self) -> u64 {
        if self.bus_available == 0 {
            0
        } else if self.conversion_pending != 0 {
            self.conversion_ready_us
        } else {
            self.next_start_us
        }
    }
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub extern "C" fn coffee_pressure_acquisition_init(state: Option<&mut MaybeUninit<Acquisition>>) {
    if let Some(state) = state {
        state.write(Acquisition::new());
    }
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub extern "C" fn coffee_pressure_acquisition_next_wakeup_us(state: Option<&Acquisition>) -> u64 {
    state.map_or(0, Acquisition::wakeup)
}

// Keep the two synchronous dispatch sites separately visible to the ELF verifier.
#[inline(never)]
#[unsafe(no_mangle)]
pub extern "C" fn coffee_pressure_acquisition_step(
    state: Option<&mut Acquisition>,
    io: Option<&Io>,
    bus: bool,
    now: u64,
    event: Option<&mut MaybeUninit<Event>>,
    status: Option<&mut MaybeUninit<Status>>,
) -> bool {
    let (Some(state), Some(event), Some(status)) = (state, event, status) else {
        return false;
    };
    let emitted = state.step(io, bus, now, event.write(Event::default()));
    state.status(now, status.write(Status::default()));
    emitted
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_pressure_status_refresh(status: Option<&mut Status>, now: u64) {
    if let Some(s) = status {
        s.age(now);
        if s.bus_available == 0 {
            s.state = s.offline();
        } else if s.state != FAULT && s.sample_valid != 0 && s.sample_fresh == 0 {
            s.state = STALE;
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn full_adc_domain_is_monotone_and_busy_frames_never_publish() {
        let mut previous = 0;
        for code in i16::MIN..=i16::MAX {
            let [hi, lo] = code.to_be_bytes();
            assert!(decode([hi, lo, 0x80]).is_none());
            let reading = decode([hi, lo, 0]).unwrap();
            assert_eq!(reading.code, code);
            assert!(reading.mbar >= previous);
            assert_eq!(reading.in_range, code <= 11803);
            previous = reading.mbar;
        }
    }
}
