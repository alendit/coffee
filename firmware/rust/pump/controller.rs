//! Pressure guard and scale-driven pump tracking. Pressure samples can
//! reduce the requested drive even with normal flow regulation suspended.
use super::{
    Error, Model, Settings, coffee_pump_flow_model_effective_pressure_limit_mbar,
    coffee_pump_flow_model_estimated_opv_mbar, coffee_pump_flow_model_predict,
    coffee_pump_flow_model_target_drive, expf,
};
use core::mem::{MaybeUninit, offset_of};

const FRESH: u64 = 500_000;
const QUALIFY: u64 = 1_000_000;

impl crate::snapshots::Inlet {
    pub(crate) fn tracking_at(&self, now: u64) -> bool {
        self.state == TRACKING.0
            && self.predicted_flow_g_s.is_finite()
            && self.last_sample_us != 0
            && self.last_sample_us <= now
            && now - self.last_sample_us <= FRESH
    }
}

// Pairs of public state and reason codes in pump_strength_status.h.
type Status = (u8, u8);
pub(super) const DISABLED: Status = (0, 1);
pub(super) const NEXT_SHOT: Status = (11, 13);
pub(super) const WAIT_SHOT: Status = (1, 2);
const WAIT_ONSET: Status = (2, 3);
const WAIT_FLOW: Status = (4, 5);
pub(super) const TRACKING: Status = (5, 0);
const LIMITED: Status = (5, 14);
const MAX_POWER: Status = (5, 11);
const MANUAL: Status = (6, 9);
const STALE: Status = (8, 16);
const INVALID: Status = (10, 10);
const RAMPING: Status = (12, 0);
const UNCALIBRATED: Status = (14, 15);

#[derive(Default)]
#[repr(C)]
pub struct Detector {
    complete: u8,
    pub(super) at: u64,
}

#[derive(Clone, Copy)]
#[repr(C)]
pub struct Controller {
    pub(super) enabled: u8,
    pub(super) target_valid: u8,
    pub(super) observed_valid: u8,
    pub(super) seen: u8,
    pub(super) suspended: u8,
    pub(super) invalidated: u8,
    pub(super) at_limit: u8,
    pub(super) inhibited: u8,
    pub(super) limited: u8,
    pub(super) ceiling: u8,
    pub(super) released: u8,
    pub(super) ramp: u8,
    pub(super) pressure_seq: u32,
    pub(super) guard_seq: u32,
    pub(super) limit: u16,
    pub(super) opv: u16,
    pub(super) state: u8,
    pub(super) reason: u8,
    pub(super) delay: u16,
    pub(super) generation: u32,
    pub(super) epoch: u32,
    pub(super) sequence: u32,
    pub(super) sampled: u64,
    pub(super) onset: u64,
    pub(super) controlled: u64,
    pub(super) handoff: u64,
    pub(super) since: u64,
    pub(super) last_flow: u64,
    pub(super) qualified_at: u64,
    pub(super) qualified: u8,
    pub(super) previous_drive: u8,
    pub(super) grams: f32,
    pub(super) seconds: f32,
    pub(super) target: f32,
    pub(super) base: f32,
    pub(super) output: f32,
    pub(super) observed: f32,
    pub(super) predicted: f32,
    pub(super) drive: f32,
    pub(super) error: Error,
    pub(super) correction: i16,
    pub(super) settings: Settings,
}

const _: () = {
    assert!(size_of::<Detector>() == 16);
    assert!(size_of::<Controller>() == 184);
    assert!(offset_of!(Controller, sampled) == 40);
    assert!(offset_of!(Controller, grams) == 100);
    assert!(offset_of!(Controller, error) == 136);
    assert!(offset_of!(Controller, settings) == 156);
};

pub(super) fn fresh(at: u64, now: u64) -> bool {
    at != 0 && at <= now && now - at <= FRESH
}

