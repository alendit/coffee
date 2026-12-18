//! One SD transaction and one network prefix can be in flight. Under the
//! data-plane lock we reserve an operation, release the lock for queue I/O
//! and roll it back if the queue refused it. A fast worker can finish before
//! the sender resumes, so successful delivery must never overwrite its state.
#![forbid(unsafe_code)]
use super::record::{Id, MAX_IMAGE, Record, valid_id};
use super::{MAIN_CONFIRMED, ROLLBACK_CONFIRMED};
use crate::snapshots::{UpdateRequest, UploadStatus};

include!(concat!(env!("OUT_DIR"), "/update_codes.rs"));

#[derive(PartialEq, Eq)]
enum Batch {
    Available,
    Legacy,
    DualSlot,
}

pub(super) struct Update {
    status: UploadStatus,
    presented: Id,
    begin_job: u32,
    pending: bool,
    batch: Batch,
    prefix: [u8; 512],
    pub(super) slots: super::usb::authority::Slots,
    pub(super) usb: super::usb::receive::Receiver,
}

impl UpdateRequest {
    pub(super) fn valid_stream(&self, size: u32) -> bool {
        self.socket_fd >= 0
            && (1..=1024 * 1024).contains(&self.length)
            && self.prefix_length <= 512
            && u32::from(self.prefix_length) <= self.length
            && self.length <= size.saturating_sub(self.offset)
    }
    fn valid_image(&self) -> bool {
        (1..=MAX_IMAGE).contains(&self.size_bytes)
            && valid_id(&self.sha256)
            && valid_id(&self.release_id)
    }
}

impl Update {
    pub(super) const EMPTY: Self = Self {
        status: UploadStatus::EMPTY,
        presented: [0; 65],
        begin_job: 0,
        pending: false,
        batch: Batch::Available,
        prefix: [0; 512],
        usb: super::usb::receive::Receiver::EMPTY,
        slots: super::usb::authority::Slots::EMPTY,
    };

    pub(super) fn observe(
        &self,
        id: Option<&Id>,
        out: &mut core::mem::MaybeUninit<UploadStatus>,
    ) -> bool {
        if id.is_some_and(|id| id != &self.status.transaction_id) {
            return false;
        }
        out.write(self.status);
        true
    }

    pub(super) fn present(&mut self, id: &Id) {
        self.presented = *id;
    }
    pub(super) fn waiting(&self, id: Option<&Id>, elapsed: u32, timeout: u32) -> bool {
        elapsed < timeout && id != Some(&self.presented)
    }

    pub(super) fn busy(&self) -> bool {
        self.pending || self.uploading()
    }
    fn uploading(&self) -> bool {
        self.streaming()
            || matches!(
                self.status.state,
                QUEUED | RECEIVING | VERIFYING | ACTIVATING | REBOOTING
            )
    }
    pub(super) fn streaming(&self) -> bool {
        self.batch != Batch::Available
    }
    pub(super) fn usb_stream(&mut self, in_use: bool) -> bool {
        match (&self.batch, in_use) {
            (Batch::Available, true) if !self.busy() => self.batch = Batch::DualSlot,
            (Batch::DualSlot, false) => self.batch = Batch::Available,
            _ => return false,
        }
        true
    }

    fn image(&mut self, req: &UpdateRequest) {
        self.status = UploadStatus::EMPTY;
        self.status.transaction_id = req.transaction_id;
        self.status.sha256 = req.sha256;
        self.status.release_id = req.release_id;
        self.status.size_bytes = req.size_bytes;
        self.begin_job = 0;
        self.presented[0] = 0;
    }
    pub(super) fn state(&mut self, state: u8, error: &[u8]) {
        self.status.state = state;
        for (i, out) in self.status.error.iter_mut().enumerate() {
            *out = error.get(i).copied().unwrap_or(0);
            if *out == 0 {
                break;
            }
        }
    }

    // The reservation lasts until the worker joins the network receiver
    // or the queue rejects this command. No workspace pointers survive.
    pub(super) fn submit(
        &mut self,
        req: &mut UpdateRequest,
        now: u64,
        activity: u64,
        prefix: &[u8],
    ) -> bool {
        if prefix.len() != usize::from(req.prefix_length)
            || prefix.len() > self.prefix.len()
            || (!prefix.is_empty() && !matches!(req.kind, STREAM | RECEIVE_STREAM))
        {
            return false;
        }
        let admitted = if req.kind == RECEIVE_STREAM {
            self.stream(req)
        } else {
            self.admit(req, now, activity)
        };
        if admitted {
            // The input length is checked before reservation. A bounded
            // iterator also keeps the slice-length panic path off this task.
            for (dst, src) in self.prefix.iter_mut().zip(prefix) {
                *dst = *src;
            }
        }
        admitted
    }

    #[cfg(any(feature = "update-host", target_arch = "xtensa"))]
    pub(super) fn prefix(&self) -> &[u8; 512] {
        &self.prefix
    }

