//! The telemetry worker is the sole writer of the current cup and its
//! bounded backlog of pressure, scale, heater and thermal observations.
use crate::snapshots::*;
mod backlog;
mod bridge;
mod cleaning;
mod cup;
mod cycle;
mod cycle_adapter;
mod dispatch;
mod handoff;
mod handoff_adapter;
mod history;
mod interval;
mod lifecycle;
mod output;
mod projection;
#[cfg(any(target_arch = "xtensa", feature = "event-host"))]
mod queue;
#[cfg(any(target_arch = "xtensa", feature = "event-host"))]
pub(crate) mod queue_adapter;
mod routing;
#[cfg(any(target_arch = "xtensa", feature = "record-host"))]
pub(crate) mod start;
mod stream;
mod thermal;
mod thermal_input;
use crate::transport::capture::{Record, recording::Parser};
use backlog::Pending;
use bridge::Port;
use output::Writer;
use routing::recent;
pub(crate) fn same_id(first: &[u8], second: &[u8]) -> bool {
    first
        .iter()
        .take_while(|&&v| v != 0)
        .eq(second.iter().take_while(|&&v| v != 0))
}
fn copy_text(dst: &mut [u8], src: &[u8]) {
    let cap = dst.len().saturating_sub(1);
    let mut end = 0;
    for (d, &v) in dst.iter_mut().take(cap).zip(src) {
        if v == 0 {
            break;
        }
        *d = v;
        end += 1;
    }
    if let Some(byte) = dst.get_mut(end) {
        *byte = 0;
    }
}