#[cfg_attr(not(target_arch = "xtensa"), unsafe(no_mangle))]
pub extern "C" fn coffee_pump_flow_handoff_observe(
    detector: Option<&mut Detector>,
    settings: Option<&Settings>,
    target: f32,
    after: u64,
    now: u64,
    pressure_seq: u32,
    pressure_at: u64,
    pressure: i32,
    pressure_fresh: bool,
    valid: bool,
    flow_valid: bool,
    seq: u32,
    received: u64,
    reported: i32,
    output: Option<&mut MaybeUninit<u64>>,
) -> bool {
    let (Some(d), Some(s)) = (detector, settings) else {
        return false;
    };
    if d.complete == 0 {
        let pressure_trigger = pressure_fresh
            && pressure_seq != 0
            && pressure_at >= after
            && fresh(pressure_at, now)
            && pressure >= i32::from(s.handoff_pressure);
        let scale_trigger = valid
            && flow_valid
            && seq != 0
            && received >= after
            && fresh(received, now)
            && (0..=1000).contains(&reported)
            && target.is_finite()
            && target > 0.0
            && reported as f32 / 100.0 >= target;
        d.at = match (pressure_trigger, scale_trigger) {
            (true, true) => pressure_at.min(received),
            (true, false) => pressure_at,
            (false, true) => received,
            (false, false) => return false,
        };
        d.complete = 1;
    }
    if let Some(output) = output {
        output.write(d.at);
    }
    true
}

