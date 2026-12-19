//! Display task accounting. The profile is cumulative across VM restarts.
//! All counters preserve the wire format's unsigned wrap semantics.
#![forbid(unsafe_code)]
use super::{Input, Reason};
use crate::snapshots::{DataPlaneStatus as Status, DisplayProfile, copy_text};

pub(super) struct Metrics {
    pub profile: DisplayProfile,
    cycle: u64,
    presented: u64,
}

fn sample(buckets: &mut [u32; 64], elapsed: u64) {
    let count = &mut buckets[(elapsed / 5000).min(63) as usize];
    *count = count.wrapping_add(1);
}

impl Metrics {
    pub const NEW: Self = Self {
        profile: DisplayProfile::EMPTY,
        cycle: 0,
        presented: 0,
    };

    pub fn begin(&mut self, now: u64) {
        let p = &mut self.profile;
        p.cycles = p.cycles.wrapping_add(1);
        if self.cycle != 0 {
            sample(&mut p.cycle_intervals, now.wrapping_sub(self.cycle));
        }
        self.cycle = now;
    }

    pub fn finish(&mut self, status: &mut Status, render_done: u64, now: u64, stale: bool) -> bool {
        let prepare = render_done.wrapping_sub(self.cycle);
        let push = now.wrapping_sub(render_done);
        let p = &mut self.profile;
        p.presentations = p.presentations.wrapping_add(1);
        p.prepare_us = p.prepare_us.wrapping_add(prepare);
        p.push_us = p.push_us.wrapping_add(push);
        sample(&mut p.prepare_times, prepare);
        sample(&mut p.push_times, push);
        if self.presented != 0 {
            sample(&mut p.present_intervals, now.wrapping_sub(self.presented));
        }
        self.presented = now;
        status.display_renders = status.display_renders.wrapping_add(1);
        status.display_ui_stale = u8::from(stale);
        status.last_render_us = prepare;
        status.last_push_us = push;
        status.max_render_us = status.max_render_us.max(prepare);
        status.max_push_us = status.max_push_us.max(push);
        let late = now.wrapping_sub(self.cycle) >= 200_000;
        if late {
            status.display_skipped = status.display_skipped.wrapping_add(1);
        }
        late
    }
}

pub(super) fn plan(s: &mut Status, reason: Reason, manual: bool) {
    let label: &[u8] = match reason {
        Reason::Uart => b"uart",
        Reason::Manual => b"manual",
        Reason::Ota => b"ota",
        Reason::Restoring => b"restoring_ui",
        Reason::KeptAwake => b"sleep_disabled",
        Reason::Idle => b"uart_idle",
    };
    copy_text(&mut s.display_power_reason, label);
    s.display_manual_wakes = s.display_manual_wakes.wrapping_add(u32::from(manual));
}

pub(super) fn sleep(s: &mut Status, input: &Input, at: u64) {
    s.display_awake = 0;
    s.display_sleep_transitions = s.display_sleep_transitions.wrapping_add(1);
    s.display_last_sleep_us = at;
    s.display_last_sleep_uart_age_ms = if input.uart == 0 {
        u32::MAX
    } else {
        u32::try_from(input.now.saturating_sub(input.uart) / 1000).unwrap_or(u32::MAX)
    };
}

pub(super) fn wake(s: &mut Status, at: u64) {
    s.display_awake = 1;
    s.display_wake_transitions = s.display_wake_transitions.wrapping_add(1);
    s.display_last_wake_us = at;
}
