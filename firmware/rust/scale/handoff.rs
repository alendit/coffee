//! A full ring keeps older notifications and reports the loss span once.
#![forbid(unsafe_code)]
use super::{CAPACITY, RawFrame};

pub(super) struct Handoff {
    frames: [RawFrame; CAPACITY],
    head: u32,
    tail: u32,
    lost_frames: u32,
    unreported_lost_first_us: u64,
    unreported_lost_last_us: u64,
}

impl Handoff {
    pub(super) const NEW: Self = Self {
        frames: [RawFrame::EMPTY; CAPACITY],
        head: 0,
        tail: 0,
        lost_frames: 0,
        unreported_lost_first_us: 0,
        unreported_lost_last_us: 0,
    };

    pub(super) fn push(
        &mut self,
        bytes: Option<&[u8]>,
        len: usize,
        received_us: u64,
        generation: u32,
        address_type: u8,
        address: Option<&[u8; 6]>,
    ) -> bool {
        if self.head.wrapping_sub(self.tail) >= CAPACITY as u32 {
            self.lost_frames = self.lost_frames.wrapping_add(1);
            if self.unreported_lost_first_us == 0 {
                self.unreported_lost_first_us = received_us;
            }
            self.unreported_lost_last_us = received_us;
            return false;
        }
        let frame = &mut self.frames[self.head as usize % CAPACITY];
        *frame = RawFrame {
            length: len.min(255) as u8,
            address_type,
            address: address.copied().unwrap_or_default(),
            received_us,
            generation,
            ..RawFrame::default()
        };

        if let Some(bytes) = bytes {
            for (dst, src) in frame.bytes.iter_mut().zip(bytes) {
                *dst = *src;
            }
        }
        self.head = self.head.wrapping_add(1);
        true
    }

    pub(super) fn take(
        &mut self,
        frames: &mut [core::mem::MaybeUninit<RawFrame>],
    ) -> (usize, u32, u64, u64) {
        let count = (self.head.wrapping_sub(self.tail) as usize)
            .min(frames.len())
            .min(CAPACITY);
        for dst in frames.iter_mut().take(count) {
            dst.write(self.frames[self.tail as usize % CAPACITY]);
            self.tail = self.tail.wrapping_add(1);
        }
        (
            count,
            self.lost_frames,
            core::mem::take(&mut self.unreported_lost_first_us),
            core::mem::take(&mut self.unreported_lost_last_us),
        )
    }
}

#[cfg(test)]
pub(super) fn wrapping_ring() -> Handoff {
    Handoff {
        head: u32::MAX - 2,
        tail: u32::MAX - 2,
        ..Handoff::NEW
    }
}