impl Settings {
    pub(super) fn defaults(out: &mut MaybeUninit<Self>) -> &mut Self {
        // Zero the C padding too, as in the wire-facing initializer.
        let s = unsafe {
            out.as_mut_ptr().write_bytes(0, 1);
            out.assume_init_mut()
        };
        s.enabled = 1;
        s.delay = 2750;
        s.exponent = 1.7822627;
        s.coefficient = 0.1591696;
        s.rate = 0.1;
        s.noise = 0.08;
        s.window = 10;
        s.max_pressure = 9000;
        s.handoff_pressure = 4000;
        s
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_pump_flow_settings_default(out: Option<&mut MaybeUninit<Settings>>) {
    if let Some(out) = out {
        Settings::defaults(out);
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_pump_flow_settings_equal(
    a: Option<&Settings>,
    b: Option<&Settings>,
) -> bool {
    matches!((a,b),(Some(a),Some(b)) if a==b)
}

impl Controller {
    pub(super) fn status(&mut self, (state, reason): Status) {
        self.state = state;
        self.reason = reason;
    }
    pub(super) fn initialize(&mut self) {
        // The entire controller is numeric. Zero inactive fields and padding.
        unsafe { core::ptr::write_bytes(self, 0, 1) };
        self.ceiling = u8::MAX;
        self.settings = *Settings::defaults(&mut MaybeUninit::uninit());
        self.status(DISABLED);
    }

    #[cfg(not(target_arch = "xtensa"))]
    fn init(out: &mut MaybeUninit<Self>) -> &mut Self {
        unsafe {
            out.as_mut_ptr().write_bytes(0, 1);
            let f = out.assume_init_mut();
            f.initialize();
            f
        }
    }

    fn reset(&mut self) {
        self.ramp = 0;
        self.handoff = 0;
        self.since = 0;
        self.last_flow = 0;
        self.qualified_at = 0;
        self.qualified = 0;
    }
    fn qualify(&mut self, s: &Scale, now: u64) {
        if self.qualified != 0 {
            return;
        }
        if self.ramp == 0
            || self.handoff == 0
            || !s.valid
            || !s.flow_valid
            || s.seq == 0
            || s.at < self.handoff
            || !fresh(s.at, now)
            || !(21..=1000).contains(&s.reported)
            || s.at < self.last_flow
        {
            self.since = 0;
            self.last_flow = 0;
            return;
        }
        if s.at == self.last_flow {
            return;
        }
        if self.last_flow == 0 || s.at - self.last_flow > FRESH || s.at < self.since {
            self.since = s.at;
        }
        self.last_flow = s.at;
        if s.at - self.since >= QUALIFY {
            self.qualified = 1;
            self.qualified_at = s.at;
        }
    }
    fn interrupt(&mut self, status: Status) {
        self.suspended = (status == MANUAL) as u8;
        self.observed_valid = 0;
        self.at_limit = 0;
        self.inhibited = 0;
        self.status(status);
    }
}

impl Controller {
    pub(super) fn begin(
        &mut self,
        settings: Option<&Settings>,
        grams: f32,
        seconds: f32,
        base: u8,
    ) {
        self.initialize();
        let Some(s) = settings.filter(|s| s.valid()) else {
            self.status(INVALID);
            return;
        };
        self.settings = *s;
        self.enabled = s.enabled;
        self.delay = s.delay;
        self.grams = grams;
        self.seconds = seconds;
        self.base = f32::from(base);
        self.output = self.base;
        if grams.is_finite() && seconds.is_finite() && grams > 0.0 && seconds > 0.0 {
            self.target = grams / seconds;
            self.target_valid = (self.target.is_finite() && self.target > 0.0) as u8;
        }
        if self.enabled != 0 {
            self.status(if self.target_valid != 0 {
                WAIT_ONSET
            } else {
                INVALID
            });
        }
    }
    pub(super) fn disable(&mut self) {
        self.enabled = 0;
        self.interrupt(DISABLED);
    }
    pub(super) fn manual(&mut self, current: u8) {
        self.output = f32::from(current);
        self.interrupt(MANUAL);
    }
    pub(super) fn handback(&mut self, current: u8, at: u64) {
        self.output = f32::from(current);
        self.controlled = at;
        self.interrupt(WAIT_FLOW);
    }
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub extern "C" fn coffee_pump_flow_controller_init(out: Option<&mut MaybeUninit<Controller>>) {
    if let Some(out) = out {
        Controller::init(out);
    }
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub extern "C" fn coffee_pump_flow_controller_begin_shot(
    out: Option<&mut MaybeUninit<Controller>>,
    settings: Option<&Settings>,
    grams: f32,
    seconds: f32,
    base: u8,
) {
    let Some(out) = out else { return };
    let f = Controller::init(out);
    f.begin(settings, grams, seconds, base);
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub extern "C" fn coffee_pump_flow_controller_disable(flow: Option<&mut Controller>) {
    if let Some(f) = flow {
        f.disable();
    }
}
#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub extern "C" fn coffee_pump_flow_controller_suspend_manual(
    flow: Option<&mut Controller>,
    current: u8,
) {
    if let Some(f) = flow {
        f.manual(current);
    }
}
#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub extern "C" fn coffee_pump_flow_controller_handback(
    flow: Option<&mut Controller>,
    current: u8,
    at: u64,
) {
    if let Some(f) = flow {
        f.handback(current, at);
    }
}
#[cfg_attr(not(target_arch = "xtensa"), unsafe(no_mangle))]
pub extern "C" fn coffee_pump_flow_reset_qualification(flow: &mut Controller) {
    flow.reset();
}
#[cfg_attr(not(target_arch = "xtensa"), unsafe(no_mangle))]
pub extern "C" fn coffee_pump_flow_controller_learning_prediction_allowed(
    flow: Option<&Controller>,
    valid: bool,
    at: u64,
) -> bool {
    flow.is_some_and(|f| {
        valid && f.ramp != 0 && f.qualified != 0 && f.qualified_at != 0 && at >= f.qualified_at
    })
}
#[cfg_attr(not(target_arch = "xtensa"), unsafe(no_mangle))]
pub extern "C" fn coffee_pump_flow_controller_learning_flow_observe(
    flow: Option<&mut Controller>,
    valid: bool,
    seq: u32,
    at: u64,
    reported: i32,
    now: u64,
) {
    if let Some(f) = flow {
        f.qualify(
            &Scale {
                valid,
                flow_valid: valid,
                seq,
                at,
                reported,
                ..Scale::default()
            },
            now,
        );
    }
}

#[derive(Default)]
struct Scale {
    epoch: u32,
    sample_epoch: u32,
    valid: bool,
    flow_valid: bool,
    generation: u32,
    seq: u32,
    at: u64,
    reported: i32,
}

impl Controller {
    fn observe_scale(&mut self, clock: &mut u64, s: &Scale, now: u64) -> bool {
        let current =
            s.valid && s.epoch != 0 && s.sample_epoch == s.epoch && s.seq != 0 && fresh(s.at, now);
        self.invalidated = (s.valid && !current) as u8;
        if self.invalidated != 0
            || (self.seen != 0 && (s.generation != self.generation || s.epoch != self.epoch))
        {
            self.observed_valid = 0;
            self.error = Error::default();
        }
        let new = current
            && (self.seen == 0
                || s.generation != self.generation
                || (s.seq != self.sequence && s.at > *clock));
        if new {
            self.seen = 1;
            self.generation = s.generation;
            self.epoch = s.epoch;
            self.sequence = s.seq;
            *clock = s.at;
            self.observed_valid = (s.flow_valid && (0..=1000).contains(&s.reported)) as u8;
            if self.observed_valid != 0 {
                self.observed = s.reported as f32 / 100.0;
            }
        } else if !fresh(*clock, now) {
            self.observed_valid = 0;
        }
        new
    }
}

#[cfg_attr(not(target_arch = "xtensa"), unsafe(no_mangle))]
pub extern "C" fn coffee_pump_flow_observe_scale(
    flow: &mut Controller,
    clock: &mut u64,
    epoch: u32,
    sample_epoch: u32,
    valid: bool,
    flow_valid: bool,
    generation: u32,
    seq: u32,
    at: u64,
    reported: i32,
    now: u64,
) -> bool {
    flow.observe_scale(
        clock,
        &Scale {
            epoch,
            sample_epoch,
            valid,
            flow_valid,
            generation,
            seq,
            at,
            reported,
        },
        now,
    )
}

struct Pressure<'a> {
    value: i32,
    seq: u32,
    at: u64,
    valid: bool,
    acknowledged: Option<u8>,
    model: Option<&'a Model>,
}

impl Controller {
    fn limits(&mut self, model: Option<&Model>) {
        self.opv = coffee_pump_flow_model_estimated_opv_mbar(model) as u16;
        self.limit =
            coffee_pump_flow_model_effective_pressure_limit_mbar(model, self.settings.max_pressure)
                as u16;
    }

    fn limit_drive(&mut self, p: &Pressure, current: u8) {
        self.limits(p.model);
        if p.seq != 0 && self.guard_seq == p.seq {
            return;
        }
        self.guard_seq = p.seq;
        let limit = i32::from(self.limit);
        let trigger = if limit > 200 { limit - 200 } else { limit };
        let release = (limit - 400).max(0);
        let was = self.limited != 0;
        self.limited = (limit > 0
            && if was {
                p.value > release
            } else {
                p.value >= trigger
            }) as u8;
        if self.limited == 0 {
            return;
        }
        // Latch the first acknowledged ceiling for the rest of the shot.
        if !was {
            self.previous_drive = current;
            if self.ceiling == u8::MAX {
                self.ceiling = p.acknowledged.unwrap_or(u8::MAX);
            }
            self.drive = self.output.min(f32::from(self.ceiling));
        }
        let mut drive = f32::from(current).min(self.drive);
        if let Some(percent) = p.acknowledged {
            drive = drive.min(f32::from(percent));
        }
        if let Some(model) = p.model.filter(|m| m.pressure_valid != 0) {
            drive = drive.min(model.inverse(trigger as f32, true));
        }
        self.drive = (drive - 1.0).max(0.0);
    }

    fn guard(&mut self, p: &Pressure, active: bool, manual: bool, current: u8, normal: bool) -> u8 {
        let was = self.limited != 0;
        if !active {
            self.limited = 0;
            self.ceiling = u8::MAX;
        } else if p.valid {
            self.limit_drive(p, current);
        }
        self.released = (active && was && self.limited == 0) as u8;
        let mut next = current;
        if self.released != 0 && !manual {
            if !normal && current != 0 {
                next = self.previous_drive;
                self.output = f32::from(next);
                self.controlled = p.at;
            } else if normal && self.ramp == 0 {
                next = ((self.base + 0.5) as u8).min(100);
                self.output = self.base;
                self.controlled = p.at;
            }
        }
        let ceiling = if self.limited != 0 {
            self.drive
        } else {
            f32::from(self.ceiling)
        };
        if f32::from(next) > ceiling {
            // Round a nonnegative ceiling like lroundf, without first
            // rounding ceiling+0.5 to single precision.
            let whole = ceiling as u8;
            next = whole.saturating_add((ceiling - f32::from(whole) >= 0.5) as u8);
        }
        self.output = self.output.min(ceiling);
        self.inhibited = self.limited;
        if self.limited != 0 {
            self.status(LIMITED);
            self.predicted = f32::NAN;
        }
        next
    }

    fn track(&mut self, p: &Pressure, current: u8, just_completed: bool) -> Option<u8> {
        let pressure = p.value as f32;
        let correction = if self.error.received != 0 {
            expf(self.error.log_ratio)
        } else {
            1.0
        };
        let (exponent, coefficient) = (self.settings.exponent, self.settings.coefficient);
        self.predicted = coffee_pump_flow_model_predict(
            p.model,
            f32::from(current),
            pressure,
            exponent,
            coefficient,
        ) * correction;
        let target = coffee_pump_flow_model_target_drive(
            p.model,
            self.target / correction,
            pressure,
            exponent,
            coefficient,
        );
        self.limits(p.model);
        if !self.predicted.is_finite() || !target.is_finite() {
            self.status(UNCALIBRATED);
            return None;
        }
        let adjust = ((correction - 1.0) * 100.0).clamp(-32768.0, 32767.0) + 0.5;
        let truncated = adjust as i16;
        self.correction = truncated.saturating_sub((adjust < f32::from(truncated)) as i16);
        self.drive = target.min(f32::from(self.ceiling));
        self.output = self.drive.clamp(0.0, 100.0);
        self.controlled = if just_completed {
            p.at.max(self.handoff)
        } else {
            p.at
        };
        self.at_limit = (self.drive >= 99.999) as u8;
        self.status(if self.at_limit != 0 {
            MAX_POWER
        } else {
            TRACKING
        });
        Some((self.output + 0.5) as u8)
    }
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub extern "C" fn coffee_pump_flow_controller_observe(
    flow: Option<&mut Controller>,
    active: bool,
    manual: bool,
    current: u8,
    _onset_valid: bool,
    _onset: u64,
    epoch: u32,
    _onset_epoch: u32,
    sample_epoch: u32,
    valid: bool,
    flow_valid: bool,
    generation: u32,
    seq: u32,
    at: u64,
    reported: i32,
    now: u64,
    out: Option<&mut MaybeUninit<u8>>,
    _shot_epoch: u32,
    pressure_fresh: bool,
    value: i32,
    model: Option<&Model>,
    pressure_seq: u32,
    received: u64,
    ramp: bool,
    accepted_valid: bool,
    accepted: u8,
    normal: bool,
    handoff: u64,
) -> bool {
    let (Some(f), Some(out)) = (flow, out) else {
        return false;
    };
    let m = crate::snapshots::Measurements {
        scale_flow_epoch: sample_epoch,
        scale_valid: valid as u8,
        scale_flow_valid: flow_valid as u8,
        scale_generation: generation,
        scale_sequence: seq,
        scale_received_us: at,
        reported_flow_cg_s: reported,
        filtered_pressure_mbar: value,
        pressure_sequence: pressure_seq,
        pressure_received_us: received,
        ..crate::snapshots::Measurements::EMPTY
    };
    let desired = regulate(
        f,
        &Regulation {
            active,
            manual,
            current,
            epoch,
            now,
            m: &m,
            pressure_fresh,
            model,
            ramp: ramp.then_some(handoff),
            acknowledged: accepted_valid.then_some(accepted),
            normal,
        },
    );
    out.write(desired);
    desired != current
}

pub(super) struct Regulation<'a> {
    pub(super) active: bool,
    pub(super) manual: bool,
    pub(super) current: u8,
    pub(super) epoch: u32,
    pub(super) now: u64,
    pub(super) m: &'a crate::snapshots::Measurements,
    pub(super) pressure_fresh: bool,
    pub(super) model: Option<&'a Model>,
    pub(super) ramp: Option<u64>,
    pub(super) acknowledged: Option<u8>,
    pub(super) normal: bool,
}

pub(super) fn regulate(f: &mut Controller, t: &Regulation<'_>) -> u8 {
    let Regulation {
        active,
        manual,
        current,
        epoch,
        now,
        m,
        pressure_fresh,
        model,
        acknowledged,
        normal,
        ..
    } = *t;
    let ramp = t.ramp.is_some();
    let handoff = t.ramp.unwrap_or(0);
    let at = m.scale_received_us;
    let received = m.pressure_received_us;
    let value = m.filtered_pressure_mbar;
    let pressure_seq = m.pressure_sequence;
    f.at_limit = 0;
    f.correction = 0;
    let pressure_at = if received != 0 { received } else { at };
    let just_completed = ramp && f.ramp == 0;
    if just_completed {
        f.handoff = if handoff != 0 { handoff } else { pressure_at };
    } else if !ramp {
        f.reset();
    }
    f.ramp = ramp as u8;
    let pressure = Pressure {
        value,
        seq: pressure_seq,
        at: pressure_at,
        model,
        valid: pressure_fresh && value >= 0 && fresh(pressure_at, now),
        acknowledged,
    };
    let manual = manual || f.suspended != 0;
    let requested = f.guard(&pressure, active, manual, current, normal);
    if !normal {
        return requested;
    }
    let sample = Scale {
        epoch,
        sample_epoch: m.scale_flow_epoch,
        valid: m.scale_valid != 0,
        flow_valid: m.scale_flow_valid != 0,
        generation: m.scale_generation,
        seq: m.scale_sequence,
        at,
        reported: m.reported_flow_cg_s,
    };
    if active && f.target_valid != 0 {
        f.qualify(&sample, now);
    }
    if f.enabled == 0 {
        if f.limited == 0 {
            f.status(DISABLED);
        }
        return requested;
    }
    if !active {
        f.status(WAIT_SHOT);
        return requested;
    }
    if f.target_valid == 0 {
        if f.limited == 0 {
            f.status(INVALID);
        }
        return requested;
    }
    if manual {
        f.suspended = 1;
        if f.limited == 0 {
            f.output = f32::from(current);
            f.status(MANUAL);
        }
        f.observed_valid = 0;
        return requested;
    }
    let mut clock = f.sampled;
    f.observe_scale(&mut clock, &sample, now);
    f.sampled = clock;
    if !pressure.valid {
        f.status(STALE);
        return requested;
    }
    if f.limited == 0 && !model.is_some_and(Model::valid) {
        f.status(UNCALIBRATED);
        return requested;
    }
    if pressure_seq != 0 && pressure_seq == f.pressure_seq && !just_completed {
        return requested;
    }
    f.pressure_seq = pressure_seq;
    if f.limited != 0 {
        f.controlled = pressure_at;
        return requested;
    }
    if !ramp {
        f.status(RAMPING);
        f.drive = f32::from(requested);
        f.output = f.drive;
        f.predicted = f32::NAN;
        f.controlled = pressure_at;
        return requested;
    }
    f.track(&pressure, current, just_completed)
        .unwrap_or(requested)
}
