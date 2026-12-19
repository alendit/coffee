//! A profile allocation can also contain the submitted descriptor.
//! The queue may wake storage and retire that allocation before the
//! producer returns. No Rust borrow crosses the send operation.
use super::Request;
use core::ptr::NonNull;

unsafe extern "C" {
    safe fn coffee_query_available() -> bool;
    fn coffee_query_send(request: *const Request) -> bool;
    fn coffee_slot_free(block: NonNull<u8>);
}

pub(in crate::storage) struct Pending(NonNull<Request>);

impl Pending {
    pub(in crate::storage) fn request(&self) -> &Request {
        unsafe { self.0.as_ref() }
    }

    pub(in crate::storage) fn ready(&self) -> bool {
        coffee_query_available()
    }

    pub(in crate::storage) fn send(mut self, id: u32, time: u64) -> Result<(), Self> {
        let request = unsafe { self.0.as_mut() };
        request.job_id = id;
        request.submitted_at_us = time;
        // SAFETY: FreeRTOS consumes the complete descriptor by value.
        // On refusal the worker never received any pointer.
        if unsafe { coffee_query_send(self.0.as_ptr()) } {
            Ok(())
        } else {
            Err(self)
        }
    }

    pub(in crate::storage) fn release(self) {
        // SAFETY: admission transferred ownership but the send failed.
        unsafe { retire(self.0.as_ptr()) }
    }
}

// The worker owns a separate descriptor. On refusal the binding
// descriptor itself may be part of this allocation. Clear the pointer
// before releasing the block and never read the descriptor afterwards.
pub(super) unsafe fn retire(request: *mut Request) {
    let profile =
        unsafe { core::ptr::replace(&raw mut (*request).recipe.profile, core::ptr::null()) };
    if let Some(block) = NonNull::new(profile.cast_mut().cast()) {
        unsafe { coffee_slot_free(block) }
    }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_data_plane_shot_submit(request: *mut Request) -> u32 {
    NonNull::new(request).map_or(0, |p| Pending(p).submit())
}
