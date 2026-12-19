//! The queue owns each successful copy. Only a short data-plane critical
//! section lends the loss ledger. No reference survives the lock.
use crate::{
    inbox::Totals,
    snapshots::{DataPlaneStatus, PressureEvent, ScaleEvent},
};
use core::cell::UnsafeCell;

struct Shared(UnsafeCell<Totals>);
// SAFETY: producers, consumer and status calls hold the same lock.
unsafe impl Sync for Shared {}
static STATE: Shared = Shared(UnsafeCell::new(Totals::EMPTY));

#[cfg(any(
    target_arch = "xtensa",
    feature = "lifecycle-host",
    feature = "delivery-host"
))]
pub(crate) fn admission(_guard: &mut crate::pump::state::Access, sent: bool, depth: u32) {
    // A brew guard already holds the data-plane lock.
    unsafe { &mut *STATE.0.get() }.admission(sent, depth);
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_telemetry_bind_locked(now: u64) {
    unsafe { &mut *STATE.0.get() }.bind(now);
}

// SAFETY: the display snapshot, OTA queue admission and activation all
// hold the data-plane lock. No borrowed data crosses this boundary.
#[unsafe(no_mangle)]
#[inline(never)]
pub(crate) unsafe extern "C" fn coffee_uart_activity_locked() -> u64 {
    unsafe { &*STATE.0.get() }.activity()
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_capture_drops_locked() -> u32 {
    unsafe { &*STATE.0.get() }.captures()
}

#[cfg_attr(
    not(target_arch = "xtensa"),
    unsafe(export_name = "coffee_telemetry_snapshot_locked")
)]
pub(crate) unsafe extern "C" fn snapshot_locked(out: &mut DataPlaneStatus) {
    unsafe { &*STATE.0.get() }.snapshot(out);
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_loss_locked(out: &mut ScaleEvent) -> bool {
    unsafe { &mut *STATE.0.get() }.take_scale(out)
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_pressure_loss_locked(out: &mut PressureEvent) -> bool {
    unsafe { &mut *STATE.0.get() }.take_pressure(out)
}

#[cfg(any(
    target_arch = "xtensa",
    feature = "sensor-host",
    feature = "capture-host"
))]
#[inline(always)]
pub(crate) fn locked(f: impl FnOnce(&mut Totals)) {
    unsafe extern "C" {
        fn coffee_slot_lock(enter: bool);
    }
    unsafe { coffee_slot_lock(true) };
    f(unsafe { &mut *STATE.0.get() });
    unsafe { coffee_slot_lock(false) };
}

#[cfg(any(target_arch = "xtensa", feature = "capture-host"))]
pub(crate) mod uart {
    pub(crate) use super::locked;
    use crate::transport::capture::Record;

    unsafe extern "C" {
        #[link_name = "coffee_slot_clock"]
        pub(crate) safe fn clock() -> u64;
        safe fn coffee_capture_send(record: &Record, sent: &mut bool, depth: &mut u32) -> bool;
    }

    pub(crate) fn send(record: &Record) -> Option<(bool, u32)> {
        let mut sent = false;
        let mut depth = 0;
        coffee_capture_send(record, &mut sent, &mut depth).then_some((sent, depth))
    }

    #[cfg(not(target_arch = "xtensa"))]
    #[unsafe(no_mangle)]
    extern "C" fn coffee_data_plane_capture(record: Option<&Record>) {
        if let Some(record) = record {
            crate::inbox::capture(record);
        }
    }
}

#[cfg(any(target_arch = "xtensa", feature = "sensor-host"))]
pub(crate) mod queue {
    use crate::{
        inbox::submit,
        snapshots::{PressureEvent, ScaleEvent},
    };

    unsafe extern "C" {
        #[link_name = "coffee_sensor_send_scale"]
        pub(crate) safe fn send_scale(event: &ScaleEvent, depth: &mut u32) -> bool;
        #[link_name = "coffee_sensor_send_pressure"]
        pub(crate) safe fn send_pressure(event: &PressureEvent, depth: &mut u32) -> bool;
        #[link_name = "coffee_data_plane_control_owner_wake_for_scale"]
        pub(crate) safe fn wake_scale();
    }

    pub(crate) use super::locked;

    #[unsafe(no_mangle)]
    extern "C" fn coffee_data_plane_scale_event(event: Option<&ScaleEvent>) -> bool {
        event.is_some_and(submit::scale)
    }

    #[unsafe(no_mangle)]
    extern "C" fn coffee_data_plane_pressure_event(event: Option<&PressureEvent>) -> bool {
        event.is_some_and(submit::pressure)
    }
}
