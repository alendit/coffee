//! A directional worker sleeps between UART leases. A lease is available
//! only after both queue members are installed. Completion hands them back
//! to the supervisor before the worker waits for another start.
use crate::snapshots::UartTransfer;
include!(concat!(env!("OUT_DIR"), "/worker_commands.rs"));

#[cfg(target_arch = "xtensa")]
unsafe extern "C" {
    fn coffee_uart_worker_io(direction: u32, op: u8, buffer: &mut UartTransfer) -> i32;
}
#[cfg(not(target_arch = "xtensa"))]
type Service = extern "C" fn(u32, u8, &mut UartTransfer) -> i32;

struct Endpoint {
    direction: u32,
    #[cfg(not(target_arch = "xtensa"))]
    service: Service,
}

struct Lease<'a> {
    endpoint: &'a mut Endpoint,
    transfer: UartTransfer,
}

impl Endpoint {
    #[inline(always)]
    fn io(&self, op: u8, transfer: &mut UartTransfer) -> i32 {
        #[cfg(not(target_arch = "xtensa"))]
        {
            (self.service)(self.direction, op, transfer)
        }
        #[cfg(target_arch = "xtensa")]
        // The adapter uses only this direction's queues and consumes the
        // buffer synchronously. A received item never crosses a release.
        unsafe {
            coffee_uart_worker_io(self.direction, op, transfer)
        }
    }

    fn take(&mut self) -> Option<Lease<'_>> {
        let mut transfer = UartTransfer::EMPTY;
        if self.io(TAKE, &mut transfer) == 0 {
            return None;
        }
        Some(Lease {
            endpoint: self,
            transfer,
        })
    }

    fn work(&mut self) {
        while let Some(mut lease) = self.take() {
            if lease.perform(START) {
                lease.run();
            }
            lease.finish();
        }
    }
}

impl Lease<'_> {
    #[inline(always)]
    fn perform(&mut self, op: u8) -> bool {
        self.endpoint.io(op, &mut self.transfer) != 0
    }

    fn drain(&mut self) {
        while !self.perform(STOP) {
            let count = self.endpoint.io(READ, &mut self.transfer);
            if count == 0 {
                break;
            }
            if count < 0 || count as usize > self.transfer.bytes.len() {
                self.perform(READ_ERROR);
                break;
            }
            self.transfer.length = count as u32;
            if !self.perform(FORWARD) {
                break;
            }
            // Even a continuously busy RX must give queued commands a turn.
            if !self.perform(POLL) {
                self.perform(FAULT);
                break;
            }
        }
    }

    fn run(&mut self) {
        self.perform(SAMPLE);
        while !self.perform(STOP) {
            match u8::try_from(self.endpoint.io(WAIT, &mut self.transfer)).unwrap_or(BAD_MEMBER) {
                IDLE | COMMAND => {}
                DATA => self.drain(),
                OTHER => {
                    self.perform(SAMPLE);
                    continue;
                }
                RX_ERROR => break,
                _ => {
                    self.perform(FAULT);
                    break;
                }
            }
            if !self.perform(SERVICE) {
                break;
            }
            self.perform(SAMPLE);
        }
        self.perform(SAMPLE);
    }

    fn finish(mut self) {
        self.perform(FINISH);
    }
}

#[cfg(target_arch = "xtensa")]
#[unsafe(no_mangle)]
pub extern "C" fn coffee_uart_worker_task(direction: *mut core::ffi::c_void) {
    // IDF passes an integer task argument, never a pointer into the
    // supervisor's stack or a borrowed session descriptor.
    Endpoint {
        direction: direction.addr() as u32,
    }
    .work();
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub extern "C" fn coffee_test_uart_worker(direction: u32, service: Service) {
    Endpoint { direction, service }.work();
}
