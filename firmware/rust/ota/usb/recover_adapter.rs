//! Only recovery app_main can lend the image workspace. Platform calls
//! are synchronous. Each file and SHA context is closed on every exit.
use super::{
    Authority,
    recover::{self, Outcome},
};
use core::ffi::c_void;

// The differential runner compares the installed update format and
// operation order with the old C ABI. Never link its callbacks on device.
#[cfg(not(target_arch = "xtensa"))]
mod parity {
    use super::super::{Slot, recover::Storage};
    use super::*;
    #[repr(C)]
    struct Ops {
        persist: Option<unsafe extern "C" fn(*mut c_void, &Authority) -> bool>,
        write: Option<unsafe extern "C" fn(*mut c_void, u8, &Slot) -> bool>,
        select: Option<unsafe extern "C" fn(*mut c_void) -> bool>,
    }
    struct Loan<'a>(&'a Ops, *mut c_void);
    impl Storage for Loan<'_> {
        fn persist(&mut self, next: &Authority) -> bool {
            self.0.persist.is_some_and(|f| unsafe { f(self.1, next) })
        }
        fn copy(&mut self, slot: u8, image: &Slot) -> bool {
            self.0
                .write
                .is_some_and(|f| unsafe { f(self.1, slot, image) })
        }
        fn select(&mut self) -> bool {
            self.0.select.is_some_and(|f| unsafe { f(self.1) })
        }
    }

    #[unsafe(no_mangle)]
    unsafe extern "C" fn coffee_usb_ota_poc_recovery_step(
        record: Option<&mut Authority>,
        ops: Option<&Ops>,
        context: *mut c_void,
    ) -> Outcome {
        let (Some(record), Some(ops)) = (record, ops) else {
            return Outcome::Error;
        };
        if ops.persist.is_none() || ops.write.is_none() || ops.select.is_none() {
            return Outcome::Error;
        }
        recover::restore(&mut Loan(ops, context), record)
    }
}

#[cfg(any(feature = "recovery-host", target_arch = "xtensa"))]
pub(in crate::ota) mod io {
    use super::super::flash::Recovery;
    use super::*;
    use crate::snapshots::RecoveryProfile;
    use core::{
        ffi::{CStr, c_char},
        mem::ManuallyDrop,
        ptr::NonNull,
    };
    type Handle = NonNull<c_void>;

    unsafe extern "C" {
        fn coffee_usb_ota_poc_nvs_persist(next: &Authority) -> bool;
        fn coffee_usb_ota_poc_nvs_recovery_profile_write(profile: &RecoveryProfile) -> bool;
        fn coffee_usb_ota_poc_nvs_diagnostic_write(key: *const c_char, us: u64) -> bool;
        safe fn coffee_recover_clock() -> u64;
        safe fn coffee_recover_stat(slot: u8) -> u32;
        safe fn coffee_recover_open(slot: u8) -> Option<Handle>;
        fn coffee_recover_close(file: Handle) -> bool;
        fn coffee_recover_read(file: Handle, bytes: *mut u8, size: u32) -> u32;
        safe fn coffee_recover_erase(bytes: u32) -> bool;
        fn coffee_recover_write(offset: u32, bytes: *const u8, size: u32) -> bool;
        safe fn coffee_recover_hash_start() -> bool;
        fn coffee_recover_hash_update(bytes: *const u8, size: u32) -> bool;
        fn coffee_recover_hash_end(digest: &mut [u8; 32]) -> bool;
        safe fn coffee_recover_hash_free();
        safe fn coffee_recover_select() -> bool;
        safe fn coffee_recovery_yield_image();
    }

    #[inline(never)]
    #[cfg_attr(target_arch = "xtensa", unsafe(export_name = "coffee_recover_slots"))]
    pub(in crate::ota) fn slots(
        report: &mut crate::ota::report::Report,
        record: &mut Authority,
        scratch: &mut [u8; 16384],
        capacity: u32,
    ) -> Outcome {
        let mut recovery = Recovery::new(report, scratch, capacity, record.generation());
        recover::restore(&mut recovery, record)
    }
    #[cfg(not(target_arch = "xtensa"))]
    #[unsafe(no_mangle)]
    unsafe extern "C" fn coffee_recover_slots(
        record: &mut Authority,
        scratch: &mut [u8; 16384],
        capacity: u32,
    ) -> Outcome {
        slots(
            &mut crate::ota::report::Report::new(None),
            record,
            scratch,
            capacity,
        )
    }

    pub(in crate::ota::usb) fn clock() -> u64 {
        coffee_recover_clock()
    }
    pub(in crate::ota::usb) fn save(next: &Authority) -> bool {
        unsafe { coffee_usb_ota_poc_nvs_persist(next) }
    }
    pub(in crate::ota::usb) fn measure(name: &'static CStr, elapsed: u64) {
        unsafe {
            coffee_usb_ota_poc_nvs_diagnostic_write(name.as_ptr(), elapsed);
        }
    }
    pub(in crate::ota::usb) fn profile(report: &RecoveryProfile) {
        unsafe {
            coffee_usb_ota_poc_nvs_recovery_profile_write(report);
        }
    }
    pub(in crate::ota::usb) fn select() -> bool {
        coffee_recover_select()
    }
    pub(in crate::ota::usb) fn size(slot: u8) -> u32 {
        coffee_recover_stat(slot)
    }
    pub(in crate::ota::usb) fn erase(bytes: u32) -> bool {
        coffee_recover_erase(bytes)
    }
    pub(in crate::ota::usb) fn write(offset: u32, bytes: &[u8]) -> bool {
        unsafe { coffee_recover_write(offset, bytes.as_ptr(), bytes.len() as u32) }
    }
    pub(in crate::ota::usb) fn yield_task() {
        coffee_recovery_yield_image()
    }

    pub(in crate::ota::usb) struct File(Handle);
    impl File {
        pub(in crate::ota::usb) fn open(slot: u8) -> Option<Self> {
            coffee_recover_open(slot).map(Self)
        }
        pub(in crate::ota::usb) fn read(&mut self, out: &mut [u8]) -> u32 {
            unsafe { coffee_recover_read(self.0, out.as_mut_ptr(), out.len() as u32) }
        }
        pub(in crate::ota::usb) fn close(self) -> bool {
            let file = ManuallyDrop::new(self);
            unsafe { coffee_recover_close(file.0) }
        }
    }
    impl Drop for File {
        fn drop(&mut self) {
            unsafe {
                coffee_recover_close(self.0);
            }
        }
    }

    pub(in crate::ota::usb) struct Hash(());
    impl Hash {
        pub(in crate::ota::usb) fn start() -> Option<Self> {
            let guard = Self(());
            coffee_recover_hash_start().then_some(guard)
        }
        pub(in crate::ota::usb) fn update(&mut self, bytes: &[u8]) -> bool {
            unsafe { coffee_recover_hash_update(bytes.as_ptr(), bytes.len() as u32) }
        }
        pub(in crate::ota::usb) fn finish(self) -> Option<[u8; 32]> {
            let mut out = [0; 32];
            unsafe { coffee_recover_hash_end(&mut out) }.then_some(out)
        }
    }
    impl Drop for Hash {
        fn drop(&mut self) {
            coffee_recover_hash_free()
        }
    }
}
