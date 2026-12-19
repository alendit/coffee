//! A receipt owns one immutable PSRAM block until replacement or eviction.
//! Directory methods run under the data-plane lock. Payloads leave
//! the lock by value for release. Delivery copies the JSON unlocked.
#![forbid(unsafe_code)]
use super::job_adapter::Block;
use crate::snapshots::{Job, JobDelivery, SHOT_JOB_RESULT_MAX as MAX_RESULT};

mod targets;
#[cfg(any(target_arch = "xtensa", feature = "machine-host"))]
pub(crate) use targets::restore as restore_target;
const SLOTS: usize = 8;
const COMPLETE: u8 = 2;
#[cfg(any(feature = "jobs-host", target_arch = "xtensa"))]
const FAILED: u8 = 3;
const RECIPE: u8 = 5;
const SHOT: u8 = 6;

pub(super) struct Jobs {
    pub(super) targets: targets::Targets,
    slots: [Slot; SLOTS],
    next: u32,
    head: u8,
}
// The ring lives in internal RAM. Only completed payloads live in PSRAM.
const _: () = assert!(size_of::<Jobs>() <= 2048 && MAX_RESULT <= u16::MAX as usize);

struct Slot {
    id: u32,
    kind: u8,
    state: u8,
    target: i16,
    file: [u8; 48],
    error: [u8; 96],
    result: JobDelivery,
    payload: Option<Block>,
}

#[cfg(any(feature = "jobs-host", target_arch = "xtensa", feature = "queue-host"))]
fn copy(dest: &mut [u8], src: &[u8]) {
    let max = dest.len().saturating_sub(1);
    let len = src.len().min(max);
    for (out, &b) in dest.iter_mut().zip(src).take(len) {
        *out = b;
    }
    if let Some(end) = dest.get_mut(len) {
        *end = 0;
    }
}

impl Jobs {
    pub(super) const EMPTY: Self = Self {
        targets: targets::Targets::DEFAULT,
        next: 0,
        head: 0,
        slots: [const {
            Slot {
                id: 0,
                kind: 0,
                state: 0,
                target: 0,
                file: [0; 48],
                error: [0; 96],
                result: JobDelivery::EMPTY,
                payload: None,
            }
        }; SLOTS],
    };

    #[cfg(not(target_arch = "xtensa"))]
    pub(super) fn set_counter(&mut self, next: u32) {
        self.next = next;
    }
    fn begin(&mut self, kind: u8, state: u8, target: i16) -> (u32, Option<Block>) {
        let slot = &mut self.slots[usize::from(self.head) % SLOTS];
        let id = self.next.max(1);
        self.next = id.wrapping_add(1);
        self.head = self.head.wrapping_add(1) % SLOTS as u8;
        let old = slot.payload.take();
        slot.id = id;
        slot.kind = kind;
        slot.state = state;
        slot.target = target;
        slot.file.fill(0);
        slot.error.fill(0);
        slot.result = JobDelivery::EMPTY;
        (id, old)
    }

    #[cfg(any(feature = "jobs-host", target_arch = "xtensa", feature = "queue-host"))]
    pub(super) fn pending(&mut self, kind: u8, state: u8) -> (u32, Option<Block>) {
        self.begin(kind, state, 0)
    }
    pub(super) fn set_target(&mut self, temperature: f32, started: bool) -> (u32, Option<Block>) {
        if !started {
            return (0, None);
        }
        let Some(tenths) = self.targets.set(temperature, false) else {
            return (0, None);
        };
        self.begin(1, COMPLETE, tenths)
    }

    #[cfg(any(feature = "jobs-host", target_arch = "xtensa", feature = "queue-host"))]
    fn find(&mut self, id: u32) -> Option<&mut Slot> {
        self.slots.iter_mut().find(|job| id != 0 && job.id == id)
    }
    #[cfg(any(feature = "jobs-host", target_arch = "xtensa", feature = "queue-host"))]
    pub(super) fn status(&mut self, id: u32, state: u8, error: Option<&[u8]>) {
        if let Some(job) = self.find(id) {
            job.state = state;
            if let Some(error) = error {
                copy(&mut job.error, error);
            }
        }
    }
    #[cfg(any(feature = "logs-host", target_arch = "xtensa"))]
    pub(super) fn file(&mut self, id: u32, name: &[u8]) {
        if let Some(job) = self.find(id) {
            copy(&mut job.file, name);
        }
    }

