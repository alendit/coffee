//! Display task accounting. The profile is cumulative across VM restarts.
//! All counters preserve the wire format's unsigned wrap semantics.
#![forbid(unsafe_code)]
use super::{Input, Reason};
use crate::snapshots::{DataPlaneStatus as Status, DisplayProfile, copy_text};

pub(super) struct Metrics {
    pub profile: DisplayProfile,
    pub counters: Counters,
    pub ui: Ui,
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
        counters: Counters::NEW,
        ui: Ui::NEW,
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

    pub fn finish(&mut self, render_done: u64, now: u64) -> bool {
        let status = &mut self.counters;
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
        status.last_render_us = prepare;
        status.last_push_us = push;
        status.max_render_us = status.max_render_us.max(prepare);
        status.max_push_us = status.max_push_us.max(push);
        let late = now.wrapping_sub(self.cycle) >= 200_000;
        if late {
            status.skip(false);
        }
        late
    }
}

pub(super) fn plan(s: &mut Counters, reason: Reason, manual: bool) {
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

pub(super) fn sleep(s: &mut Counters, input: &Input, at: u64) {
    s.display_sleep_transitions = s.display_sleep_transitions.wrapping_add(1);
    s.display_last_sleep_us = at;
    s.display_last_sleep_uart_age_ms = if input.uart == 0 {
        u32::MAX
    } else {
        u32::try_from(input.now.saturating_sub(input.uart) / 1000).unwrap_or(u32::MAX)
    };
}

pub(super) fn wake(s: &mut Counters, at: u64) {
    s.display_wake_transitions = s.display_wake_transitions.wrapping_add(1);
    s.display_last_wake_us = at;
}

// Keep counters in the display owner across workspace replacement. The
// public data-plane record is only a detached copy at snapshot time.
pub(super) struct Counters {
    display_skipped: u32,
    display_stale_skipped: u32,
    display_manual_wakes: u32,
    display_errors: u32,
    display_sleep_transitions: u32,
    display_wake_transitions: u32,
    display_last_sleep_uart_age_ms: u32,
    display_power_reason: [u8; 16],
    display_last_sleep_us: u64,
    display_last_wake_us: u64,
    last_render_us: u64,
    last_push_us: u64,
    max_render_us: u64,
    max_push_us: u64,
}

impl Counters {
    const NEW: Self = Self {
        display_skipped: 0,
        display_stale_skipped: 0,
        display_manual_wakes: 0,
        display_errors: 0,
        display_sleep_transitions: 0,
        display_wake_transitions: 0,
        display_last_sleep_uart_age_ms: 0,
        display_power_reason: [0; 16],
        display_last_sleep_us: 0,
        display_last_wake_us: 0,
        last_render_us: 0,
        last_push_us: 0,
        max_render_us: 0,
        max_push_us: 0,
    };

    pub fn skip(&mut self, asleep: bool) {
        let count = if asleep {
            &mut self.display_stale_skipped
        } else {
            &mut self.display_skipped
        };
        *count = count.wrapping_add(1);
    }

    pub fn canvas_error(&mut self) {
        self.display_errors = self.display_errors.wrapping_add(1);
    }
}

impl Metrics {
    pub fn snapshot(&self, out: &mut Status) {
        out.display_ui_storage_available = self.ui.storage.into();
        out.display_ui_available = self.ui.available.into();
        out.display_ui_stale = super::coffee_display_ui_stale(self.ui.available).into();
        out.display_ui_generation = self.ui.generation;
        out.display_ui_command_count = self.ui.count;
        out.display_ui_last_publish_us = self.ui.published;
        out.display_ui_errors = self.ui.errors;
        out.display_renders = self.profile.presentations as u32;
        out.display_awake = super::handoff::awake().into();
        out.display_skipped = self.counters.display_skipped;
        out.display_stale_skipped = self.counters.display_stale_skipped;
        out.display_manual_wakes = self.counters.display_manual_wakes;
        out.display_errors = self.counters.display_errors;
        out.display_sleep_transitions = self.counters.display_sleep_transitions;
        out.display_wake_transitions = self.counters.display_wake_transitions;
        out.display_last_sleep_uart_age_ms = self.counters.display_last_sleep_uart_age_ms;
        out.display_power_reason = self.counters.display_power_reason;
        out.display_last_sleep_us = self.counters.display_last_sleep_us;
        out.display_last_wake_us = self.counters.display_last_wake_us;
        out.last_render_us = self.counters.last_render_us;
        out.last_push_us = self.counters.last_push_us;
        out.max_render_us = self.counters.max_render_us;
        out.max_push_us = self.counters.max_push_us;
    }
}

pub(super) struct Ui {
    pub generation: u32,
    pub available: bool,
    storage: bool,
    errors: u32,
    count: u16,
    published: u64,
}

impl Ui {
    pub fn inputs(&self, input: &mut Input, now: u64, uart: u64, wake: Option<u64>) {
        *input = Input {
            now,
            uart,
            requested_until: wake.unwrap_or(0),
            generation: self.generation,
            idle_ms: 30_000,
            awake: input.awake,
            stale: super::coffee_display_ui_stale(self.available),
            button: false,
            overlay: false,
        };
    }

    const NEW: Self = Self {
        generation: 0,
        available: false,
        storage: false,
        errors: 0,
        count: 0,
        published: 0,
    };

    pub fn invalidate(&mut self) {
        self.available = false;
    }

    #[cfg(any(target_arch = "xtensa", feature = "screen-host"))]
    pub fn error(&mut self) {
        self.errors = self.errors.wrapping_add(1);
    }

    #[cfg(any(target_arch = "xtensa", feature = "screen-host"))]
    pub fn storage(&mut self, available: bool) {
        self.storage = available;
        if !available {
            self.error();
        }
    }

    #[cfg(any(target_arch = "xtensa", feature = "screen-host"))]
    pub fn publish(&mut self, generation: u32, count: u16, now: u64) {
        self.generation = generation;
        self.count = count;
        self.published = now;
        self.available = true;
    }
}
