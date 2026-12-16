//! Heater windows, steam edges and the two aligned graph histories.
//! The queue consumer is the only writer. The publisher borrows a fixed
//! projection without receiving any pointer into the sample ring.
use crate::snapshots::{MeterTurn, MeterView};
include!(concat!(env!("OUT_DIR"), "/meter_commands.rs"));
include!(concat!(env!("OUT_DIR"), "/steam_sources.rs"));

const CAPACITY: usize = 1024;
const MASK: usize = CAPACITY - 1;

#[repr(C)]
pub struct History {
    times: [u64; CAPACITY],
    steam_since: u64,
    values: [u8; CAPACITY],
    head: u16,
    count: u16,
    on: u16,
}

const _: () = assert!(size_of::<History>() == STORAGE_BYTES && align_of::<History>() <= 8);

impl History {
    fn slot(&self, index: u16) -> usize {
        (usize::from(self.head) + usize::from(index)) & MASK
    }

    fn remove(&mut self) {
        self.on -= u16::from(self.values[self.slot(0)]);
        self.head = self.slot(1) as u16;
        self.count -= 1;
    }

    fn push(&mut self, time: u64, active: bool) {
        if usize::from(self.count) == CAPACITY {
            self.remove();
        }
        let index = self.slot(self.count);
        self.times[index] = time;
        self.values[index] = u8::from(active);
        self.on += u16::from(active);
        self.count += 1;
    }

    fn settle(&mut self, view: &mut MeterView, now: u64) {
        // Keep the five-second panel window separate from the most recent
        // second used for the shot's measured heater output.
        while self.count > 0 && now.wrapping_sub(self.times[self.slot(0)]) > 5_000_000 {
            self.remove();
        }
        let mut selected = 0u32;
        let mut on = 0u32;
        let mut latest = 0u64;
        for i in 0..self.count {
            let at = self.slot(i);
            let time = self.times[at];
            if now.wrapping_sub(time) <= 1_000_000 {
                latest = latest.max(time);
                selected += 1;
                on += u32::from(self.values[at]);
            }
        }
        view.heater_actual_rx_us = latest;
        view.heater_actual_permille = if latest == 0 || selected == 0 {
            0
        } else {
            (on * 1000 / selected) as u16
        };
        view.heater_count = self.count;
        view.heater_percent = if self.count == 0 {
            -1
        } else {
            (u32::from(self.on) * 100 / u32::from(self.count)) as i16
        };
    }

    fn pump(&mut self, v: &mut MeterView, t: &MeterTurn) -> bool {
        if t.at < v.steam_rearm_after_us {
            return false;
        }
        if t.suppressed != 0 || t.active == 0 || v.steam_mode == 0 || v.steam_mode_known == 0 {
            // Held-water pump traffic disarms the edge until a genuine
            // pump-off observation after release.
            v.lcc_pump_edge_armed = u8::from(t.suppressed == 0 && t.active == 0);
            v.steam_pump_pending = 0;
        } else if v.steam_pump_pending == 0 {
            if v.lcc_pump_edge_armed != 0 {
                v.lcc_pump_edge_armed = 0;
                self.steam_since = t.at;
                v.steam_pump_pending = 1;
            }
        } else if t.at.saturating_sub(self.steam_since) > 2_000_000 {
            v.mode(true, false, LCC_CONTROL_B_0X10_PUMP_EXIT, t.at);
            return true;
        }
        false
    }

    fn sample(&self, view: &mut MeterView, t: &MeterTurn) {
        if view.graph_at_us != 0 && t.at.wrapping_sub(view.graph_at_us) < 1_000_000 {
            return;
        }
        let age = u64::from(t.fresh_ms) * 1000;
        let value = if t.sensor_at != 0
            && t.at.wrapping_sub(t.sensor_at) <= age
            && t.temperature.is_finite()
        {
            unsafe extern "C" {
                fn lrint(x: f64) -> core::ffi::c_long;
            }
            // Match lrintf after the original single-precision product.
            unsafe { lrint(f64::from(t.temperature * 10.0)) as i16 }
        } else {
            i16::MIN
        };
        let heater =
            if self.count > 0 && t.at.wrapping_sub(self.times[self.slot(self.count - 1)]) <= age {
                view.heater_percent
            } else {
                i16::MIN
            };
        view.point(value, heater, t.at);
    }
}

