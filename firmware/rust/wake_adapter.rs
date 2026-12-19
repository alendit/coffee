//! The native client keeps the same wake and wait ABI. The driver
//! samples the phase under the data-plane lock and releases it before
//! signaling or blocking on the semaphore.
#[cfg(any(target_arch = "xtensa", feature = "wake-host"))]
mod native {
    use crate::wake;

    unsafe extern "C" {
        pub(crate) safe fn coffee_wake_ready() -> bool;
        pub(crate) safe fn coffee_wake_phase() -> u8;
        pub(crate) safe fn coffee_wake_give();
        pub(crate) safe fn coffee_wake_take(timeout_ms: i32);
    }

    #[inline(never)]
    #[unsafe(export_name = "coffee_data_plane_control_owner_wake")]
    pub(crate) extern "C" fn control() {
        wake::control();
    }

    #[inline(never)]
    #[unsafe(export_name = "coffee_data_plane_control_owner_wake_ui")]
    pub(crate) extern "C" fn ui() {
        wake::ui();
    }

    #[inline(never)]
    #[unsafe(export_name = "coffee_data_plane_control_owner_wake_for_scale")]
    pub(crate) extern "C" fn scale() {
        wake::scale();
    }

    #[unsafe(no_mangle)]
    extern "C" fn coffee_data_plane_control_owner_wait(timeout_ms: i32) -> u32 {
        wake::wait(timeout_ms)
    }
}

#[cfg(any(target_arch = "xtensa", feature = "wake-host"))]
pub(crate) use native::*;

// Isolated producer tests supply their own notification sink.
#[cfg(not(any(target_arch = "xtensa", feature = "wake-host")))]
unsafe extern "C" {
    #[cfg(any(feature = "brew-host", feature = "lifecycle-host"))]
    #[link_name = "coffee_data_plane_control_owner_wake"]
    pub(crate) safe fn control();
    #[cfg(any(feature = "delivery-host", feature = "screen-host"))]
    #[link_name = "coffee_data_plane_control_owner_wake_ui"]
    pub(crate) safe fn ui();
    #[cfg(feature = "sensor-host")]
    #[link_name = "coffee_data_plane_control_owner_wake_for_scale"]
    pub(crate) safe fn scale();
}
