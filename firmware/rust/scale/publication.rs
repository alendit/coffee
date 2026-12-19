//! Commit only readings belonging to the current ready connection.
//! The queue notification can be consumed before publication, so wake
//! the controller again when the visible snapshot actually changes.
#![forbid(unsafe_code)]
use super::{Event, Snapshot};
use crate::{
    recorder::constants::{SCALE_QUALITY, SCALE_REASON_TARE_UNKNOWN, SCALE_REASON_TARE_VERIFIED},
    snapshots::TareInput,
    wake_adapter,
};

#[inline(never)]
pub(super) fn publish(sample: &Snapshot) -> Snapshot {
    let (before, after) = super::lifecycle_adapter::manager(|owner| owner.publish(sample));
    if before != after {
        wake_adapter::scale();
    }
    after
}

pub(super) fn observe_tare(sample: &Snapshot, now_us: u64) -> Option<Event> {
    let mut input = TareInput {
        now_us,
        valid: sample.valid.into(),
        generation: sample.generation,
        sequence: sample.sequence,
        received_us: sample.received_us,
        weight: sample.decoded.weight_cg,
        ..TareInput::EMPTY
    };
    let (view, verified) = super::tare::adapter::observe(|owner, timeout| {
        input.result = timeout;
        owner.observe(&input)
    })?;
    let reason = if verified {
        SCALE_REASON_TARE_VERIFIED
    } else {
        SCALE_REASON_TARE_UNKNOWN
    };
    Some(tare_event(
        &view,
        reason,
        if verified { sample.received_us } else { now_us },
    ))
}

pub(super) fn tare_event(view: &crate::snapshots::TareView, reason: u8, received_us: u64) -> Event {
    Event {
        kind: SCALE_QUALITY,
        reason,
        received_us,
        quality_flags: super::quality::flags(reason),
        generation: view.generation,
        scale_sequence: view.sequence,
        request_id: view.id,
        address_type: view.address_type,
        address: view.address,
        count: 1,
        detail_status: view.result,
        ..Event::EMPTY
    }
}

pub(super) fn tare_receipt(view: &crate::snapshots::TareView, delivered: bool, at: u64) -> Event {
    let reason = if delivered {
        crate::recorder::constants::SCALE_REASON_TARE_TRANSPORT_COMPLETE
    } else {
        SCALE_REASON_TARE_UNKNOWN
    };
    tare_event(view, reason, at)
}
