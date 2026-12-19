//! Dual-slot recovery. Validate the entire source size before erasing.
//! Hash only image bytes. Pad just the last flash write to a word.
#![forbid(unsafe_code)]
use super::{Authority, Slot, recover::Storage, recover_adapter::io};
use crate::snapshots::RecoveryProfile;

const _: () = {
    assert!(size_of::<RecoveryProfile>() == 80);
    assert!(core::mem::offset_of!(RecoveryProfile, copy_total_us) == 32);
};

pub(super) struct Recovery<'a> {
    report: &'a mut crate::ota::report::Report,
    block: &'a mut [u8; 16384],
    capacity: u32,
    generation: u32,
}

impl<'a> Recovery<'a> {
    pub(super) fn new(
        report: &'a mut crate::ota::report::Report,
        block: &'a mut [u8; 16384],
        capacity: u32,
        generation: u32,
    ) -> Self {
        Self {
            report,
            block,
            capacity,
            generation,
        }
    }

    #[inline(never)]
    fn transfer(
        &mut self,
        file: &mut io::File,
        image: &Slot,
        report: &mut RecoveryProfile,
    ) -> bool {
        let size = u32::from_le_bytes(image.size);
        let erase = (size + 4095) & !4095;
        let start = io::clock();
        let erased = erase <= self.capacity && io::erase(erase);
        report.erase_us = io::clock().wrapping_sub(start);
        if !erased {
            return false;
        }
        let Some(mut hash) = io::Hash::start() else {
            return false;
        };
        let mut offset = 0;
        const INTERVAL: u32 = 64 * 1024;
        let mut next = INTERVAL;
        while offset < size {
            let count = (size - offset).min(self.block.len() as u32) as usize;
            let Some(data) = self.block.get_mut(..count) else {
                return false;
            };
            let start = io::clock();
            let read = file.read(data);
            report.sd_read_us += io::clock().wrapping_sub(start);
            report.bytes_read += read;
            if read != count as u32 {
                return false;
            }
            let start = io::clock();
            let updated = hash.update(data);
            report.sha_update_us += io::clock().wrapping_sub(start);
            if !updated {
                return false;
            }
            let aligned = (count + 3) & !3;
            let Some(padding) = self.block.get_mut(count..aligned) else {
                return false;
            };
            padding.fill(0xff);
            let Some(chunk) = self.block.get(..aligned) else {
                return false;
            };
            let start = io::clock();
            let written = io::write(offset, chunk);
            report.flash_write_us += io::clock().wrapping_sub(start);
            if !written {
                return false;
            }
            offset += read;
            report.bytes_written += aligned as u32;
            report.chunk_count += 1;
            if offset >= next {
                let start = io::clock();
                io::yield_task();
                report.yield_us += io::clock().wrapping_sub(start);
                report.yield_count += 1;
                next = offset + INTERVAL;
            }
        }
        let Some(digest) = hash.finish() else {
            return false;
        };
        super::hex(&digest) == image.digest
    }
}

impl Storage for Recovery<'_> {
    fn persist(&mut self, next: &Authority) -> bool {
        super::nvs::persist(next)
    }

    #[inline(never)]
    fn copy(&mut self, slot: u8, image: &Slot) -> bool {
        let size = u32::from_le_bytes(image.size);
        if size == 0 || size > self.capacity || io::size(slot) != size {
            return false;
        }
        let Some(mut file) = io::File::open(slot) else {
            return false;
        };
        self.report.phase(if slot == 0 {
            c"usb-poc-copy-slot0"
        } else {
            c"usb-poc-copy-slot1"
        });
        let start = io::clock();
        let mut report = RecoveryProfile {
            version: 1,
            record_bytes: size_of::<RecoveryProfile>() as u16,
            source_generation: self.generation,
            source_slot: slot,
            valid: 1,
            ..RecoveryProfile::EMPTY
        };
        let verified = self.transfer(&mut file, image, &mut report);
        let closed = file.close();
        report.copy_total_us = io::clock().wrapping_sub(start);
        super::nvs::measure(c"rec_copy_us", report.copy_total_us);
        super::nvs::profile(&report);
        if !verified || !closed {
            return false;
        }
        self.report.phase(c"usb-poc-copy-verified");
        true
    }

    fn select(&mut self) -> bool {
        let start = io::clock();
        let selected = io::select();
        super::nvs::measure(c"rec_select_us", io::clock().wrapping_sub(start));
        selected
    }
}