pub(crate) mod constants;
use constants::*;
fn hash_id(id: &[u8]) -> u64 {
    if id.first().copied().unwrap_or_default() == 0 {
        return 0;
    }
    let mut h = 14695981039346656037u64;
    for &byte in id {
        if byte == 0 {
            break;
        }
        h = (h ^ u64::from(byte)).wrapping_mul(1099511628211);
    }
    h.max(1)
}
fn shift<T: Copy>(points: &mut [T]) {
    let mut iter = points.iter_mut();
    let Some(mut slot) = iter.next() else {
        return;
    };
    for next in iter {
        *slot = *next;
        slot = next;
    }
}
fn scale_quality_flags(reason: u8) -> u32 {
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

#[derive(Default, Clone, Copy)]
struct ScalePoint {
    received_us: u64,
    filtered_weight_cg: i32,
    generation: u32,
}
struct Cup {
    selected_scale_address_type: u8,
    selected_scale_address: [u8; 6],
    selected_scale_device_known: u8,
    scale_stream_ready: u8,
    scale_address_type: u8,
    scale_address: [u8; 6],
    scale_device_known: u8,
    current_scale_eligible: u8,
    scale_device_changed: u8,
    scale_sample_seen: u8,
    scale_device_change_us: u64,
    scale_generation: u32,
    previous_scale_generation: u32,
    scale_generation_known: u8,
    scale_generation_change_us: u64,
    prebrew: [ScalePoint; 10],
    prebrew_count: u8,
    prebrew_invalidated: u8,
    tail_window: [ScalePoint; 32],
    tail_window_count: u8,
    scale_baseline_valid: u8,
    scale_onset_prefix_valid: u8,
    scale_onset_confirmed: u8,
    scale_complete: u8,
    scale_seen_without_baseline: u8,
    tail_active: u8,
    tail_reason: u8,
    onset_candidate_count: u8,
    scale_last_generation_known: u8,
    scale_quality_flags: u32,
    shot_start_tare_id: u32,
    scale_last_generation: u32,
    scale_last_sequence: u32,
    onset_candidate_start_us: u64,
    onset_candidate_last_us: u64,
    scale_last_sample_us: u64,
    scale_last_filtered_weight_cg: i32,
    scale_last_reported_flow_cg_s: i32,
    scale_flow_epoch: u32,
    scale_last_flow_epoch: u32,
    scale_shot_epoch: u32,
    scale_cup_onset_epoch: u32,
    scale_last_reported_flow_valid: u8,
    last_selected_scale_us: u64,
    last_selected_scale_address_type: u8,
    last_selected_scale_address: [u8; 6],
    machine_end_us: u64,
    tail_deadline_us: u64,
    scale_metrics: Metrics,
    current_start: Start,
    current_preinfusion: Preinfusion,
    current_recipe_identity_hash: u64,
    active: u8,
}
#[derive(Default, Clone, Copy)]
struct Update {
    metrics_us: u64,
    sample_quality: u8,
    tail_reason: u8,
    record: bool,
    generation_changed: bool,
    device_changed: bool,
}
#[derive(Default, Clone, Copy)]
struct PendingObservation {
    at_us: u64,
    quality_flags: u32,
    heater_on: u8,
    invalid: u8,
}
struct RecentSpan {
    start: Start,
    end_us: u64,
    last_sequence: u64,
    status: u8,
    valid: u8,
    persistence_frozen: u8,
    scale_device_known: u8,
    scale_address_type: u8,
    scale_address: [u8; 6],
    scale_eligible: u8,
    scale_device_changed: u8,
    scale_generation_known: u8,
    scale_generation: u32,
    previous_scale_generation: u32,
    scale_device_change_us: u64,
    scale_generation_change_us: u64,
    machine_end_us: u64,
    tail_reason: u8,
    scale_quality_flags: u32,
    scale_metrics: Metrics,
    scale_onset_prefix_valid: u8,
    scale_onset_confirmed: u8,
    scale_complete: u8,
    scale_baseline_valid: u8,
    onset_candidate_count: u8,
    onset_candidate_start_us: u64,
    onset_candidate_last_us: u64,
    scale_last_sample_us: u64,
    scale_last_filtered_weight_cg: i32,
}
#[derive(Clone, Copy)]
struct PendingThermalClose {
    start: Start,
    trace_index: u32,
    at_us: u64,
    sample: ThermalSample,
    valid: u8,
}
// These views share the recorder's fixed PSRAM allocation. Ordinary
// operations borrow only the first field. The lifecycle worker also
// detaches the stop and request here before leaving the data-plane lock.
#[cfg(any(target_arch = "xtensa", feature = "lifecycle-host"))]
#[repr(C)]
struct Recording {
    recorder: Recorder,
    pending: crate::brew::recipes::Deferred,
    recovery: RecipeEvent,
}

struct Recorder {
    cup: Cup,
    writer: Writer,
    parser: Parser,
    sample_interval_start_us: u64,
    last_closed_end_us: u64,
    latest_cycle_us: u64,
    signed_temperature_sum_milli_c: i64,
    signed_display_offset_sum_milli_c: i64,
    cycle_count: u8,
    temperature_observations: u8,
    sample_index: u16,
    machine_state_known: u8,
    machine_brew_running: u8,
    owner_managed: u8,
    native_request_pending: u8,
    native_request_us: u64,
    native_admission_us: u64,
    current_terminal_status: u8,
    thermal_trace_index: u32,
    thermal_lost: u32,
    thermal_recovery_deadline_us: u64,
    thermal_trace_active: u8,
    thermal_recovery_active: u8,
    thermal_loading_active: u8,
    thermal_context_emitted: u8,
    thermal_request_context_frozen: u8,
    thermal_start: Start,
    thermal_pre_context: [ThermalObservation; 32],
    thermal_pre_context_head: u8,
    thermal_pre_context_count: u8,
    thermal_closes: [PendingThermalClose; 2],
    thermal_close_next: u8,
    all_heat_unknown: u8,
    current_quality_flags: u32,
    pending: Pending<PendingObservation, 32>,
    recent: [RecentSpan; 16],
    recent_next: u8,
    pending_scale: Pending<ScaleEvent, 64>,
    pending_pressure: Pending<PressureEvent, 32>,
    pending_pressure_high_water: u32,
    pending_pressure_dropped: u32,
    pending_scale_high_water: u32,
    pending_scale_dropped: u32,
    pending_scale_unreported: u32,
    pending_scale_drop_first_us: u64,
    pending_scale_drop_last_us: u64,
    last_machine_event_us: u64,
    current_persistence_frozen: u8,
    review_stats: Review,
    completed_summary: Completed,
    completed_sequence: u32,
}

fn capture_time(wall: i64, mono: u64, event: u64) -> i64 {
    if wall <= 0 || event > mono || event > i64::MAX as u64 {
        return 0;
    }
    (wall as u64).saturating_sub(mono - event) as i64
}
