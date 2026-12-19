//! Initialization precedes radio startup. Producers and the manager
//! serialize subsequent access with pipeline_mux.
use super::{CAPACITY, FRAME_BYTES, RawFrame, handoff::Handoff};
use core::{cell::UnsafeCell, mem::MaybeUninit};

struct State(UnsafeCell<Handoff>);
// SAFETY: the ring has no external address and no borrow survives unlock.
unsafe impl Sync for State {}
static RING: State = State(UnsafeCell::new(Handoff::NEW));

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_handoff_init() {
    // All fields are fixed-width integers. Clear in place on startup.
    unsafe { RING.0.get().write_bytes(0, 1) };
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_handoff_push(
    bytes: *const u8,
    len: usize,
    received_us: u64,
    generation: u32,
    address_type: u8,
    address: Option<&[u8; 6]>,
) -> bool {
    // Oversized notifications retain their length for malformed reporting.
    let bytes = (!bytes.is_null() && len <= FRAME_BYTES)
        .then(|| unsafe { core::slice::from_raw_parts(bytes, len) });
    unsafe { &mut *RING.0.get() }.push(bytes, len, received_us, generation, address_type, address)
}

#[cfg(any(target_arch = "xtensa", feature = "scale-host"))]
pub(super) fn detach(batch: &mut [RawFrame; CAPACITY]) -> (usize, u32, u64, u64) {
    unsafe extern "C" {
        fn coffee_scale_pipeline_enter();
        fn coffee_scale_pipeline_leave();
    }
    // SAFETY: the manager exclusively owns the initialized batch. take
    // writes whole frames and leaves the rest untouched. The producer
    // cannot access RING until the pipeline lock is released.
    unsafe {
        let slots = core::slice::from_raw_parts_mut(
            batch.as_mut_ptr().cast::<MaybeUninit<RawFrame>>(),
            CAPACITY,
        );
        coffee_scale_pipeline_enter();
        let result = (&mut *RING.0.get()).take(slots);
        coffee_scale_pipeline_leave();
        result
    }
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_scale_handoff_take(
    frames: *mut RawFrame,
    maximum: usize,
    lost: Option<&mut MaybeUninit<u32>>,
    first: Option<&mut MaybeUninit<u64>>,
    last: Option<&mut MaybeUninit<u64>>,
) -> usize {
    if frames.is_null() && maximum != 0 {
        return 0;
    }
    let slots = if maximum == 0 {
        &mut [][..]
    } else {
        // The output may be uninitialized. Only write the detached prefix.
        unsafe {
            core::slice::from_raw_parts_mut(
                frames.cast::<MaybeUninit<RawFrame>>(),
                maximum.min(CAPACITY),
            )
        }
    };
    let (count, total, start, end) = unsafe { &mut *RING.0.get() }.take(slots);
    if let Some(p) = lost {
        p.write(total);
    }
    if let Some(p) = first {
        p.write(start);
    }
    if let Some(p) = last {
        p.write(end);
    }
    count
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn handoff_wraps_without_overwriting_older_notifications() {
        let mut h = super::super::handoff::wrapping_ring();
        for time in 1..=10 {
            let accepted = h.push(None, 0, time, 12, 0, None);
            assert_eq!(accepted, time <= 8);
        }
        let mut frames = [MaybeUninit::uninit(); 8];
        for (start, interval) in [(1, (9, 10)), (5, (0, 0))] {
            let (count, lost, first, last) = h.take(&mut frames[..4]);
            assert_eq!(lost, 2);
            assert_eq!(count, 4);
            for (i, frame) in frames[..count].iter().enumerate() {
                assert_eq!(
                    unsafe { frame.assume_init_ref() }.received_us,
                    start + i as u64
                );
            }
            assert_eq!((first, last), interval);
        }
    }
}