    #[cfg(any(feature = "jobs-host", target_arch = "xtensa"))]
    pub(super) fn complete(
        &mut self,
        id: u32,
        delivery: &JobDelivery,
        block: Option<Block>,
    ) -> Result<Option<Block>, Option<Block>> {
        let Some(job) = self.find(id) else {
            return Err(block);
        };
        if delivery.length as usize > MAX_RESULT || (delivery.length != 0 && block.is_none()) {
            return Err(block);
        }
        let retired = core::mem::replace(&mut job.payload, block);
        job.result = *delivery;
        job.state = COMPLETE;
        job.error[0] = 0;
        Ok(retired)
    }

    #[cfg(any(feature = "logs-host", target_arch = "xtensa"))]
    pub(super) fn failed_query(&mut self, id: u32, message: &[u8]) {
        self.status(id, FAILED, Some(message));
    }

    #[cfg(any(feature = "jobs-host", target_arch = "xtensa"))]
    pub(super) fn failed_copy(&mut self, id: u32, too_large: bool) {
        self.status(
            id,
            FAILED,
            Some(if too_large {
                b"shot query result exceeds its bound"
            } else {
                b"shot query result PSRAM unavailable"
            }),
        );
    }

    #[cfg(any(feature = "jobs-host", target_arch = "xtensa"))]
    pub(super) fn accepts(size: usize, limit: usize) -> bool {
        size != 0 && size <= limit && size <= MAX_RESULT
    }

    pub(super) fn read<'a>(&self, id: u32, out: impl FnOnce() -> &'a mut Job) -> bool {
        let Some(slot) = self.slots.iter().find(|j| id != 0 && j.id == id) else {
            return false;
        };
        let out = out();
        let r = &slot.result;
        out.id = id;
        out.kind = slot.kind;
        out.state = slot.state;
        out.eof = r.eof;
        out.length = r.length as u16;
        out.next_offset = r.next_offset;
        out.storage_queue_us = r.storage_queue_us;
        out.sqlite_us = r.sqlite_us;
        out.c_json_us = r.c_json_us;
        out.payload_copy_us = r.payload_copy_us;
        out.target_tenths = slot.target;
        out.file_name = slot.file;
        out.error = slot.error;
        if let Some(payload) = &slot.payload {
            payload.copy_if_fits(&mut out.bytes);
        }
        true
    }

    pub(super) fn page(&self, id: u32, offset: u32, capacity: usize) -> Option<(&[u8], u16)> {
        let slot = self.slots.iter().find(|j| id != 0 && j.id == id)?;
        if !matches!(slot.kind, RECIPE | SHOT) || slot.state != COMPLETE {
            return None;
        }
        let bytes = slot.payload.as_ref()?.bytes();
        let rest = bytes.get(offset as usize..)?;
        let count = rest.len().min(capacity);
        Some((rest.get(..count)?, bytes.len() as u16))
    }
}

// No directory access while copying JSON. The job may have been
// evicted when the lock is reacquired, in which case we still own
// the new block. On success we own the old block instead.
#[cfg(any(feature = "jobs-host", target_arch = "xtensa"))]
pub(super) fn deliver(id: u32, json: Option<&[u8]>, mut reply: JobDelivery) {
    use crate::job_adapter::payload as io;
    let Some(bytes) = json else {
        io::fail(id, true);
        return;
    };
    let start = io::now();
    let Some(block) = io::copy(bytes) else {
        io::fail(id, false);
        return;
    };
    reply.payload_copy_us = io::now().wrapping_sub(start) as u32;
    io::release(io::publish(id, &reply, block));
}
