//! Synchronous telemetry boundary. The owner sees only the payload selected
//! by the command. Input views expire before the next queue receive.
use super::*;
use core::ffi::c_void;
include!(concat!(env!("OUT_DIR"), "/recorder_commands.rs"));

#[cfg(not(target_arch = "xtensa"))]
type Emit = unsafe extern "C" fn(*mut c_void, &mut ShotEvent, &mut u32) -> bool;
#[cfg(not(target_arch = "xtensa"))]
type Make = unsafe extern "C" fn(*mut c_void, u64, &mut Start) -> bool;

#[cfg(target_arch = "xtensa")]
unsafe extern "C" {
    fn recorder_emit_event(
        context: *mut c_void,
        event: &mut ShotEvent,
        generation: &mut u32,
    ) -> bool;
    fn recorder_make_start(context: *mut c_void, at_us: u64, start: &mut Start) -> bool;
}

pub(super) struct Port {
    #[cfg(not(target_arch = "xtensa"))]
    emit: Option<Emit>,
    #[cfg(not(target_arch = "xtensa"))]
    make_start: Option<Make>,
    #[cfg(not(target_arch = "xtensa"))]
    emit_context: *mut c_void,
    #[cfg(not(target_arch = "xtensa"))]
    start_context: *mut c_void,
}

impl Port {
    pub(super) fn available(&self) -> bool {
        #[cfg(not(target_arch = "xtensa"))]
        {
            self.emit.is_some()
        }
        #[cfg(target_arch = "xtensa")]
        {
            true
        }
    }
    #[inline(never)]
    pub(super) fn emit(&self, event: &mut ShotEvent) -> bool {
        let mut generation = 0;
        // The queue copies one complete message. No pointer is retained.
        #[cfg(not(target_arch = "xtensa"))]
        {
            self.emit
                .is_some_and(|emit| unsafe { emit(self.emit_context, event, &mut generation) })
        }
        #[cfg(target_arch = "xtensa")]
        {
            unsafe { recorder_emit_event(core::ptr::null_mut(), event, &mut generation) }
        }
    }
    #[inline(never)]
    pub(super) fn start(&self, at_us: u64, start: &mut Start) -> bool {
        #[cfg(not(target_arch = "xtensa"))]
        {
            self.make_start
                .is_some_and(|make| unsafe { make(self.start_context, at_us, start) })
        }
        #[cfg(target_arch = "xtensa")]
        {
            unsafe { recorder_make_start(core::ptr::null_mut(), at_us, start) }
        }
    }
}

// Only simulations replace the platform. Production has two fixed imports.
#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
extern "C" fn coffee_record_configure(
    owner: &mut Recorder,
    emit: Option<Emit>,
    emit_context: *mut c_void,
    make_start: Option<Make>,
    start_context: *mut c_void,
) {
    owner.writer.port = Port {
        emit,
        emit_context,
        make_start,
        start_context,
    };
}

const _: () = {
    assert!(align_of::<Recorder>() <= 8);
    assert!(size_of::<Recorder>() <= STORAGE_BYTES);
    #[cfg(any(target_arch = "xtensa", feature = "lifecycle-host"))]
    {
        assert!(core::mem::offset_of!(Recording, recorder) == 0);
        assert!(align_of::<Recording>() <= 8);
        assert!(size_of::<Recording>() <= STORAGE_BYTES);
    }
};

// Differential tests can invoke individual recorder operations. This
// dispatcher is absent from both firmware images.
#[cfg(not(target_arch = "xtensa"))]
mod host;

#[unsafe(no_mangle)]
extern "C" fn coffee_shot_start_utc_for_capture(wall: i64, mono: u64, event: u64) -> i64 {
    if wall <= 0 || event > mono || event > i64::MAX as u64 {
        return 0;
    }
    (wall as u64).saturating_sub(mono - event) as i64
}
