//! Walk a detached machine-event batch. The caller owns the cursor and the
//! original/output baselines. Nothing can call the VM while Rust holds a loan.
#![forbid(unsafe_code)]
use super::{Batch, Event};
use crate::control::protocol::{FRAMES, SIGNALS};

const FRAME: u8 = 1;
const SIGNAL: u8 = 2;
const CHANGE: u8 = 4;
const RISING: u8 = 8;
const FALLING: u8 = 16;
const BOTH: u8 = 2;
const N: usize = SIGNALS.len();
const _: () = assert!(N < 32);

#[repr(C)]
pub struct Filter {
    directions: u8,
    signals: u32,
    kinds: u8,
    view: u8,
}

#[derive(Default)]
#[repr(C)]
pub struct Baseline {
    valid: [u32; 2],
    armed: [u32; 2],
    open: [u32; 2],
    values: [[i32; N]; 2],
}

#[derive(Default)]
#[repr(C)]
pub struct Item {
    kind: u8,
    view: u8,
    id: u8,
    boolean: bool,
    value: i32,
    previous: i32,
    adc: i32,
    has_adc: bool,
}

#[repr(C)]
pub struct Cursor {
    sequence: u32,
    // Source zero is the synthetic loss before the first record.
    source: u8,
    view: u8,
    ordinal: u8,
    pending: u8,
    previous: i32,
    decoded: bool,
}

fn sensor_adc(bytes: &[u8]) -> i32 {
    let Some(&[high, low, carry]) = bytes.get(8..11) else {
        return -1;
    };
    if high > 127 || low > 127 || !matches!(carry, 0 | 127) {
        return -1;
    }
    let raw = (i32::from(high) << 8) + i32::from(low) + if carry == 127 { 128 } else { 0 };
    if (2..1019).contains(&raw) { raw } else { -1 }
}

impl Event {
    fn frames(&self) -> Result<[&[u8]; 2], ()> {
        Ok([
            self.original.get(..self.length as usize).ok_or(())?,
            self.output.get(..self.output_length as usize).ok_or(())?,
        ])
    }

    fn decodes(&self, bytes: &[u8]) -> bool {
        FRAMES
            .get(self.direction as usize)
            .is_some_and(|(frame, _)| frame.accepts(bytes))
            && SIGNALS
                .iter()
                .all(|s| s.direction != self.direction || s.decode(bytes).is_some())
    }
}

impl Baseline {
    fn observe(&mut self, view: usize, id: usize, value: i32, boolean: bool) -> (i32, u8) {
        let bit = 1 << id;
        let previous = self.values[view][id];
        let known = self.valid[view] & bit != 0;
        let mut kinds = SIGNAL;
        if known && value != previous {
            kinds |= CHANGE;
        }
        if !boolean {
            self.armed[view] &= !bit;
            self.open[view] &= !bit;
        } else if value == 0 {
            if self.open[view] & bit != 0 {
                kinds |= FALLING;
            }
            self.armed[view] |= bit;
            self.open[view] &= !bit;
        } else if known && previous == 0 && self.armed[view] & bit != 0 {
            kinds |= RISING;
            self.armed[view] &= !bit;
            self.open[view] |= bit;
        }
        self.valid[view] |= bit;
        self.values[view][id] = value;
        (previous, kinds)
    }
}

impl Cursor {
    fn advance(&mut self, filter: &Filter) {
        self.source += 1;
        self.view = u8::from(filter.view == 1);
        self.ordinal = 0;
        self.decoded = false;
    }

