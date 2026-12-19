//! The quality mask is part of the persisted shot event format. Selection
//! and loss carry flags even without a weight. Stream readiness and a tare
//! request are timeline markers and do not by themselves invalidate a cup.
#![forbid(unsafe_code)]
use crate::recorder::constants::*;

pub(super) fn flags(reason: u8) -> u32 {
    match reason {
        SCALE_REASON_MALFORMED => SCALE_QUALITY_MALFORMED,
        SCALE_REASON_STALE_GENERATION => SCALE_QUALITY_STALE_GENERATION,
        SCALE_REASON_HANDOFF_LOSS => SCALE_QUALITY_HANDOFF_LOSS,
        SCALE_REASON_CALLBACK_LOSS => SCALE_QUALITY_CALLBACK_LOSS,
        SCALE_REASON_DISCONNECT => SCALE_QUALITY_DISCONNECT,
        SCALE_REASON_HOST_FAILURE => SCALE_QUALITY_HOST_FAILURE,
        SCALE_REASON_DEVICE_SELECTION => SCALE_QUALITY_DEVICE_SELECTION,
        SCALE_REASON_TARE_SUBMITTED
        | SCALE_REASON_TARE_TRANSPORT_COMPLETE
        | SCALE_REASON_TARE_VERIFIED
        | SCALE_REASON_TARE_UNKNOWN => SCALE_QUALITY_TARE,
        SCALE_REASON_INGRESS_LOSS => SCALE_QUALITY_INGRESS_LOSS,
        SCALE_REASON_GENERATION_CHANGE => SCALE_QUALITY_GENERATION_GAP,
        SCALE_REASON_DISCONTINUITY => SCALE_QUALITY_DISCONTINUITY,
        SCALE_REASON_GAP => SCALE_QUALITY_GAP,
        _ => 0,
    }
}
