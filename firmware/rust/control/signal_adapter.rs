//! Short control-core loans. The platform owns the mutex, UART queue,
//! monotonic clock and wakeup. A reference cannot escape the closure.
use super::Core;
use core::ffi::c_void;
unsafe extern "C" {
    fn coffee_signal_take() -> *mut c_void;
    fn coffee_signal_give(publish: bool);
    #[link_name = "coffee_signal_begin"]
    pub(super) safe fn reserve(mask: u8) -> bool;
    #[link_name = "coffee_signal_settle"]
    pub(super) safe fn settle(mask: u8) -> bool;
    #[link_name = "coffee_signal_end"]
    pub(super) safe fn finish(mask: u8) -> bool;
    #[link_name = "coffee_brew_tick"]
    pub(super) safe fn now() -> u64;
    #[link_name = "coffee_data_plane_pump_strength_startup_notify"]
    pub(super) safe fn notify();
    #[link_name = "coffee_brew_runtime_epoch"]
    pub(super) safe fn epoch() -> u32;
}

pub(super) fn locked<T>(publish: bool, action: impl FnOnce(&mut Core) -> T) -> Option<T> {
    // SAFETY: take returns the unique live core only on success. Its
    // borrow ends before give publishes the mask and releases the lock.
    let core = unsafe { coffee_signal_take().cast::<Core>().as_mut() }?;
    let result = action(core);
    unsafe { coffee_signal_give(publish) };
    Some(result)
}

// A standalone host witness drives individual operations between simulated
// lock acquisitions. The firmware calls the typed owner directly.
#[cfg(all(
    feature = "signal-host",
    not(any(
        target_arch = "xtensa",
        feature = "brew-host",
        feature = "machine-host"
    ))
))]
mod witness {
    use super::super::{brew, copy_id, name};
    macro_rules! invoke {
        ($entry:ident,$method:ident $(,$arg:ident:$ty:ty)*) => {
            #[unsafe(no_mangle)]
            unsafe extern "C" fn $entry(id:*const u8,$($arg:$ty),*) -> bool {
                let Some(bytes)=(unsafe{name(id,64)}) else {return false;};
                let mut session=[0;64];
                copy_id(&mut session,bytes);
                brew::$method(&session,$($arg),*)
            }
        };
    }
    invoke!(coffee_uart_brew_claim,claim,owner:u32,epoch:u32);
    invoke!(coffee_uart_brew_program,program,owner:u32,epoch:u32,origin:u64,period:u32,on:u32);
    invoke!(coffee_uart_brew_session_valid, session_valid);
    invoke!(coffee_uart_brew_session_renew,session_renew,epoch:u32);
    invoke!(coffee_uart_brew_renew,renew,owner:u32,epoch:u32);
    invoke!(coffee_uart_brew_button_claim,button_claim,epoch:u32);
    invoke!(coffee_uart_brew_button_suppress,button_suppress,epoch:u32);
    invoke!(coffee_uart_brew_button_renew,button_renew,epoch:u32);
    invoke!(coffee_uart_brew_output_claim,output_claim,epoch:u32);
    invoke!(coffee_uart_brew_output_program,output_program,epoch:u32,pump:bool,valve:bool);
    invoke!(coffee_uart_brew_output_renew,output_renew,epoch:u32);
    invoke!(coffee_uart_brew_cleaning_handoff,cleaning_handoff,epoch:u32);

    #[unsafe(no_mangle)]
    unsafe extern "C" fn coffee_uart_brew_release(id: *const u8, owner: u32) {
        let Some(bytes) = (unsafe { name(id, 64) }) else {
            return;
        };
        let mut session = [0; 64];
        copy_id(&mut session, bytes);
        match owner {
            crate::snapshots::BREW_BUTTON_OWNER_ID => brew::button_release(&session),
            crate::snapshots::BREW_OUTPUT_OWNER_ID => brew::output_release(&session),
            _ => brew::release(&session, owner),
        }
    }
}