    pub(super) fn next(
        &mut self,
        batch: &Batch,
        filter: &Filter,
        baseline: &mut Baseline,
    ) -> Result<Option<Item>, ()> {
        if filter.view > BOTH
            || filter.kinds > 31
            || filter.signals >> N != 0
            || self.view > 1
            || self.ordinal as usize > N + 1
        {
            return Err(());
        }
        let rows = batch.records.get(..batch.count as usize).ok_or(())?;
        if self.source == 0 {
            self.advance(filter);
            if batch.lost != 0 {
                *baseline = Baseline::default();
                return Ok(Some(Item {
                    kind: 1,
                    ..Item::default()
                }));
            }
            if rows.is_empty() {
                self.sequence = self.sequence.max(batch.newest_sequence);
            }
        }
        while let Some(event) = rows.get(usize::from(self.source - 1)) {
            self.sequence = self.sequence.max(event.sequence);
            if event.kind != 0 {
                if event.kind == 1 {
                    *baseline = Baseline::default();
                }
                // The binding reads the source index before the next advance.
                if self.ordinal == 0 {
                    self.ordinal = 1;
                    return Ok(Some(Item::default()));
                }
                self.advance(filter);
                continue;
            }
            let frames = event.frames()?;
            if filter.directions != 255
                && (event.direction >= 2 || filter.directions & (1 << event.direction) == 0)
            {
                self.advance(filter);
                continue;
            }
            let view = usize::from(self.view == 1);
            let bytes = frames[view];
            if self.ordinal == 0 {
                self.ordinal = 1;
                self.decoded =
                    filter.signals != 0 && filter.kinds & !FRAME != 0 && event.decodes(bytes);
                if filter.kinds & FRAME != 0 {
                    let has_adc = self.decoded && event.direction == 1;
                    return Ok(Some(Item {
                        kind: 2,
                        view: self.view,
                        has_adc,
                        adc: if has_adc { sensor_adc(bytes) } else { -1 },
                        ..Item::default()
                    }));
                }
            }
            while self.decoded && self.ordinal as usize <= N {
                let index = self.ordinal.checked_sub(1).ok_or(())?;
                let signal = SIGNALS.get(usize::from(index)).ok_or(())?;
                let id = signal.id;
                if id >= N {
                    return Err(());
                }
                if signal.direction != event.direction || filter.signals & (1 << id) == 0 {
                    self.ordinal += 1;
                    continue;
                }
                let value = signal.decode(bytes).ok_or(())?;
                if self.pending == 0 {
                    let (previous, kinds) = baseline.observe(view, id, value, signal.boolean);
                    self.previous = previous;
                    self.pending = kinds & filter.kinds;
                }
                if self.pending == 0 {
                    self.ordinal += 1;
                    continue;
                }
                // Signal, change, then edge. Advance the baseline only once.
                let kind = self.pending.trailing_zeros() as u8 + 2;
                self.pending &= self.pending - 1;
                if self.pending == 0 {
                    self.ordinal += 1;
                }
                return Ok(Some(Item {
                    kind,
                    view: self.view,
                    id: id as u8,
                    value,
                    previous: self.previous,
                    boolean: signal.boolean,
                    ..Item::default()
                }));
            }
            if filter.view == BOTH && self.view == 0 {
                self.view = 1;
                self.ordinal = 0;
            } else {
                self.advance(filter);
            }
        }
        Ok(None)
    }
}

// Brew observes only the original Gicar buttons. A held key immediately
// after attach or loss cannot generate a rising edge until it goes low.
#[cfg(any(
    target_arch = "xtensa",
    feature = "brew-host",
    feature = "machine-host"
))]
mod buttons {
    use super::*;
    use crate::control::protocol::{BREW_BUTTON, HOT_WATER_BUTTON, STEAM_BUTTON};

    pub(crate) struct Buttons {
        armed: bool,
    }
    pub(crate) struct Observation {
        pub rise: u64,
        pub next: u32,
        pub newest: u32,
        pub lost: bool,
        pub valid: bool,
        pub gap: bool,
        pub button: u8,
    }
    impl Buttons {
        pub(crate) const EMPTY: Self = Self { armed: false };
        pub(crate) fn reset(&mut self) {
            self.armed = false;
        }

        pub(crate) fn read(&mut self, batch: &Batch, cursor: u32) -> Observation {
            let mut out = Observation {
                next: cursor,
                newest: batch.newest_sequence,
                rise: 0,
                button: 0,
                lost: batch.lost != 0,
                valid: false,
                gap: false,
            };
            let Some(rows) = batch.records.get(..batch.count as usize) else {
                return out;
            };
            if out.lost {
                return out;
            }
            if rows.is_empty() {
                out.next = cursor.max(batch.newest_sequence);
            }
            for event in rows {
                out.next = out.next.max(event.sequence);
                if event.kind == 1 {
                    self.reset();
                    out.gap = true;
                }
                if event.kind != 0 {
                    continue;
                }
                let Ok([bytes, _]) = event.frames() else {
                    return out;
                };
                if event.direction != 1 || !event.decodes(bytes) {
                    continue;
                }
                let down =
                    |(offset, mask): (usize, u8)| bytes.get(offset).is_some_and(|b| b & mask != 0);
                if self.armed && down(BREW_BUTTON) {
                    out.rise = if event.rx_us != 0 {
                        event.rx_us
                    } else {
                        event.frame_ready_us
                    };
                }
                self.armed = !down(BREW_BUTTON);
                if out.button == 0 {
                    // Simultaneous keys follow the workspace's alphabetical order.
                    if down(HOT_WATER_BUTTON) {
                        out.button = 2;
                    } else if down(STEAM_BUTTON) {
                        out.button = 1;
                    }
                }
            }
            out.valid = true;
            out
        }
    }
}
#[cfg(any(
    target_arch = "xtensa",
    feature = "brew-host",
    feature = "machine-host"
))]
pub(crate) use buttons::Buttons;
