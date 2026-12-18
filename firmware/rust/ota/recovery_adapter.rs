//! One synchronous loan from app_main. The workspace survives until
//! restart, including the failed-boot park. No function retains a borrow.
use super::{
    record::Record,
    recovery,
    sd::{Block, Workspace},
    usb::Authority,
};
use core::{
    ffi::{CStr, c_char},
    mem::MaybeUninit,
    ptr,
};

pub(super) struct Buffer(pub(super) Block);
impl Buffer {
    pub(super) fn initialized(&mut self) -> &mut [u8; 16384] {
        self.0.fill(MaybeUninit::new(0));
        unsafe { &mut *self.0.as_mut_ptr().cast() }
    }
}
pub(super) struct Memory {
    pub(super) authority: Authority,
    pub(super) work: Workspace,
    pub(super) block: Buffer,
    pub(super) slots: MaybeUninit<[Record; 2]>,
}

unsafe extern "C" {
    safe fn coffee_boot_startup();
    safe fn coffee_boot_console() -> bool;
    safe fn coffee_boot_delay(ms: u32);
    fn coffee_boot_running(correct: &mut bool) -> i32;
    safe fn coffee_boot_confirm() -> bool;
    safe fn coffee_boot_layout() -> u32;
    fn coffee_usb_ota_poc_nvs_load(record: &mut Authority) -> i32;
    fn coffee_usb_ota_poc_nvs_diagnostic_write(key: *const c_char, us: u64) -> bool;
    fn coffee_boot_loaded(record: &Authority);
    fn coffee_recover_phase(phase: *const c_char);
    safe fn coffee_recover_clock() -> u64;
    fn coffee_boot_failure(message: *const c_char);
    fn coffee_boot_transaction(code: i32, detail: *const c_char);
    safe fn coffee_boot_flush(ms: u32);
    safe fn coffee_boot_restart();
}

pub(super) fn clock() -> u64 {
    coffee_recover_clock()
}
pub(super) fn startup() {
    coffee_boot_startup()
}
pub(super) fn console() -> bool {
    coffee_boot_console()
}
pub(super) fn delay(ms: u32) {
    coffee_boot_delay(ms)
}
pub(super) fn running() -> Option<(bool, bool)> {
    let mut correct = false;
    match unsafe { coffee_boot_running(&mut correct) } {
        0 => Some((false, correct)),
        1 => Some((true, correct)),
        _ => None,
    }
}
pub(super) fn confirm() -> bool {
    coffee_boot_confirm()
}
pub(super) fn layout() -> u32 {
    coffee_boot_layout()
}
pub(super) fn load(r: &mut Authority) -> i32 {
    unsafe { coffee_usb_ota_poc_nvs_load(r) }
}
pub(super) fn measure(name: &'static CStr, us: u64) {
    unsafe {
        coffee_usb_ota_poc_nvs_diagnostic_write(name.as_ptr(), us);
    }
}
pub(super) fn loaded(r: &Authority) {
    unsafe { coffee_boot_loaded(r) }
}
pub(super) fn phase(name: &'static CStr) {
    unsafe { coffee_recover_phase(name.as_ptr()) }
}
pub(super) fn failure(why: &'static CStr) {
    unsafe { coffee_boot_failure(why.as_ptr()) }
}
pub(super) fn transaction(code: i32, detail: Option<&'static CStr>) {
    unsafe { coffee_boot_transaction(code, detail.map_or(ptr::null(), CStr::as_ptr)) }
}
pub(super) fn flush(ms: u32) {
    coffee_boot_flush(ms)
}
pub(super) fn restart() {
    coffee_boot_restart()
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_recovery_run() {
    static mut MEMORY: Memory = Memory {
        authority: Authority::EMPTY,
        work: Workspace::EMPTY,
        block: Buffer([MaybeUninit::uninit(); 16384]),
        slots: MaybeUninit::uninit(),
    };
    let memory = &raw mut MEMORY;
    recovery::run(unsafe { &mut *memory });
}
