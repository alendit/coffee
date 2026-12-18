//! The bus and devices are installed for the lifetime of the recovery
//! image. The sole caller cannot release them or use a device on another bus.
use core::{
    ffi::{CStr, c_char, c_void},
    marker::PhantomData,
    ptr::{self, NonNull},
};
type Handle = NonNull<c_void>;
unsafe extern "C" {
    safe fn coffee_board_bus() -> Option<Handle>;
    fn coffee_board_device(bus: Handle, address: u8) -> Option<Handle>;
    fn coffee_board_read(device: Handle, register: u8, value: &mut u8) -> bool;
    fn coffee_board_write(device: Handle, register: u8, value: u8) -> bool;
    safe fn coffee_board_latch() -> bool;
    safe fn coffee_board_configure() -> bool;
    safe fn coffee_board_released() -> bool;
    fn mount_sd(card: &mut *mut c_void) -> bool;
    fn coffee_recover_phase(name: *const c_char);
    safe fn coffee_recover_clock() -> u64;
}
pub(super) struct Bus(Handle);
pub(super) struct Device<'a>(Handle, PhantomData<&'a Bus>);
impl Bus {
    pub(super) fn open() -> Option<Self> {
        coffee_board_bus().map(Self)
    }
    pub(super) fn attach(&self, address: u8) -> Option<Device<'_>> {
        unsafe { coffee_board_device(self.0, address) }.map(|handle| Device(handle, PhantomData))
    }
}
impl Device<'_> {
    pub(super) fn read(&self, register: u8) -> Option<u8> {
        let mut value = 0;
        unsafe { coffee_board_read(self.0, register, &mut value) }.then_some(value)
    }
    pub(super) fn write(&self, register: u8, value: u8) -> bool {
        unsafe { coffee_board_write(self.0, register, value) }
    }
}
pub(super) fn phase(name: &'static CStr) {
    unsafe { coffee_recover_phase(name.as_ptr()) }
}
pub(super) fn latch() -> bool {
    coffee_board_latch()
}
pub(super) fn configure() -> bool {
    coffee_board_configure()
}
pub(super) fn released() -> bool {
    coffee_board_released()
}
pub(super) fn clock() -> u64 {
    coffee_recover_clock()
}
pub(super) fn mount() -> bool {
    let mut card = ptr::null_mut();
    unsafe { mount_sd(&mut card) }
}
#[cfg_attr(target_arch = "xtensa", unsafe(export_name = "coffee_recovery_mount"))]
#[inline(never)]
pub(super) fn prepare(start: &mut u64) -> Result<(), &'static CStr> {
    super::board::mount(start)
}
#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_recovery_mount(start: &mut u64) -> *const c_char {
    prepare(start).err().map_or(ptr::null(), CStr::as_ptr)
}
