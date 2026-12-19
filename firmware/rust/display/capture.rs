//! Single retained RGB frame. A copy takes the buffer out of the slot while
//! the panel is reading pixels. Only status is available until completion.
#![forbid(unsafe_code)]
use super::rotation::{Geometry, PIXEL_BYTES};

pub(super) type Pixels = &'static mut [u8; PIXEL_BYTES];
pub(super) type Id = [u8; 33];
pub(super) const READ_MAX: usize = 4096;

#[repr(i32)]
#[derive(Clone, Copy, PartialEq, Eq)]
pub(super) enum Result {
    Ok,
    InvalidId,
    InvalidRuntime,
    Busy,
    NotFound,
    IdMismatch,
    NotReady,
    InvalidRange,
}

#[derive(Clone, Copy, PartialEq, Eq)]
#[repr(u8)]
enum Phase {
    Empty,
    Pending,
    Copying,
    Ready,
    Failed,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub(super) struct Status {
    id: Id,
    error: [u8; 32],
    width: u32,
    height: u32,
    stride: u32,
    bytes: u32,
    presented: u32,
    presented_us: u64,
    captured_us: u64,
    generation: u32,
    rotation: u8,
    phase: Phase,
    awake: u8,
}
const _: () = assert!(size_of::<Status>() == 112);

impl Status {
    const EMPTY: Self = Self {
        id: [0; 33],
        error: [0; 32],
        width: 0,
        height: 0,
        stride: 0,
        bytes: 0,
        presented: 0,
        presented_us: 0,
        captured_us: 0,
        generation: 0,
        rotation: 0,
        phase: Phase::Empty,
        awake: 0,
    };
    fn fail(&mut self, message: &[u8]) {
        self.phase = Phase::Failed;
        for (byte, ch) in self.error.iter_mut().zip(message) {
            *byte = *ch;
        }
    }
}

pub(super) fn valid(id: &Id) -> bool {
    id[32] == 0
        && id[..32]
            .iter()
            .all(|c| matches!(c, b'0'..=b'9' | b'a'..=b'f'))
}

#[derive(Clone, Copy)]
struct Presentation {
    serial: u32,
    time: u64,
}

pub(super) struct Capture {
    status: Status,
    pixels: Option<Pixels>,
    available: bool,
    presented: Option<Presentation>,
}

pub(super) struct Copying {
    pub(super) pixels: Option<Pixels>,
    presented: Presentation,
    requested: Geometry,
}

impl Capture {
    pub(super) const NEW: Self = Self {
        status: Status::EMPTY,
        pixels: None,
        available: false,
        presented: None,
    };
    pub(super) fn open(&mut self, ready: bool) {
        self.available = ready;
        self.presented = None;
    }
    pub(super) fn present(&mut self, time: u64) {
        let serial = self.presented.map_or(1, |p| p.serial.wrapping_add(1));
        self.presented = Some(Presentation { serial, time });
    }
    pub(super) fn rotate(&mut self, generation: u32) {
        self.presented = None;
        if self.status.phase == Phase::Pending && self.status.generation != generation {
            self.status.fail(b"display_rotation_changed");
        }
    }
    pub(super) fn request(&mut self, id: &Id, g: Geometry) -> Result {
        if self.status.phase != Phase::Empty {
            return if self.status.id == *id {
                Result::Ok
            } else {
                Result::Busy
            };
        }
        let status = &mut self.status;
        status.id = *id;
        if !g.valid() {
            status.fail(b"unsupported_dimensions");
            return Result::Ok;
        }
        status.rotation = g.rotation;
        status.generation = g.generation;
        status.width = u32::from(g.width);
        status.height = u32::from(g.height);
        status.stride = status.width * 3;
        status.bytes = status.stride * status.height;
        if !self.available {
            status.fail(b"display_unavailable");
        } else if self.presented.is_none() {
            status.fail(b"frame_unavailable");
        } else {
            status.phase = Phase::Pending;
        }
        Result::Ok
    }
    pub(super) fn inspect(&self, id: &Id) -> Result {
        if self.status.phase == Phase::Empty {
            Result::NotFound
        } else if self.status.id != *id {
            Result::IdMismatch
        } else {
            Result::Ok
        }
    }
    pub(super) fn status(&self) -> Status {
        self.status
    }
    pub(super) fn release(&mut self, id: &Id) -> Result {
        let result = self.inspect(id);
        if result != Result::Ok {
            return result;
        }
        if self.status.phase == Phase::Copying {
            return Result::Busy;
        }
        self.status = Status::EMPTY;
        Result::Ok
    }
    pub(super) fn read(
        &self,
        id: &Id,
        offset: usize,
        len: usize,
    ) -> core::result::Result<&[u8], Result> {
        let outcome = self.inspect(id);
        if outcome != Result::Ok {
            return Err(outcome);
        }
        if self.status.phase != Phase::Ready {
            return Err(Result::NotReady);
        }
        if !(1..=READ_MAX).contains(&len) {
            return Err(Result::InvalidRange);
        }
        self.pixels
            .as_deref()
            .and_then(|pixels| pixels.get(offset..))
            .and_then(|tail| tail.get(..len))
            .ok_or(Result::InvalidRange)
    }
    pub(super) fn begin(&mut self) -> Option<Copying> {
        if self.status.phase != Phase::Pending {
            return None;
        }
        let Some(presented) = self.presented else {
            self.status.fail(b"frame_unavailable");
            return None;
        };
        self.status.phase = Phase::Copying;
        Some(Copying {
            pixels: self.pixels.take(),
            presented,
            requested: Geometry::new(self.status.rotation, self.status.generation),
        })
    }
    pub(super) fn finish(
        &mut self,
        job: Copying,
        current: Geometry,
        copied: bool,
        time: u64,
        awake: bool,
    ) {
        self.pixels = job.pixels;
        let s = &mut self.status;
        if self.pixels.is_none() {
            s.fail(b"allocation_failed");
        } else if current.rotation != s.rotation || current.generation != s.generation {
            s.fail(b"display_rotation_changed");
        } else if !copied {
            s.fail(b"unsupported_dimensions");
        } else {
            s.presented = job.presented.serial;
            s.presented_us = job.presented.time;
            s.captured_us = time;
            s.awake = u8::from(awake);
            s.phase = Phase::Ready;
        }
    }
}
impl Copying {
    pub(super) fn target(&mut self, current: Geometry) -> Option<&mut [u8; PIXEL_BYTES]> {
        if self.requested != current {
            return None;
        }
        self.pixels.as_deref_mut()
    }
}
