//! Commit only readings belonging to the current ready connection.
//! The queue notification can be consumed before publication, so wake
//! the controller again when the visible snapshot actually changes.
#![forbid(unsafe_code)]
use super::{Event, Snapshot, lifecycle, publication_adapter as port};
use crate::{
    recorder::constants::{
        SCALE_QUALITY, SCALE_QUALITY_TARE, SCALE_REASON_TARE_UNKNOWN, SCALE_REASON_TARE_VERIFIED,
    },
    snapshots::TareInput,
    wake_adapter,
};

#[inline(never)]
pub(super) fn publish(sample: &Snapshot) -> Snapshot {
    let (before, after) = port::live(|live, state, pending| {
        let ready = state == lifecycle::READY && !pending;
        let before = live.snapshot(ready);
        live.accept(ready, sample);
        (before, live.snapshot(ready))
    });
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
    let (view, verified) = port::tare(|owner, timeout| {
        input.result = timeout;
        owner.observe(&input)
    })?;
    Some(Event {
        kind: SCALE_QUALITY,
        reason: if verified {
            SCALE_REASON_TARE_VERIFIED
        } else {
            SCALE_REASON_TARE_UNKNOWN
        },
        received_us: if verified { sample.received_us } else { now_us },
        quality_flags: SCALE_QUALITY_TARE,
        generation: view.generation,
        scale_sequence: view.sequence,
        request_id: view.id,
        address_type: view.address_type,
        address: view.address,
        count: 1,
        detail_status: view.result,
        ..Event::EMPTY
    })
}