fn append<T: Copy, const N: usize>(items: &mut [T; N], count: usize, item: T) {
    if let Some(slot) = items.get_mut(count) {
        *slot = item;
    } else {
        for i in 1..N {
            items[i - 1] = items[i];
        }
        if let Some(last) = items.last_mut() {
            *last = item;
        }
    }
}

impl MeterView {
    fn bump(&mut self) {
        self.graph_epoch = self.graph_epoch.wrapping_add(1).max(1);
    }

    fn reset_graph(&mut self) {
        self.graph.fill(i16::MIN);
        self.heater_graph.fill(i16::MIN);
        self.graph_timestamps_us.fill(0);
        self.graph_count = 0;
        self.graph_at_us = 0;
        self.bump();
    }

    fn point(&mut self, value: i16, heater: i16, time: u64) {
        let n = usize::from(self.graph_count);
        append(&mut self.graph, n, value);
        append(&mut self.heater_graph, n, heater);
        append(&mut self.graph_timestamps_us, n, time);
        if n < self.graph.len() {
            self.graph_count += 1;
        }
        self.graph_sequence = self.graph_sequence.wrapping_add(1);
        if self.graph_sequence == 0 {
            self.bump();
            self.graph_sequence = 1;
        }
        self.graph_at_us = time;
    }

    fn mode(&mut self, known: bool, steam: bool, source: u8, at: u64) {
        let was = self.steam_mode_known != 0 && self.steam_mode != 0;
        let next = known && steam;
        let source = if known { source } else { UNKNOWN };
        if was != next
            || self.steam_mode_known != u8::from(known)
            || self.steam_mode_source != source
        {
            self.reset_graph();
            self.steam_pump_pending = 0;
        }
        if !next {
            self.steam_mode_on_us = 0;
        } else if !was {
            self.steam_mode_on_us = at;
        }
        self.steam_mode_known = u8::from(known);
        self.steam_mode = u8::from(next);
        self.steam_mode_source = source;
    }

    fn button(&mut self, t: &MeterTurn) -> bool {
        if t.at < self.steam_rearm_after_us {
            return false;
        }
        let toggle = self.steam_button_armed != 0 && t.active != 0;
        self.steam_button_armed = u8::from(t.active == 0);
        if toggle {
            self.mode(true, self.steam_mode == 0, GICAR_0X10_TOGGLE, t.at);
        }
        toggle
    }
}

// History starts in all-zero owner storage. No operation retains either
// the borrowed event or the readout outside the turn.
#[unsafe(no_mangle)]
pub extern "C" fn coffee_telemetry_observe(
    h: &mut History,
    v: &mut MeterView,
    t: &MeterTurn,
) -> bool {
    match t.op {
        INIT => {
            v.graph.fill(i16::MIN);
            v.graph_epoch = 1;
            v.heater_percent = -1;
            v.steam_mode_known = 1;
            v.steam_mode_source = ASSUMED_BREW;
        }
        HEATER => h.push(t.at, t.active != 0),
        SETTLE => h.settle(v, t.at),
        CLEAR => {
            h.head = 0;
            h.count = 0;
            h.on = 0;
            h.settle(v, t.at);
        }
        SAMPLE => h.sample(v, t),
        GAP => {
            v.mode(true, false, ASSUMED_BREW, t.at);
            v.reset_graph();
            v.steam_button_armed = 0;
            v.lcc_pump_edge_armed = 0;
            v.steam_pump_pending = 0;
            v.steam_rearm_after_us = t.at;
        }
        BUTTON => return v.button(t),
        PUMP => return h.pump(v, t),
        #[cfg(not(target_arch = "xtensa"))]
        GRAPH_RESET => v.reset_graph(),
        #[cfg(not(target_arch = "xtensa"))]
        POINT => v.point(t.value, t.heater, t.at),
        _ => {}
    }
    false
}
