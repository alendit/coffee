//! Startup runs on the attaching thread. A retry resumes at the first
//! missing worker, never at the beginning of a live worker's lifetime.
#![forbid(unsafe_code)]

use crate::{boot_adapter as io, storage::resources};
use core::ffi::CStr;
use io::{Brew, Telemetry};

enum Phase {
    Fresh,
    Gate(Brew, Telemetry),
    Reader(Brew, Telemetry),
    Display(Brew),
    Running,
}

pub(super) struct Startup {
    capture: bool,
    editing: bool,
    ring: bool,
    phase: Phase,
}

fn entering(stage: &'static CStr) {
    io::checkpoint(stage, c"enter", None);
}

fn ready(stage: &'static CStr) {
    io::checkpoint(stage, c"ok", None);
}

fn optional(stage: &'static CStr, ok: bool, error: &'static CStr) {
    if ok {
        ready(stage);
    } else {
        io::checkpoint(stage, c"degraded", Some(error));
    }
}

impl Startup {
    pub(super) const EMPTY: Self = Self {
        capture: false,
        editing: false,
        ring: false,
        phase: Phase::Fresh,
    };

    // The mutexes and machine ring have boot lifetime. Unlike the UI
    // allocation, a missing UI mutex can be retried on a warm attachment.
    fn initialize(&mut self, cold: bool) -> bool {
        if cold {
            io::begin();
        }
        io::initialize();
        if !self.capture {
            entering(c"display_capture_mutex_enter");
            let before = io::sample();
            if !io::capture_lock() {
                io::failure(c"display capture mutex", before);
                return false;
            }
            self.capture = true;
            ready(c"display_capture_mutex_ready");
        }
        if cold {
            entering(c"display_ui_storage_enter");
        }
        let available = crate::display::open_layout();
        if cold {
            optional(
                c"display_ui_storage_returned",
                available,
                c"display UI storage unavailable",
            );
        }
        if !self.editing {
            if cold {
                entering(c"display_ui_mutex_enter");
            }
            self.editing = io::ui_lock();
            if !self.editing {
                crate::display::ui_error();
            }
            if cold {
                optional(
                    c"display_ui_mutex_returned",
                    self.editing,
                    c"display UI mutex unavailable",
                );
            }
        }
        true
    }

    fn cold_start(&mut self) -> Option<(Brew, Telemetry)> {
        if !io::wake_init() {
            return None;
        }
        if !self.ring {
            entering(c"machine_event_ring_enter");
            let before = io::sample();
            if !io::ring() {
                io::failure(c"machine event PSRAM ring", before);
                return None;
            }
            self.ring = true;
            ready(c"machine_event_ring_ready");
        }
        entering(c"target_fallback_read_enter");
        io::checkpoint(
            c"target_fallback_read_returned",
            crate::jobs::restore_target(),
            None,
        );
        crate::display::reset_capture();
        entering(c"startup_queues_enter");
        let queues = io::Queues::allocate()?;
        ready(c"startup_queues_ready");
        entering(c"shot_query_buffers_enter");
        let storage = io::Storage::allocate()?;
        ready(c"shot_query_buffers_ready");
        let brew = Brew::allocate()?;
        let reader = Telemetry::allocate()?;

        // Storage can run before create returns. Bind its queues first,
        // but keep BLE and the other producers out until rollback is
        // impossible. The optional pair of history rows can degrade.
        let queues = queues.bind();
        resources::prepare();
        entering(c"storage_task_create_enter");
        let before = io::sample();
        if let Err(_storage) = storage.launch() {
            io::task_failure(c"storage task", before);
            resources::rollback();
            return None;
        }
        resources::publish();
        queues.publish();
        ready(c"storage_task_created");
        Some((brew, reader))
    }

    pub(super) fn start(&mut self) -> bool {
        let cold = !matches!(self.phase, Phase::Running);
        if !self.initialize(cold) {
            return false;
        }
        // Move the unclaimed resources out only while this caller owns
        // startup. Every failed launch returns its inputs for the next try.
        let mut phase = core::mem::replace(&mut self.phase, Phase::Fresh);
        loop {
            phase = match phase {
                Phase::Fresh => {
                    let Some((brew, reader)) = self.cold_start() else {
                        return false;
                    };
                    Phase::Gate(brew, reader)
                }
                Phase::Gate(brew, reader) => {
                    entering(c"telemetry_task_create_enter");
                    let before = io::sample();
                    if !io::gate() {
                        self.phase = Phase::Gate(brew, reader);
                        io::task_failure(c"telemetry startup", before);
                        return false;
                    }
                    Phase::Reader(brew, reader)
                }
                Phase::Reader(brew, reader) => {
                    let before = io::sample();
                    if let Err(reader) = reader.launch() {
                        self.phase = Phase::Reader(brew, reader);
                        io::task_failure(c"telemetry task", before);
                        return false;
                    }
                    for _ in 0..2 {
                        if io::wait() {
                            io::flush();
                        }
                    }
                    ready(c"telemetry_task_created");
                    entering(c"touch_task_create_enter");
                    let touch = io::touch();
                    io::publish_touch(touch);
                    crate::wake_adapter::ui();
                    optional(
                        c"touch_task_create_returned",
                        touch,
                        c"touch task unavailable",
                    );
                    Phase::Display(brew)
                }
                Phase::Display(brew) => {
                    entering(c"display_task_create_enter");
                    let before = io::sample();
                    if !io::display() {
                        self.phase = Phase::Display(brew);
                        io::task_failure(c"display task", before);
                        return false;
                    }
                    ready(c"display_task_created");
                    let pump = io::pump();
                    if io::publish_pump(pump) {
                        io::notify_pump();
                    }
                    brew.publish();
                    io::started();
                    Phase::Running
                }
                Phase::Running => {
                    self.phase = Phase::Running;
                    return true;
                }
            };
        }
    }
}

impl crate::boot_adapter::Binding<'_> {
    pub(super) fn bind(mut self, capacity: u32, now: u64) {
        // Only a cold start or a retry before storage publication gets
        // here. Reattaching the workspace must preserve the live selection.
        let (brew, steam, _) = self.targets();
        self.machine.target_temperature_c = brew;
        self.machine.steam_target_temperature_c = steam;
        self.machine.sample_age_ms = u32::MAX;
        self.machine.unavailable();
        self.readings.reset_input();
        self.pump.bind(self.recipes);
        self.bind_storage();
        self.status.shot_queue_depth = 0;
        self.status.shot_queue_capacity = capacity;
        self.status.shot_queue_last_drop_event = 0;
        self.status.shot_queue_last_drop_us = 0;
        self.take_wake();
        self.status.touch_input_available = 0;
        self.status.touch_events_overwritten = 0;
        self.bind_telemetry(now);
    }
}