    fn admit(&mut self, req: &mut UpdateRequest, now: u64, activity: u64) -> bool {
        if self.pending {
            return false;
        }
        if req.kind == CONFIRM {
            if !valid_id(&req.release_id)
                || self.uploading()
                || self.usb.pending()
                || self.usb.storage()
            {
                return false;
            }
            self.pending = true;
            return true;
        }
        if !self.slots.absent()
            || self.usb.pending()
            || self.usb.storage()
            || !valid_id(&req.transaction_id)
        {
            return false;
        }
        let status = &self.status;
        let same = status.transaction_id == req.transaction_id;
        match req.kind {
            BEGIN if req.valid_image() => {
                if same
                    && status.size_bytes == req.size_bytes
                    && status.sha256 == req.sha256
                    && status.release_id == req.release_id
                    && self.begin_job != 0
                {
                    req.job_id = self.begin_job;
                    return false;
                }
                if self.busy() {
                    return false;
                }
                self.pending = true;
                self.image(req);
                self.state(QUEUED, &[]);
            }
            RESTORE
                if req.valid_image()
                    && !self.streaming()
                    && matches!(status.state, IDLE | STAGED | CONFIRMED) =>
            {
                self.pending = true;
            }
            STREAM if same && self.writable(req) => self.batch = Batch::Legacy,
            COMPLETE
                if same
                    && status.state == RECEIVING
                    && !self.streaming()
                    && status.received_bytes == status.size_bytes =>
            {
                req.sha256 = status.sha256;
                req.release_id = status.release_id;
                self.state(VERIFYING, &[]);
            }
            ACTIVATE
                if same
                    && req.machine_off != 0
                    && status.state == STAGED
                    && valid_id(&status.release_id)
                    && now.saturating_sub(activity) >= 30_000_000 =>
            {
                req.release_id = status.release_id;
                req.sha256 = status.sha256;
                req.size_bytes = status.size_bytes;
                self.status.state = ACTIVATING;
            }
            _ => return false,
        }
        true
    }

    pub(super) fn delivered(&mut self, req: &UpdateRequest, sent: bool) {
        if req.kind == BEGIN {
            self.pending = false;
            if sent {
                self.begin_job = req.job_id;
            }
        }
        if !sent {
            match req.kind {
                BEGIN | COMPLETE => self.state(FAILED, b"native OTA queue is full"),
                RESTORE | CONFIRM => self.pending = false,
                RECEIVE_STREAM => self.synced_usb(req.poc_lease, false),
                STREAM => self.batch = Batch::Available,
                ACTIVATE => self.status.state = STAGED,
                _ => {}
            }
        }
    }
    #[cfg(any(feature = "update-host", target_arch = "xtensa"))]
    pub(super) fn confirmed(&mut self) {
        self.pending = false;
    }
    pub(super) fn restore(&mut self, req: Option<&UpdateRequest>) {
        self.pending = false;
        if let Some(req) = req {
            self.image(req);
            self.opened(true);
        }
    }
    pub(super) fn opened(&mut self, existing: bool) {
        self.status.received_bytes = if existing { self.status.size_bytes } else { 0 };
        self.state(if existing { STAGED } else { RECEIVING }, &[]);
    }
    fn writable(&self, req: &UpdateRequest) -> bool {
        let s = &self.status;
        !self.streaming()
            && s.state == RECEIVING
            && req.offset == s.received_bytes
            && req.valid_stream(s.size_bytes)
    }
    pub(super) fn current(&self, req: &UpdateRequest) -> bool {
        let s = &self.status;
        s.transaction_id == req.transaction_id
            && match req.kind {
                STREAM => {
                    self.batch == Batch::Legacy
                        && s.state == RECEIVING
                        && req.offset == s.received_bytes
                }
                COMPLETE => {
                    s.state == VERIFYING
                        && s.received_bytes == s.size_bytes
                        && s.sha256 == req.sha256
                        && s.release_id == req.release_id
                }
                ACTIVATE => {
                    s.state == ACTIVATING
                        && valid_id(&req.sha256)
                        && s.sha256 == req.sha256
                        && s.release_id == req.release_id
                        && req.size_bytes == s.size_bytes
                }
                _ => false,
            }
    }
    #[cfg(any(feature = "update-host", target_arch = "xtensa"))]
    pub(super) fn wrote(&mut self, elapsed: u64) {
        let s = &mut self.status;
        s.write_batches = s.write_batches.wrapping_add(1);
        s.write_total_us = s.write_total_us.wrapping_add(elapsed);
        s.write_max_us = s.write_max_us.max(elapsed);
    }
    #[cfg(any(feature = "update-host", target_arch = "xtensa"))]
    pub(super) fn synced(&mut self, req: &UpdateRequest, error: &[u8]) {
        if !self.current(req) {
            return;
        }
        self.batch = Batch::Available;
        if error.is_empty() {
            self.status.received_bytes += req.length;
        } else {
            self.state(FAILED, error);
        }
    }
    pub(super) fn journal(&mut self, record: &Record, loaded: bool) {
        // Mount retry or activation may read an older transaction.
        // Never replace a live upload or its pinned identity.
        let replace = loaded && !self.uploading();
        let s = &mut self.status;
        if replace {
            if s.transaction_id != record.transaction {
                self.begin_job = 0;
            }
            s.transaction_id = record.transaction;
            s.sha256 = record.candidate_digest;
            s.release_id = record.candidate;
            s.size_bytes = u32::from_le_bytes(record.candidate_bytes);
            s.received_bytes = s.size_bytes;
            s.state = if matches!(record.phase, MAIN_CONFIRMED | ROLLBACK_CONFIRMED) {
                CONFIRMED
            } else {
                STAGED
            };
        }
        s.journal_phase = record.phase;
        s.journal_generation = record.generation();
        s.previous_release_id = record.previous;
    }
    pub(super) fn activating(&mut self, req: &UpdateRequest) {
        let s = &mut self.status;
        s.transaction_id = req.transaction_id;
        s.sha256 = req.sha256;
        s.release_id = req.release_id;
        s.size_bytes = req.size_bytes;
        s.received_bytes = req.size_bytes;
        s.state = ACTIVATING;
    }
}
