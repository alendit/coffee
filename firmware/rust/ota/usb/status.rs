//! Detached snapshot for a workspace query or display frame. The durable
//! prefix is the only offset a sender may use after reconnecting.
#![forbid(unsafe_code)]
use super::{Authority, GOOD, Id, PENDING, READY, ROLLBACK, Upload};
use crate::{
    ota::update::{ACTIVATING, CONFIRMED, FAILED, IDLE, RECEIVING, STAGED},
    snapshots::UploadStatus,
};

impl Authority {
    pub(in crate::ota) fn status(
        &self,
        id: Option<&Id>,
        receive: Option<&Upload>,
        durable: u32,
        failed: bool,
        out: &mut UploadStatus,
    ) -> bool {
        if !self.valid() {
            return false;
        }
        *out = UploadStatus::EMPTY;
        out.backend = 1;
        out.generation = self.generation();
        out.authority_state = self.state;
        out.good_slot = self.good;
        if let Some(upload) = receive.filter(|upload| id.is_none_or(|id| id == &upload.digest)) {
            out.transaction_id = upload.digest;
            out.sha256 = upload.digest;
            out.release_id = upload.release;
            out.size_bytes = upload.size;
            out.received_bytes = durable;
            out.slot = upload.target;
            out.state = if failed {
                for (b, &value) in out
                    .error
                    .iter_mut()
                    .zip(b"dual-slot receive failed; start a fresh transfer")
                {
                    *b = value;
                }
                FAILED
            } else {
                RECEIVING
            };
            return true;
        }

        let good = self.good_index();
        let other = self.alternate();
        let selected = if let Some(id) = id {
            // Reinstall can leave identical images in both slots. GOOD
            // refers to the current copy, READY to its replacement.
            if self.state == GOOD && self.slots[good].digest == *id {
                good
            } else if !self.slots[other].empty() && self.slots[other].digest == *id {
                other
            } else if self.slots[good].digest == *id {
                good
            } else {
                out.state = IDLE;
                return true;
            }
        } else if matches!(self.state, READY | PENDING | ROLLBACK) {
            other
        } else {
            good
        };

        let slot = &self.slots[selected];
        out.transaction_id = slot.digest;
        out.sha256 = slot.digest;
        out.release_id = slot.release;
        out.size_bytes = u32::from_le_bytes(slot.size);
        out.received_bytes = out.size_bytes;
        out.slot = selected as u8;
        out.state = match (selected == good, self.state) {
            (false, READY) => STAGED,
            (false, PENDING) => ACTIVATING,
            (true, GOOD) => CONFIRMED,
            _ => FAILED,
        };
        true
    }
}
