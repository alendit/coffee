//! C entry points require the same owner_mux as the lifecycle. All
//! outputs are copies. No reference survives a call to a queue or NimBLE.
use super::super::lifecycle::discovery::{Action, Candidate, Peer};
use super::locked;
use core::mem::MaybeUninit;

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_configure_locked(device: &Peer) -> bool {
    unsafe { locked(|o| o.configure(*device)) }
}
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_selected_locked(out: Option<&mut MaybeUninit<Peer>>) -> bool {
    let Some(peer) = (unsafe { locked(|o| o.search.selected()) }) else {
        return false;
    };
    if let Some(out) = out {
        out.write(peer);
    }
    true
}
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_dial_started_locked(generation: u32, peer: &Peer) {
    unsafe { locked(|o| o.dial_started(generation, *peer)) }
}
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_peer_locked(kind: &mut u8, address: &mut [u8; 6]) -> bool {
    unsafe { locked(|o| o.peer(kind, address)) }
}
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_disconnect_peer_locked() {
    unsafe { locked(|o| o.disconnect_peer()) }
}
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_candidates_locked(
    out: &mut [MaybeUninit<Candidate>; 8],
    generation: &mut MaybeUninit<u32>,
) -> u8 {
    unsafe {
        locked(|o| {
            generation.write(o.search.generation());
            let rows = o.search.rows();
            for (src, dst) in rows.iter().zip(out) {
                dst.write(*src);
            }
            rows.len() as u8
        })
    }
}
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_reserve_scan_locked() -> bool {
    unsafe { locked(|o| o.reserve_scan()) }
}
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_reserve_selection_locked(
    id: u8,
    generation: u32,
    out: &mut MaybeUninit<Candidate>,
) -> bool {
    let Some(candidate) = (unsafe { locked(|o| o.reserve_selection(id, generation)) }) else {
        return false;
    };
    out.write(candidate);
    true
}
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_submitted_locked(ok: bool) {
    unsafe { locked(|o| o.submitted(ok)) }
}
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_manual_queued_locked() -> bool {
    unsafe { locked(|o| o.search.queued()) }
}
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_dequeue_locked(
    now: u64,
    connected: bool,
    disconnecting: bool,
    peer: &mut Peer,
) -> Action {
    unsafe { locked(|o| o.dequeue(now, connected, disconnecting, peer)) }
}
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_waiting_locked() -> bool {
    unsafe { locked(|o| o.waiting()) }
}
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_resume_locked(now: u64, peer: &mut Peer) -> Action {
    unsafe { locked(|o| o.resume(now, peer)) }
}
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_scan_begin_locked(duration_ms: &mut MaybeUninit<i32>) -> u32 {
    let Some((generation, ms)) = (unsafe { locked(|o| o.start_scan()) }) else {
        return 0;
    };
    duration_ms.write(ms);
    generation
}
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_scan_observe_locked(
    generation: u32,
    candidate: &Candidate,
) -> bool {
    unsafe { locked(|o| o.search.observe(generation, candidate)) }
}
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_scan_error_locked(error: i32, now: u64) {
    unsafe { locked(|o| o.scan_error(error, now)) }
}
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_scan_finish_locked(
    generation: u32,
    error: i32,
    now: u64,
    peer: &mut Peer,
) -> bool {
    unsafe { locked(|o| o.finish_scan(generation, error, now, peer)) }
}
