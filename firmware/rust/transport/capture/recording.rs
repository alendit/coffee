//! Classify the actual outgoing bytes for the shot recorder. A complete
//! command inherits the enqueue time of its final byte, even across chunks.
use super::Record;
use crate::control::{COMMAND_BYTES, COMMAND_HEADER, heater_request};

const LOST: u8 = 2;
const TX_ENQUEUED: u8 = 0x10;

pub struct Parser {
    frame: [u8; COMMAND_BYTES],
    used: u8,
}

const _: () = assert!(size_of::<Parser>() == COMMAND_BYTES + 1 && align_of::<Parser>() == 1);

impl Parser {
    fn push(&mut self, byte: u8) -> Option<u8> {
        if self.used == 0 && byte != COMMAND_HEADER {
            return None;
        }
        *self.frame.get_mut(self.used as usize)? = byte;
        self.used += 1;
        if self.used as usize != COMMAND_BYTES {
            return None;
        }
        self.used = 0;
        if let Some(on) = heater_request(&self.frame) {
            return Some(u8::from(on));
        }
        // A bad checksum can conceal the beginning of the next frame.
        // Retain from the first subsequent header, excluding the rejected one.
        for value in self.frame.into_iter().skip(1) {
            if self.used != 0 || value == COMMAND_HEADER {
                *self.frame.get_mut(self.used as usize)? = value;
                self.used += 1;
            }
        }
        Some(LOST)
    }
}

impl Parser {
    pub(crate) fn reset(&mut self) {
        self.used = 0;
    }
    pub(crate) fn observe(&mut self, record: &Record, observations: &mut [u8; 64]) -> usize {
        if record.direction != 0 {
            return 0;
        }
        let (data, length) = match record.origin {
            0 | 1 => (&record.bytes, record.length),
            2 => (&record.output_bytes, u16::from(record.output_length)),
            _ => return 0,
        };
        let bytes = data.get(..length as usize).filter(|bytes| {
            !bytes.is_empty()
                && record.flags == 0
                && record.tx_fifo_enqueued_us != 0
                && record.timing_flags & TX_ENQUEUED != 0
                && record.tx_fifo_enqueued == length
        });
        let Some(bytes) = bytes else {
            self.used = 0;
            observations[0] = LOST;
            return 1;
        };
        let mut count = 0;
        let events = bytes.iter().filter_map(|&byte| self.push(byte));
        for (slot, event) in observations.iter_mut().zip(events) {
            *slot = event;
            count += 1;
        }
        count
    }
}
