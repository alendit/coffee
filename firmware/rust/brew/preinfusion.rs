//! Pressure acquisition and the two optional bloom phases.
#[cfg(not(target_arch = "xtensa"))]
use super::profile::Exit;
#[cfg(not(target_arch = "xtensa"))]
use core::mem::MaybeUninit;

const ACQUIRE: u8 = 1;
pub(crate) const BLOOM: u8 = 2;
pub(crate) const BREW: u8 = 3;
pub(crate) const FAILED: u8 = 4;
pub(crate) const PRESSURIZED: u8 = 5;
const MISSING: u8 = 1;
const TIMEOUT: u8 = 2;

#[derive(Default)]
#[repr(C)]
pub struct Controller {
    pub(crate) enabled: u8,
    pub(crate) phase: u8,
    reason: u8,
    stop_failed: u8,
    stop_issued: u8,
    percent: u8,
    pressure: u16,
    pub(crate) generation: u32,
    deadline: u64,
    pressurized_until: u64,
    bloom_until: u64,
    bloom_start: u64,
    bloom_end: u64,
    brew_start: u64,
    drive_at: u64,
    drive: f32,
    zero_flow: u8,
}
const _: () = {
    assert!(size_of::<Controller>() == 80);
    assert!(core::mem::offset_of!(Controller, deadline) == 16);
};

impl Controller {
    #[cfg(not(target_arch = "xtensa"))]
    fn init(out: &mut MaybeUninit<Self>) -> &mut Self {
        // All fields are numeric. Zero denotes the inactive phase.
        unsafe {
            out.as_mut_ptr().write_bytes(0, 1);
            out.assume_init_mut()
        }
    }

    fn fail(&mut self, reason: u8) -> bool {
        if self.enabled == 0 || matches!(self.phase, FAILED | BREW) || !(1..=4).contains(&reason) {
            return false;
        }
        self.phase = FAILED;
        self.reason = reason;
        true
    }

    fn bloom(&mut self, now: u64, end: u64) -> bool {
        self.phase = BLOOM;
        self.bloom_start = now;
        self.bloom_until = end;
        true
    }
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub extern "C" fn coffee_preinfusion_init(out: Option<&mut MaybeUninit<Controller>>) {
    if let Some(out) = out {
        Controller::init(out);
    }
}

impl Controller {
    #[allow(clippy::too_many_arguments)]
    fn start_if(
        &mut self,
        enabled: bool,
        percent: u8,
        pressure: u16,
        bloom: f32,
        start: u64,
        pressurized: f32,
        abort: f32,
    ) -> Option<bool> {
        if start == 0
            || !(1..=100).contains(&percent)
            || !(100..=11000).contains(&pressure)
            || !(0.1..=30.0).contains(&bloom)
            || !(0.0..=30.0).contains(&pressurized)
        {
            return None;
        }
        *self = Self::default();
        if !enabled {
            return Some(true);
        }
        let Some(deadline) = start.checked_add((abort * 1_000_000.0) as u64) else {
            return Some(false);
        };
        self.enabled = 1;
        self.phase = ACQUIRE;
        self.percent = percent;
        self.pressure = pressure;
        self.deadline = deadline;
        Some(true)
    }

    pub(crate) fn start(
        &mut self,
        percent: u8,
        pressure: u16,
        bloom: f32,
        start: u64,
        pressurized: f32,
        abort: f32,
    ) -> bool {
        self.start_if(true, percent, pressure, bloom, start, pressurized, abort) == Some(true)
    }
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub extern "C" fn coffee_preinfusion_begin(
    out: Option<&mut MaybeUninit<Controller>>,
    enabled: bool,
    percent: u8,
    pressure: u16,
    bloom: f32,
    start: u64,
    pressurized: f32,
    abort: &Exit,
) -> bool {
    let Some(out) = out else { return false };
    let mut c = Controller::default();
    let Some(ok) = c.start_if(
        enabled,
        percent,
        pressure,
        bloom,
        start,
        pressurized,
        abort.value,
    ) else {
        return false;
    };
    out.write(c);
    ok
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_preinfusion_fail(controller: Option<&mut Controller>, reason: u8) -> bool {
    controller.is_some_and(|c| c.fail(reason))
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_preinfusion_stop_request_failed(controller: Option<&mut Controller>) {
    if let Some(c) = controller.filter(|c| c.enabled != 0 && c.phase == FAILED) {
        c.stop_failed = 1;
    }
}

fn until(now: u64, duration: f32) -> Option<u64> {
    // Duration was admitted in [0,30] seconds, including fractional seconds.
    now.checked_add(u64::from((duration * 1_000_000.0 + 0.5) as u32))
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_preinfusion_observe(
    controller: Option<&mut Controller>,
    active: bool,
    now: u64,
    valid: bool,
    fresh: bool,
    pressure: i32,
    bloom: f32,
    pressurized: f32,
) -> bool {
    let Some(c) = controller.filter(|c| c.enabled != 0 && now != 0) else {
        return false;
    };
    if !active {
        if c.phase == BLOOM && c.bloom_end == 0 {
            c.bloom_end = now;
        }
        return false;
    }
    match c.phase {
        ACQUIRE if !valid || !fresh => c.fail(MISSING),
        // A sample reaching the threshold right at the deadline wins.
        ACQUIRE if pressure >= i32::from(c.pressure) => {
            let (Some(end), Some(pressurized_end)) = (until(now, bloom), until(now, pressurized))
            else {
                return c.fail(TIMEOUT);
            };
            if pressurized_end > now {
                c.phase = PRESSURIZED;
                c.pressurized_until = pressurized_end;
                c.bloom_until = 0;
                true
            } else {
                c.bloom(now, end)
            }
        }
        ACQUIRE if now >= c.deadline => c.fail(TIMEOUT),
        PRESSURIZED if now >= c.pressurized_until => {
            let Some(end) = until(now, bloom) else {
                return c.fail(TIMEOUT);
            };
            c.bloom(now, end)
        }
        BLOOM if now >= c.bloom_until => {
            c.bloom_end = now;
            c.brew_start = now;
            c.phase = BREW;
            true
        }
        _ => false,
    }
}
