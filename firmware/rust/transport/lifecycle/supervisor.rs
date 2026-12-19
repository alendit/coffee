//! Run both UARTs as a unit. The sole mutable lifecycle lives here, even
//! during a failed join or rollback. Consumers only receive a published view.
use super::*;

pub(super) struct Board<'a> {
    pair: &'a startup::Pair,
    ports: [core::cell::Cell<port::Port>; 2],
    #[cfg(not(target_arch = "xtensa"))]
    direct: bool,
    #[cfg(not(target_arch = "xtensa"))]
    service: extern "C" fn(u8, u32, u32, Option<&Lifecycle>) -> i32,
}
#[cfg(any(target_arch = "xtensa", feature = "workspace-host"))]
unsafe extern "C" {
    fn coffee_uart_supervisor_io(
        op: u8,
        port: u32,
        timeout_ms: u32,
        view: Option<&Lifecycle>,
    ) -> i32;
}

impl Board<'_> {
    pub(super) fn io(&self, op: u8, port: u32, ms: u32, view: Option<&Lifecycle>) -> i32 {
        #[cfg(not(target_arch = "xtensa"))]
        {
            (self.service)(op, port, ms, view)
        }
        #[cfg(target_arch = "xtensa")]
        // This is the single supervisor. The adapter only borrows a
        // snapshot while copying it into the publication slot.
        unsafe {
            coffee_uart_supervisor_io(op, port, ms, view)
        }
    }
    fn publish(&self, view: &Lifecycle) {
        self.io(PUBLISH, 0, 0, Some(view));
    }
    fn perform(&self, op: u8) -> i32 {
        self.command(op, 0, 0)
    }
}

impl Driver for Board<'_> {
    fn command(&self, op: u8, port: u32, ms: u32) -> i32 {
        // The reference trace injects complete port outcomes. Production
        // and the host driver witness both exercise individual operations.
        #[cfg(not(target_arch = "xtensa"))]
        if self.direct {
            return self.io(op, port, ms, None);
        }
        if op == RESERVE {
            return if self.pair.take() { OK } else { BUSY };
        }
        if op == RELEASE {
            self.pair.park();
            return OK;
        }
        if matches!(op, INSTALL_PORT | DELETE_PORT | CREATE_WORKER) {
            let Some(slot) = self.ports.get(port as usize) else {
                return -1;
            };
            let mut state = slot.get();
            let result = state.service(self, op, port);
            slot.set(state);
            return result;
        }
        self.io(op, port, ms, None)
    }
}

struct Supervisor<'a> {
    board: Board<'a>,
    state: Lifecycle,
}

impl<'a> Supervisor<'a> {
    fn latch_pending(&mut self) {
        let fault = self.board.perform(FAULT_CODE);
        if fault != OK && !self.state.fault_latched {
            self.state.fault(fault);
        }
    }

    fn settle(&mut self) {
        self.state.state = if self.state.fault_latched {
            FAULT
        } else {
            STOPPING
        };
        self.board.publish(&self.state);
        loop {
            self.latch_pending();
            let result = self.state.stop(&self.board, WORKER_MS, DRAIN_MS);
            self.latch_pending();
            if matches!(result, WORKER_STOP | DRIVER_DELETE) && !self.state.fault_latched {
                self.state.fault(result);
            }
            self.board.publish(&self.state);
            if !self.state.held() {
                break;
            }
            self.board.command(RETRY_CLEANUP, 0, 100);
        }
    }

    fn run(&mut self) {
        self.board.perform(RESET);
        self.board.publish(&self.state.starting_view());
        let result = self.state.start(&self.board);
        self.board.publish(&self.state);
        if result == OK {
            self.board.perform(COMMIT);
            let fault_event = self.board.perform(WAIT_OWNER);
            let fault = self.board.perform(FAULT_CODE);
            if fault != OK || fault_event != 0 {
                self.state.fault(if fault == OK { TX_IO } else { fault });
                self.board.publish(&self.state);
            }
            self.board.perform(STOP_WORKERS);
            self.settle();
        } else if self.state.held() {
            self.state
                .fault(if (BUSY..=INVALID_WRITE).contains(&result) {
                    result
                } else {
                    DRIVER_DELETE
                });
            self.board.publish(&self.state);
            self.settle();
        }
        self.board.publish(&self.state);
    }

    fn supervise(board: Board<'a>) {
        let mut owner = Self {
            board,
            state: Lifecycle::new(),
        };
        loop {
            owner.run();
            if owner.board.command(WAIT_RETRY, 0, 5000) == 0 {
                break;
            }
        }
    }
}

#[cfg(all(not(target_arch = "xtensa"), feature = "workspace-host"))]
extern "C" fn board_service(op: u8, port: u32, ms: u32, view: Option<&Lifecycle>) -> i32 {
    unsafe { coffee_uart_supervisor_io(op, port, ms, view) }
}

#[cfg(any(target_arch = "xtensa", feature = "workspace-host"))]
#[unsafe(no_mangle)]
pub extern "C" fn coffee_uart_supervisor_task(_: Context) {
    Supervisor::supervise(Board {
        pair: &startup::boot::PAIR,
        #[cfg(not(target_arch = "xtensa"))]
        service: board_service,
        #[cfg(not(target_arch = "xtensa"))]
        direct: false,
        ports: Default::default(),
    });
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub extern "C" fn coffee_test_uart_supervisor(
    service: extern "C" fn(u8, u32, u32, Option<&Lifecycle>) -> i32,
) {
    Supervisor::supervise(Board {
        pair: &startup::Pair::preclaimed(),
        service,
        ports: Default::default(),
        direct: true,
    });
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub extern "C" fn coffee_test_uart_supervisor_ports(
    service: extern "C" fn(u8, u32, u32, Option<&Lifecycle>) -> i32,
) {
    Supervisor::supervise(Board {
        pair: &startup::Pair::preclaimed(),
        service,
        ports: Default::default(),
        direct: false,
    });
}
