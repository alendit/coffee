//! Detached snapshot for a workspace query or display frame. The durable
//! prefix is the only offset a sender may use after reconnecting.
#![forbid(unsafe_code)]
use super::{Authority, GOOD, Id, PENDING, READY, ROLLBACK, Upload};
use crate::{
    ota::update::{ACTIVATING, CONFIRMED, FAILED, IDLE, RECEIVING, STAGED},
    snapshots::UploadStatus,
};

use crate::ota::{record::valid_id, update_adapter::view::locked};
use core::mem::MaybeUninit;

pub(in crate::ota) fn observe(key: Option<&Id>, out: &mut MaybeUninit<UploadStatus>) -> bool {
    let mut record = Authority::EMPTY;
    observe_into(key, out, &mut record)
}

// Both callers use the same lock and the same detached validation. The
// display has a persistent scratch slot and need not stack the record.
fn observe_into(
    key: Option<&Id>,
    out: &mut MaybeUninit<UploadStatus>,
    authority: &mut Authority,
) -> bool {
    // SD requires lowercase hexadecimal. The USB record format accepts
    // either case. Parse before the lock, then read one consistent state.
    let legacy_key = key.is_none_or(valid_id);
    let mut progress = None;
    let immediate = locked(|owner| {
        if owner.slots.absent() {
            return Some(legacy_key && owner.observe(key, out));
        }
        let Some(record) = owner.slots.present() else {
            return Some(false);
        };
        *authority = *record;
        progress = owner.usb.snapshot();
        None
    });
    immediate.unwrap_or_else(|| authority.status(key, progress.as_ref(), out))
}

#[cfg(any(feature = "screen-host", target_arch = "xtensa"))]
#[inline(always)]
pub(crate) fn display_status(out: &mut MaybeUninit<UploadStatus>, record: &mut Authority) -> bool {
    observe_into(None, out, record)
}

impl Authority {
    fn status(
        &self,
        id: Option<&Id>,
        progress: Option<&(Upload, u32, bool)>,
        out: &mut MaybeUninit<UploadStatus>,
    ) -> bool {
        if !self.valid() {
            return false;
        }
        let out = out.write(UploadStatus::EMPTY);
        out.backend = 1;
        out.generation = self.generation();
        out.authority_state = self.state;
        out.good_slot = self.good;
        if let Some((upload, durable, failed)) =
            progress.filter(|(upload, _, _)| id.is_none_or(|id| id == &upload.digest))
        {
            out.transaction_id = upload.digest;
            out.sha256 = upload.digest;
            out.release_id = upload.release;
            out.size_bytes = upload.size;
            out.received_bytes = *durable;
            out.slot = upload.target;
            out.state = if *failed {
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
