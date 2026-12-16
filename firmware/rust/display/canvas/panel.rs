//! Text fitting measures the active panel font. Always trim at UTF-8
//! boundaries, including when preserving a stage duration at the right.
use super::*;
use crate::{brew::profile::DRIVE, display::admit::op::TEXT_RIGHT, snapshots::Cursor};

impl Canvas<'_> {
    pub(super) fn font(&mut self, size: i32) {
        self.shape(Op::Face, (size, 0), (0, 0), 0);
    }

    pub(super) fn measure(&mut self, text: &[u8]) -> i32 {
        self.text(Op::Measure, 0, 0, text)
    }

    pub(super) fn fit(&mut self, text: &[u8], width: i32) -> Buffer {
        let mut result = Buffer::default();
        result.append(text);
        while result.len != 0 && self.measure(&result.bytes) > width {
            while let Some(c) = result.bytes.get_mut(result.len.wrapping_sub(1)) {
                let more = *c & 0xc0 == 0x80;
                *c = 0;
                result.len -= 1;
                if !more {
                    break;
                }
            }
        }
        result
    }

    fn version(&mut self, text: &UiPayload, x: i32, y: i32) {
        const DIGITS: [u32; 10] = [
            0x699996, 0x262227, 0x69124f, 0xe1611e, 0x1359f1, 0xf8e196, 0x68e996, 0xf11244,
            0x696996, 0x699716,
        ];
        let stamp = &text[1..15];
        if text[0] != b'v' || text[15] != 0 || !stamp.iter().all(u8::is_ascii_digit) {
            self.text(Op::Right, x, y, text);
            return;
        }
        let left = x - 74;
        self.line(left, y + 2, left, y + 4, MUTED);
        self.line(left + 2, y + 2, left + 2, y + 4, MUTED);
        self.shape(Op::Pixel, (left + 1, y + 5), (0, 0), MUTED);
        for (i, c) in stamp.iter().enumerate() {
            let Some(glyph) = DIGITS.get(usize::from(c - b'0')) else {
                return;
            };
            for bit in 0..24 {
                if glyph & (0x800000 >> bit) != 0 {
                    self.shape(
                        Op::Pixel,
                        (left + 5 * (i as i32 + 1) + bit % 4, y + bit / 4),
                        (0, 0),
                        MUTED,
                    );
                }
            }
        }
    }

    fn timestamp(&mut self, text: &UiPayload, x: i32, y: i32) {
        let room = i32::from(self.width) - 76;
        if self.measure(text) > room {
            self.font(9);
        }
        if self.measure(text) > room {
            let available = room - self.measure(b"...");
            let mut suffix = &text[..];
            while let Some((&c, rest)) = suffix.split_first() {
                if c == 0
                    || (text.len() - suffix.len() >= 3
                        && c & 0xc0 != 0x80
                        && self.measure(suffix) <= available)
                {
                    break;
                }
                suffix = rest;
            }
            let mut result = Buffer::default();
            result.append(b"...");
            result.append(suffix);
            self.text(Op::Text, x, y, &result.bytes);
        } else {
            self.text(Op::Text, x, y, text);
        }
        self.font(12);
    }

    fn reading(&mut self, frame: &Frame, field: usize, text: &UiPayload, x: i32, y: i32) {
        let thermal = field == f::THERMAL_READING;
        let nav = frame.value[f::NAVIGATION];
        let large = thermal && (!nav.is_finite() || nav == 0.);
        let width = i32::from(self.width);
        let room = if field == f::YIELD_G {
            width - 104
        } else if self.width <= self.height {
            width - 16
        } else if large {
            width - 116
        } else {
            width - 138
        };
        let mut value = Buffer::default();
        let mut unit = None;
        let mut suffix = &text[..];
        while let Some((&c, rest)) = suffix.split_first() {
            if c == b' ' {
                unit = Some(rest);
                break;
            }
            if c == 0 {
                break;
            }
            value.push(c);
            suffix = rest;
        }
        let mut baseline = y;
        if large && self.measure(&value.bytes) + 32 > room {
            self.font(40);
            baseline = y + 14;
        }
        if self.measure(&value.bytes) + 32 > room {
            self.font(18);
            baseline = y + if large { 32 } else { 18 };
        }
        self.text(Op::Text, x, baseline, &value.bytes);
        if let Some(unit) = unit {
            let x = x + self.measure(&value.bytes) + if large { 3 } else { 5 };
            self.color(if thermal {
                BLUE
            } else if field == f::YIELD_G || frame.weight_target() {
                WEIGHT
            } else if frame.pump_mode() == DRIVE {
                PUMP
            } else {
                BLUE
            });
            self.font(if large { 24 } else { 18 });
            if self.measure(unit) + x > room + 8 {
                self.font(12);
            }
            self.text(Op::Text, x, y + if large { 27 } else { 18 }, unit);
        }
    }

    #[inline(never)]
    pub(super) fn panel_text(&mut self, frame: &Frame, cursor: &Cursor) {
        let c = &cursor.command;
        let field = usize::from(cursor.field);
        let text = &c.payload;
        let (x, y) = (i32::from(c.args[0]), i32::from(c.args[1]));
        let op = if c.opcode == TEXT_RIGHT {
            Op::Right
        } else {
            Op::Text
        };
        let landscape = self.width > self.height;
        match field {
            f::FIRMWARE if op == Op::Right => self.version(text, x, y),
            f::FIRMWARE => {
                self.text(op, x, y, text);
            }
            f::TIMESTAMP => self.timestamp(text, x, y),
            f::SHOT_TARGET => {
                if landscape && self.measure(text) > 122 {
                    self.font(9);
                }
                self.text(op, x, y, text);
            }
            f::SHOT_WARNING => {
                if landscape && self.measure(text) > 142 {
                    self.font(9);
                }
                if text[0].is_ascii_digit() {
                    self.color(MUTED);
                }
                self.text(Op::Right, x, y, text);
            }
            f::THERMAL_READING | f::OBJECTIVE_READING | f::YIELD_G => {
                self.reading(frame, field, text, x, y)
            }
            _ => {
                if field == f::STAGE_CAPTION {
                    if frame.value[f::SHOT_LOADING] == 1. {
                        self.color(STAGES[STAGES.len() - 1][0]);
                    } else if frame.stage_entries != 0
                        && !frame.value[f::FINISHING_TIME].is_finite()
                    {
                        self.color(STAGES[usize::from(frame.stage_entries - 1) % STAGES.len()][0]);
                    }
                }
                let near_heat =
                    op == Op::Right && matches!(field, f::THERMAL_WARNING | f::RECIPE_NAME);
                let heading = field == f::STAGE_CAPTION
                    || (field == f::RECIPE_NAME
                        && (frame.value[f::NAVIGATION] == 1. || frame.value[f::REVIEW_PAGE] == 1.));
                let room = i32::from(self.width)
                    - if near_heat {
                        100
                    } else if heading {
                        94
                    } else if frame.view == 5 {
                        120
                    } else {
                        16
                    };
                if self.measure(text) > room {
                    self.font(12);
                    if self.measure(text) > room {
                        self.font(9);
                    }
                }
                if self.measure(text) > room {
                    let available = room - self.measure(b"...");
                    let mut b = self.fit(text, available);
                    if b.len + 3 < b.bytes.len() {
                        b.append(b"...");
                    }
                    self.text(op, x, y, &b.bytes);
                } else {
                    self.text(op, x, y, text);
                }
            }
        }
    }
}
