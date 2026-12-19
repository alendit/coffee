//! One recovery boot, one authority. No main flash operation is admitted
//! before recovery has confirmed itself and released the shared SPI bus.
#![forbid(unsafe_code)]
use super::usb::{authority::Lookup, nvs};
use super::{
    board_adapter,
    recovery_adapter::{self as io, Memory},
    sd_adapter,
    usb::{recover::Outcome, recover_adapter::io::slots},
};
use core::ffi::CStr;

enum Failure {
    Halt(&'static CStr),
    Transaction(i32, Option<&'static CStr>),
}

#[inline(always)]
fn start(memory: &mut Memory, entry: u64) -> Result<(), Failure> {
    use Failure::*;
    io::delay(500);
    memory.report.phase(c"usb-console-ready");
    memory.report.phase(c"recovery-start");
    let (pending, correct) = io::running().ok_or(Halt(c"cannot inspect recovery boot state"))?;
    if pending && !io::confirm() {
        return Err(Halt(c"cannot confirm recovery app before writes"));
    }
    memory.report.phase(c"recovery-confirmed");
    let size = io::layout();
    if size == 0 || !correct {
        return Err(Halt(
            c"partition layout does not contain ota_0 and ota_1 recovery apps",
        ));
    }
    let mut mount = 0;
    board_adapter::prepare(&mut mount, &mut memory.report).map_err(Halt)?;
    match nvs::load(&mut memory.authority) {
        Lookup::Present => {
            let mounted = io::clock();
            nvs::measure(c"rec_entry_us", mounted.wrapping_sub(entry));
            nvs::measure(c"rec_mount_us", mounted.wrapping_sub(mount));
            io::loaded(&memory.authority);
            memory.report.phase(c"usb-poc-recovery-step");
            match slots(
                &mut memory.report,
                &mut memory.authority,
                memory.block.initialized(),
                size,
            ) {
                Outcome::Error => {
                    return Err(Halt(c"USB POC recovery failed; recovery remains selected"));
                }
                Outcome::Reboot => memory.report.phase(c"usb-poc-main-selected"),
                Outcome::Restored => memory.report.phase(c"usb-poc-good-main-selected"),
            }
        }
        // Only a missing NVS record permits inspecting the SD journal.
        Lookup::Absent => {
            let receipt = sd_adapter::execute(
                &mut memory.report,
                &mut memory.work,
                &mut memory.block.0,
                &mut memory.slots,
            )
            .map_err(Halt)?;
            match receipt.code {
                1 | 2 => memory.report.phase(c"main-selected-for-reboot"),
                3 | 4 => return Err(Halt(c"recovery is no longer needed but remains selected")),
                0 => {
                    return Err(Halt(
                        c"main slot is pending verification; unexpected recovery boot",
                    ));
                }
                code => return Err(Transaction(-code, receipt.detail)),
            }
        }
        _ => return Err(Halt(c"USB POC authority is corrupt or unavailable")),
    }
    Ok(())
}

#[inline(always)]
pub(super) fn run(memory: &mut Memory) {
    let entry = io::clock();
    memory.report.startup();
    if !io::console() {
        memory
            .report
            .failure(c"USB Serial/JTAG driver initialization failed");
        return;
    }
    match start(memory, entry) {
        Ok(()) => {
            io::delay(100);
            io::restart();
            return;
        }
        Err(Failure::Halt(why)) => memory.report.failure(why),
        Err(Failure::Transaction(code, detail)) => memory.report.transaction(code, detail),
    }
    io::flush(200);
}
