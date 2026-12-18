//! Synchronous reader storage belongs to the calling binding. No Rust
//! frame is live across a VM event hook or a TinyUSB poll.
use crate::{snapshots::UsbBulkReadStats, usb::Reader};
use core::mem::{MaybeUninit, align_of, size_of};

const _: () = assert!(
    size_of::<Reader>() <= size_of::<[u64; 3]>() && align_of::<Reader>() <= align_of::<u64>()
);

#[unsafe(no_mangle)]
extern "C" fn coffee_usb_drain_start(
    storage: &mut MaybeUninit<Reader>,
    started: u64,
    length: u32,
    timeout: u32,
    update: bool,
) {
    storage.write(Reader::new(started, length, timeout, update));
}

#[unsafe(no_mangle)]
extern "C" fn coffee_usb_drain_read(
    reader: &mut Reader,
    count: u32,
    now: u64,
    stats: Option<&mut UsbBulkReadStats>,
    received: &mut u32,
) -> u8 {
    let action = reader.read(count, now, stats);
    *received = reader.received();
    action
}
