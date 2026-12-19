//! Scale lifecycle ABI. The caller holds owner_mux for each operation.
//! Only values are copied out. A timer or NimBLE call never holds a loan.
mod discovery;
mod probe;
use super::lifecycle::{Owner, STARTUP_US, Snapshot};
use core::{cell::UnsafeCell, mem::MaybeUninit};

struct State(UnsafeCell<Owner>);
// SAFETY: all accesses occur under the BLE owner lock. The single-threaded
// host replay uses these same entry points with ordered platform callbacks.
unsafe impl Sync for State {}
static STATE: State = State(UnsafeCell::new(Owner::NEW));

unsafe fn locked<T>(f: impl FnOnce(&mut Owner) -> T) -> T {
    f(unsafe { &mut *STATE.0.get() })
}

#[cfg(any(target_arch = "xtensa", feature = "scale-host"))]
pub(super) fn manager<T>(f: impl FnOnce(&mut Owner) -> T) -> T {
    unsafe extern "C" {
        fn coffee_scale_lifecycle_enter();
        fn coffee_scale_leave();
    }
    // SAFETY: this is the same non-recursive owner_mux as the callbacks.
    // The Rust borrow ends before release. No radio operation runs here.
    unsafe {
        coffee_scale_lifecycle_enter();
        let value = locked(f);
        coffee_scale_leave();
        value
    }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_lifecycle_snapshot_locked(out: &mut MaybeUninit<Snapshot>) {
    out.write(unsafe { locked(|o| o.view) });
}

#[unsafe(no_mangle)]
extern "C" fn coffee_scale_startup_timeout_us() -> u64 {
    STARTUP_US
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_lifecycle_begin_attempt_locked(generation: u32) -> bool {
    unsafe { locked(|o| o.begin_attempt(generation)) }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_link_diag_current_locked(
    handle: u16,
    generation: u32,
    pending: bool,
) -> bool {
    unsafe { locked(|o| o.diagnostic_current(handle, generation, pending)) }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_lifecycle_pending_locked(generation: u32) -> bool {
    unsafe { locked(|o| o.current(generation)) }
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_lifecycle_take_connection_attempt_locked(
    generation: u32,
    success: bool,
) -> bool {
    unsafe { locked(|o| o.take(generation, success)) }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_lifecycle_state_locked() -> u32 {
    unsafe { locked(|o| o.view.status.state) }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_lifecycle_request_start_locked(now: u64) -> bool {
    unsafe { locked(|o| o.request(now)) }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_lifecycle_start_error_locked(error: i32, now: u64) {
    unsafe { locked(|o| o.start_error(error, now)) }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_lifecycle_remaining_locked(now: u64) -> u64 {
    unsafe { locked(|o| o.remaining(now)) }
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_lifecycle_begin_activation_locked(now: u64) -> bool {
    unsafe { locked(|o| o.begin(now)) }
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_lifecycle_host_allowed_locked() -> bool {
    unsafe { locked(|o| o.host_allowed()) }
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_lifecycle_nimble_init_result_locked(
    result: i32,
    now: u64,
) -> bool {
    unsafe { locked(|o| o.result(false, result, now)) }
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_lifecycle_host_task_result_locked(result: i32, now: u64) -> bool {
    unsafe { locked(|o| o.result(true, result, now)) }
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_lifecycle_on_sync_locked(now: u64) -> bool {
    unsafe { locked(|o| o.sync(now)) }
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_lifecycle_discovery_locked(stage: u32, now: u64) {
    unsafe { locked(|o| o.discovery(stage, now)) }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_lifecycle_expire_startup_locked(now: u64, error: i32) -> bool {
    unsafe { locked(|o| o.expire(now, error)) }
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_lifecycle_fail_locked(stage: u32, error: i32) {
    unsafe { locked(|o| o.fail(stage, error)) }
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_lifecycle_transition_locked(
    next: u32,
    stage: u32,
    now: u64,
) -> bool {
    unsafe { locked(|o| o.transition(next, stage, now)) }
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_lifecycle_reconnect_locked(error: i32, now: u64) -> bool {
    unsafe { locked(|o| o.reconnect(error, now)) }
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_lifecycle_schedule_reconnect_retry_us_locked(now: u64) -> u64 {
    unsafe { locked(|o| o.schedule(now)) }
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_lifecycle_cancel_retry_locked() {
    unsafe { locked(|o| o.cancel()) }
}

#[cfg(any(target_arch = "xtensa", feature = "scale-host"))]
pub(super) fn scan_due(now: u64) -> bool {
    manager(|owner| {
        #[cfg(any(feature = "ble-diagnostics", feature = "scale-host"))]
        // SAFETY: the trace and retry deadline share owner_mux.
        unsafe {
            super::trace_adapter::locked(|trace| trace.expire(now))
        };
        owner.due(now)
    })
}

#[cfg(any(target_arch = "xtensa", feature = "scale-host"))]
pub(super) fn deadline() -> u64 {
    // SAFETY: deadlines are read under owner_mux without retaining
    // references or exposing a mutable snapshot to the radio adapter.
    manager(|owner| unsafe {
        let tare = super::tare::adapter::locked(|tare| tare.deadline());
        let timer = super::timer::adapter::locked(|timer, _| timer.wake_deadline());
        let next = owner.deadline().min(tare).min(timer);
        #[cfg(any(feature = "ble-diagnostics", feature = "scale-host"))]
        let next = next.min(super::trace_adapter::locked(|trace| {
            trace.deadline().unwrap_or(u64::MAX)
        }));
        next
    })
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_lifecycle_retry_deadline_locked() -> u64 {
    unsafe { locked(|o| o.deadline()) }
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_lifecycle_take_retry_locked(now: u64) -> bool {
    unsafe { locked(|o| o.due(now)) }
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_lifecycle_reset_host() {
    unsafe { locked(|o| *o = Owner::NEW) }
}

// The parity runner feeds each state pair to the production transition.
#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
extern "C" fn coffee_scale_lifecycle_transition(
    view: &mut super::lifecycle::Status,
    next: u32,
    stage: u32,
) -> bool {
    view.transition(next, stage)
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_missed_locked(advertisement: bool, at: u64) {
    unsafe { locked(|o| o.losses.missed(advertisement, at)) }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_drops_locked(
    callbacks: &mut MaybeUninit<u32>,
    advertisements: &mut MaybeUninit<u32>,
) {
    unsafe {
        locked(|o| {
            callbacks.write(o.losses.callbacks);
            advertisements.write(o.losses.advertisements);
        })
    }
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_detach_losses_locked(
    cursor: &mut u32,
    first: &mut u64,
    last: &mut u64,
) {
    unsafe { locked(|o| o.losses.detach(cursor, first, last)) }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_link_locked() -> super::lifecycle::link::View {
    unsafe { locked(|o| o.link_view()) }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_sample_locked(out: &mut MaybeUninit<super::Snapshot>) {
    out.write(unsafe { locked(|o| o.snapshot()) });
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_finish_connection_locked(
    handle: u16,
    generation: u32,
    success: bool,
) -> bool {
    unsafe { locked(|o| o.finish_connection(handle, generation, success)) }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_record_mtu_locked(
    handle: u16,
    generation: u32,
    channel: u16,
    att: u16,
    mtu: u16,
    received: u64,
) -> bool {
    unsafe { locked(|o| o.record_mtu(handle, generation, channel, att, mtu, received)) }
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_peer_mtu_locked(
    handle: u16,
    generation: u32,
    att: u16,
    observed: &mut MaybeUninit<u64>,
) -> u16 {
    let (mtu, at) = unsafe { locked(|o| o.link.peer_mtu(handle, generation, att)) };
    observed.write(at);
    mtu
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_fence_locked(handle: u16, generation: u32) -> bool {
    unsafe { locked(|o| o.link.fence(handle, generation)) }
}

#[cfg(any(target_arch = "xtensa", feature = "scale-host"))]
// Finish cancellation and history recording before the manager reports
// the detached peer or starts recovery.
#[inline(never)]
pub(super) fn disconnect(link: &crate::snapshots::RadioLink) -> bool {
    manager(|owner| {
        // SAFETY: owner_mux protects the live link, timer and diagnostic history.
        let accepted = unsafe {
            super::timer::adapter::locked(|timer, _| {
                owner.disconnected(link.connection, link.generation, link.status, timer)
            })
        };
        #[cfg(any(
            all(target_arch = "xtensa", feature = "ble-diagnostics"),
            feature = "scale-host"
        ))]
        if accepted {
            unsafe { super::diagnostics_adapter::complete(super::diagnostics::DISCONNECT, link) }
        }
        accepted
    })
}

#[cfg(any(
    all(target_arch = "xtensa", feature = "ble-diagnostics"),
    feature = "scale-host"
))]
pub(super) fn termination_failed(link: &crate::snapshots::RadioLink) {
    manager(|owner| {
        if owner.diagnostic_current(link.connection, link.generation, false) {
            // SAFETY: the same lock protects identity and history.
            unsafe { super::diagnostics_adapter::complete(super::diagnostics::FAILURE, link) }
        }
    })
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_disconnected_locked(
    handle: u16,
    generation: u32,
    status: i32,
) -> bool {
    // Both records share owner_mux. The delayed GAP event must match
    // the live generation before either record can change.
    unsafe {
        locked(|o| {
            super::timer::adapter::locked(|timer, _| {
                o.disconnected(handle, generation, status, timer)
            })
        })
    }
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_recover_locked(
    error: i32,
    now: u64,
    retry: bool,
) -> super::lifecycle::link::Recovery {
    unsafe { locked(|o| o.recover_link(error, now, retry)) }
}

use crate::snapshots::RadioHandles;

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_handles_locked(handles: &RadioHandles) {
    unsafe { locked(|o| o.update_handles(handles)) }
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_ready_locked(received: u64) -> u16 {
    unsafe { locked(|o| o.link.stream_ready(received)) }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_gatt_status_locked(
    handles: &mut MaybeUninit<RadioHandles>,
    ready: &mut MaybeUninit<u64>,
) -> u8 {
    let (phase, values, since) = unsafe { locked(|o| o.link.status()) };
    handles.write(values);
    ready.write(since);
    phase as u8
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_timer_link_locked() -> super::timer::Link {
    unsafe { locked(|o| o.timer_link()) }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_ingress_locked(connection: u16, attribute: u16) {
    unsafe { locked(|o| o.ingress(connection, attribute)) }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_notify_locked(
    generation: u32,
    connection: u16,
    attribute: u16,
    length: usize,
    present: bool,
) -> bool {
    unsafe { locked(|o| o.notify(generation, connection, attribute, length, present)) }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_notify_failed_locked(copied: bool) {
    unsafe { locked(|o| o.notifications.failed(copied)) }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_notifications_locked(
    out: &mut MaybeUninit<super::lifecycle::notification::Counters>,
) {
    out.write(unsafe { locked(|o| o.notifications) });
}

// Recheck the live connection with the command owner under the same lock.
// No queue, recorder or NimBLE service is invoked while these loans exist.
#[cfg(any(target_arch = "xtensa", feature = "scale-host"))]
pub(super) fn timer_reply(link: &crate::snapshots::RadioLink) {
    manager(|owner| unsafe {
        super::timer::adapter::locked(|timer, _| owner.timer_reply(link, timer))
    })
}

#[cfg(any(target_arch = "xtensa", feature = "scale-host"))]
pub(super) fn tare_reply(link: &crate::snapshots::RadioLink) -> Option<super::Event> {
    let (view, delivered) = manager(|owner| unsafe {
        super::tare::adapter::locked(|tare| owner.tare_reply(link, tare))
    })?;
    Some(super::publication::tare_receipt(
        &view,
        delivered,
        link.received_us,
    ))
}

#[cfg(any(target_arch = "xtensa", feature = "scale-host"))]
pub(super) fn recover(error: i32, now: u64, invalid: i32) -> Option<(u16, u32)> {
    use super::lifecycle::link::Recovery;
    manager(|owner| {
        let before = owner.link_view();
        let action = owner.recover_link(error, now, true);
        if matches!(action, Recovery::Terminate | Recovery::Wait) {
            let status = if error == 0 { invalid } else { error };
            // SAFETY: the manager lock covers both owners. Cancel the timer
            // against the old generation before requesting termination.
            unsafe {
                super::timer::adapter::locked(|timer, _| {
                    super::timer::coffee_bookoo_timer_connection_lost(
                        Some(timer),
                        before.generation,
                        status,
                    );
                })
            };
        }
        matches!(action, Recovery::Terminate).then_some((before.handle, before.generation))
    })
}

#[cfg(any(target_arch = "xtensa", feature = "scale-host"))]
unsafe extern "C" {
    safe fn coffee_scale_enqueue_tare_locked(ticket: u32, automatic: bool) -> bool;
}

#[cfg(any(target_arch = "xtensa", feature = "scale-host"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_admit_tare_locked(
    ack: u32,
    now: u64,
    automatic: bool,
    out: &mut MaybeUninit<crate::snapshots::TareView>,
) -> super::tare::Admission {
    // SAFETY: the VM holds owner_mux across this call. The queue primitive
    // copies its arguments without blocking or re-entering either owner.
    let (result, snapshot) = unsafe {
        locked(|owner| {
            super::tare::adapter::locked(|tare| {
                tare.admit(owner, ack, now, automatic, |id| {
                    coffee_scale_enqueue_tare_locked(id, automatic)
                })
            })
        })
    };
    out.write(snapshot);
    result
}

#[cfg(any(target_arch = "xtensa", feature = "scale-host"))]
pub(super) fn write_pending() -> bool {
    // SAFETY: timer receipts and submissions use this same owner lock.
    manager(|_| unsafe {
        super::timer::adapter::locked(|timer, _| {
            super::timer::coffee_bookoo_timer_write_pending(Some(timer))
        })
    })
}

#[cfg(any(target_arch = "xtensa", feature = "scale-host"))]
pub(super) fn start_probe(kind: u32, id: u32, error: i32) -> Option<super::lifecycle::link::View> {
    manager(|owner| {
        // SAFETY: inspect the tare disposition without leaving owner_mux.
        let available = unsafe { super::tare::adapter::locked(|tare| !tare.busy()) };
        owner.probe_start(kind, id, available, error)
    })
}

#[cfg(any(target_arch = "xtensa", feature = "scale-host"))]
pub(super) fn timer_turn(turn: &mut crate::snapshots::RadioTurn, write: bool) -> u8 {
    use super::{tare, timer};
    // SAFETY: the manager lock serializes the link, timer and tare. The
    // zero-wait queue send copies two integers and never calls into Rust.
    manager(|owner| unsafe {
        timer::adapter::locked(|timer, queue| {
            tare::adapter::locked(|tare| {
                timer::service(owner, timer, queue, tare, turn, write, |id| {
                    coffee_scale_enqueue_tare_locked(id, true)
                })
            })
        })
    })
}

#[cfg(any(target_arch = "xtensa", feature = "scale-host"))]
pub(super) fn write_error(generation: u32, command: u8, status: i32, now: u64) {
    // SAFETY: receipt is serialized with timer submission and completion.
    manager(|_| unsafe {
        super::timer::adapter::locked(|timer, _| {
            super::timer::receipt(timer, generation, 0, None, command, status, now);
        })
    })
}

#[cfg(any(target_arch = "xtensa", feature = "scale-host"))]
pub(super) fn submit_tare(
    turn: &mut crate::snapshots::RadioTurn,
) -> Option<crate::snapshots::TareView> {
    manager(|owner| {
        let radio = owner.link_view();
        if !radio.ready || !radio.connected || radio.command == 0 {
            return None;
        }
        // SAFETY: the link identity and submission share the manager lock.
        let view = unsafe {
            super::tare::adapter::locked(|tare| tare.submit(turn.link.request_id, turn.now_us))
        }?;
        turn.link.connection = radio.handle;
        turn.link.generation = radio.generation;
        turn.link.value = radio.command;
        turn.payload = view.payload;
        Some(view)
    })
}

#[cfg(any(target_arch = "xtensa", feature = "scale-host"))]
pub(super) fn timer_expired(now: u64) -> bool {
    // SAFETY: timer access is serialized by the same manager lock.
    manager(|_| unsafe {
        super::timer::adapter::locked(|timer, _| {
            super::timer::coffee_bookoo_timer_expire(Some(timer), now)
        })
    })
}

#[cfg(any(target_arch = "xtensa", feature = "scale-host"))]
pub(super) fn overrun(status: i32) -> bool {
    manager(|owner| {
        if !owner.losses.take_overrun() {
            return false;
        }
        // SAFETY: timer and probe share the manager lock. Preserve the
        // detached loss interval for the recorder on the next turn.
        unsafe { super::timer::adapter::locked(|timer, _| owner.overrun(timer, status)) };
        true
    })
}
