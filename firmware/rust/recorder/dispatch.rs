//! Capture order and admission are checked before either byte parser is fed.
//! A generated command has no original bytes and cannot qualify cleaning.
#![forbid(unsafe_code)]
use super::{CaptureTurn, Cleaning, Record, Recorder, Signals};
use crate::control::protocol::{BREW_PATH_PUMP, BREW_PATH_VALVE, FRAMES};

const LCC: u8 = 0;
const GICAR: u8 = 1;
const MIRRORED: u8 = 0;
const GENERATED: u8 = 1;
const CONTROL: u8 = 2;
const FRAME: u8 = 1;
const INJECTION: u8 = 2;
const TIMING_RX: u8 = 1;

impl CaptureTurn {
    pub(super) fn route(
        &mut self,
        c: &mut Cleaning,
        s: &mut Signals,
        level: &mut i32,
        rec: &mut Recorder,
        r: &Record,
    ) {
        c.capture(r.sequence);
        if c.active == 0 {
            rec.capture_output(r);
        }
        let gicar = r.direction == GICAR;
        let old = self.run_active != 0
            && !(1..0x80000000).contains(&r.sequence.wrapping_sub(self.cutoff));
        let reject = |c: &mut Cleaning| {
            if c.active != 0 && r.direction == LCC {
                c.gap();
            }
        };
        if r.record_type == INJECTION || r.origin == GENERATED {
            reject(c);
            if !gicar || old {
                return;
            }
            if self.run_active != 0
                && (r.tx_fifo_enqueued_us == 0 || r.tx_fifo_enqueued_us < self.admission_us)
            {
                self.gap = 1;
                return;
            }
            self.attach = 1;
            self.egress = 1;
            return;
        }
        let raw = matches!(r.origin, MIRRORED | CONTROL);
        if !raw && r.record_type != FRAME {
            reject(c);
            self.egress = gicar.into();
            return;
        }
        let bytes = r
            .bytes
            .get(..usize::from(r.length))
            .filter(|b| raw && !b.is_empty());
        if (!gicar && bytes.is_none()) || old {
            reject(c);
            return;
        }
        if self.run_active != 0 && r.rx_read_us == 0 {
            self.stop_gap = 1;
            self.gap = gicar.into();
            if !gicar && c.active != 0 {
                c.gap();
            }
            return;
        }
        if self.run_active != 0 && r.rx_read_us < self.admission_us {
            reject(c);
            return;
        }
        self.at_us = if r.rx_read_us == 0 {
            self.now_us
        } else {
            r.rx_read_us
        };
        self.attach = 1;
        if gicar {
            self.gicar = bytes.is_some().into();
            self.egress = 1;
            return;
        }
        let Some(bytes) = bytes else {
            return;
        };
        self.lcc = 1;
        self.use_output = (u16::from(r.output_length) == r.length).into();
        if c.active != 0 {
            if r.flags != 0
                || r.sequence == 0
                || r.rx_read_us == 0
                || r.timing_flags & TIMING_RX == 0
            {
                c.gap();
            } else {
                self.finished = c
                    .original(s, level, bytes, r.rx_read_us, self.now_us)
                    .into();
            }
        }
        // Publish these after parsing the forwarded command. Its gap handling
        // may invalidate the previous baseline.
        if r.record_type == FRAME && FRAMES[0].0.accepts(bytes) {
            let bit = |(i, mask): (usize, u8)| bytes.get(i).is_some_and(|b| *b & mask != 0);
            self.original = 1;
            self.pump = bit(BREW_PATH_PUMP).into();
            self.valve = bit(BREW_PATH_VALVE).into();
        }
    }
}
