//! Allocation-free control code shared by the CoreS3 image and host witnesses.
//!
//! The native headers in firmware/native_transport define the C boundary.
//! As in those interfaces, input pointers must denote initialized values,
//! outputs must be writable and exclusive, and buffers must cover the given
//! lengths. No pointer is retained across a call.
#![cfg_attr(not(test), no_std)]
#![deny(unsafe_op_in_unsafe_fn)]

mod brew;
mod control;

#[cfg(not(test))]
#[panic_handler]
fn panic(_: &core::panic::PanicInfo<'_>) -> ! {
    unsafe extern "C" {
        fn abort() -> !;
    }
    // A panic must never unwind into the FreeRTOS owner.
    unsafe { abort() }
}

mod pressure;
mod scale;

fn median3(a: i32, b: i32, c: i32) -> i32 {
    a.min(b).max(a.max(b).min(c))
}

mod transport;
