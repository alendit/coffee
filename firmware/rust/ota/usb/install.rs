//! Provision only an absent authority from the installed, confirmed image.
//! Selection rechecks the exact staged generation after queue delivery.
#![forbid(unsafe_code)]
use super::{Authority, GOOD, Id, MAX_IMAGE, READY, Slot, valid_id};
use crate::ota::update::{SLOT_ACTIVATE, SLOT_PROVISION, Update};
use crate::snapshots::UpdateRequest as Request;

impl Authority {
    pub(in crate::ota) const EMPTY: Self = Self {
        magic: [0; 8],
        version: [0; 2],
        length: [0; 2],
        generation: [0; 4],
        state: 0,
        good: 0,
        fail_boot: 0,
        reserved: 0,
        slots: [Slot::EMPTY; 2],
        crc: [0; 4],
    };
    pub(super) fn initial(&mut self, size: u32, digest: &Id, release: &Id) -> bool {
        if !(1..=MAX_IMAGE).contains(&size) || !valid_id(digest) || !valid_id(release) {
            return false;
        }
        *self = Self::EMPTY;
        self.slots[0] = Slot {
            size: size.to_le_bytes(),
            digest: *digest,
            release: *release,
        };
        self.advance(GOOD)
    }
    pub(super) fn candidate(
        &self,
        generation: u32,
        slot: u8,
        size: u32,
        digest: &Id,
        release: &Id,
    ) -> bool {
        self.state == READY
            && self.generation() == generation
            && slot == (self.good ^ 1)
            && self.slots[self.alternate()].matches(size, digest, release)
            && self.valid()
    }
    #[cfg(any(feature = "queue-host", target_arch = "xtensa"))]
    pub(in crate::ota) fn activation(&self, req: &mut Request) -> bool {
        if self.good > 1 {
            return false;
        }
        let slot = self.alternate();
        let image = &self.slots[slot];
        req.kind = SLOT_ACTIVATE;
        req.poc_target_slot = slot as u8;
        req.expected_generation = self.generation();
        req.size_bytes = u32::from_le_bytes(image.size);
        req.sha256 = image.digest;
        req.release_id = image.release;
        crate::ota::record::valid_id(&req.sha256) && crate::ota::record::valid_id(&req.release_id)
    }
    fn matches_request(&self, req: &Request) -> bool {
        self.candidate(
            req.expected_generation,
            req.poc_target_slot,
            req.size_bytes,
            &req.sha256,
            &req.release_id,
        )
    }
    #[cfg(any(target_arch = "xtensa", feature = "update-host"))]
    pub(super) fn bootable(&self, embedded: &Id) -> bool {
        self.state == READY && embedded == &self.slots[self.good_index()].release && self.valid()
    }
}
impl Slot {
    fn matches(&self, size: u32, digest: &Id, release: &Id) -> bool {
        size.to_le_bytes() == self.size && *digest == self.digest && *release == self.release
    }
}
impl Update {
    pub(in crate::ota) fn reserve_control(&mut self, req: &Request) -> bool {
        let present = self.slots.present();
        if self.busy() || self.usb.storage() || self.usb.pending() || req.machine_off == 0 {
            return false;
        }
        match req.kind {
            SLOT_PROVISION
                if (self.slots.absent() || present.is_some())
                    && (1..=MAX_IMAGE).contains(&req.size_bytes)
                    && valid_id(&req.sha256)
                    && valid_id(&req.release_id) => {}
            SLOT_ACTIVATE if present.is_some_and(|r| r.matches_request(req)) => {}
            _ => return false,
        }
        self.usb.control(true)
    }
}

#[cfg(any(feature = "update-host", target_arch = "xtensa"))]
mod storage {
    use super::*;
    use crate::ota::{
        update_adapter::slot::{self as io, Block, File, Hash, Main, Storage, locked},
        usb::worker::{Result, hex},
    };

    const COPY_BYTES: u32 = 16 * 1024;
    const YIELD_BYTES: u32 = 64 * 1024;

    pub(in crate::ota) fn run(
        req: &Request,
        mounted: bool,
        scratch: &mut io::Scratch,
        journal_open: bool,
    ) {
        let activation = req.kind == SLOT_ACTIVATE;
        let result = if journal_open {
            Err(c"OTA storage is busy")
        } else if activation {
            io::operation(c"usb-poc-activate", true);
            activate(req, mounted, scratch)
        } else {
            io::operation(c"usb-poc-provision", true);
            provision(req, mounted, scratch)
        };
        locked(|s| s.usb.control(false));
        io::publish_job(req.job_id, if result.is_ok() { 2 } else { 3 }, result.err());
        if activation && result.is_ok() {
            io::restart(100);
        }
    }

    #[inline(never)]
    fn provision(req: &Request, mounted: bool, scratch: &mut io::Scratch) -> Result {
        if !mounted {
            return Err(c"SD storage is unavailable");
        }
        if let Some(record) = scratch.current() {
            if record.valid()
                && record.slots[record.good_index()].matches(
                    req.size_bytes,
                    &req.sha256,
                    &req.release_id,
                )
            {
                return Ok(());
            }
        }
        if !io::absent() {
            return Err(c"USB OTA POC is already provisioned or unavailable");
        }
        let _storage = Storage::reserve().ok_or(c"OTA storage is busy")?;
        let running = Main::confirmed(&req.release_id)
            .ok_or(c"provisioning requires the confirmed matching main image")?;
        copy(&running, req)?;
        let record = scratch.clear();
        if !record.initial(req.size_bytes, &req.sha256, &req.release_id) || !io::persist(record) {
            return Err(c"USB OTA POC provision record commit failed");
        }
        io::publish(record);
        Ok(())
    }

    #[inline(never)]
    fn copy(running: &Main, req: &Request) -> Result {
        let failure = c"running main copy/hash/sync failed";
        let mut block = Block::allocate(COPY_BYTES).ok_or(c"PSRAM copy buffer unavailable")?;
        let mut file = File::open(0).ok_or(c"cannot create USB OTA POC slot 0")?;
        file.unbuffered();
        let mut hash = Hash::begin().ok_or(failure)?;
        let mut offset = 0;
        let mut next = YIELD_BYTES;
        while offset < req.size_bytes {
            let count = (req.size_bytes - offset).min(COPY_BYTES);
            if !running.read(&mut block, offset, count)
                || !file.write(&block, count)
                || !hash.update(&block, count)
            {
                return Err(failure);
            }
            offset += count;
            if offset >= next {
                io::yield_storage();
                next = offset + YIELD_BYTES;
            }
        }
        if hex(&hash.finish().ok_or(failure)?) != req.sha256 || !file.sync() || !file.close() {
            return Err(failure);
        }
        Ok(())
    }

    #[inline(never)]
    fn activate(req: &Request, mounted: bool, scratch: &mut io::Scratch) -> Result {
        let stale = c"USB OTA POC is not ready for activation";
        if !mounted || req.machine_off == 0 || locked(|s| s.busy() || s.usb.storage()) {
            return Err(stale);
        }
        let record = scratch
            .current()
            .filter(|r| r.state == READY)
            .ok_or(stale)?;
        if !record.matches_request(req) {
            return Err(c"dual-slot activation candidate changed");
        }
        if !io::identity().is_some_and(|id| record.bootable(id)) || Main::running().is_none() {
            return Err(c"running image does not match the known-good slot");
        }
        if !io::select_recovery() {
            return Err(c"recovery boot selection failed");
        }
        Ok(())
    }
}
#[cfg(any(feature = "update-host", target_arch = "xtensa"))]
pub(in crate::ota) use storage::run;
