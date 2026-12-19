//! One task owns both transports on the shared pins. Only commands and
//! detached readings cross the board boundary.
mod dimmer;
mod startup;
mod worker;

use crate::{
    Context,
    pressure::{Acquisition, Event, Io, Status, coffee_pressure_acquisition_step},
    snapshots::{Link, PumpPower, PumpReceipt, PumpTurn},
};
use core::{
    cell::UnsafeCell,
    ffi::c_void,
    mem::MaybeUninit,
    ptr::NonNull,
    sync::atomic::{AtomicBool, Ordering},
};

include!(concat!(env!("OUT_DIR"), "/dimmer_commands.rs"));

type Error = &'static [u8];
type Result<T> = core::result::Result<T, Error>;
const NONE: u8 = 0;
pub(super) const I2C: u8 = 1;
pub(super) const UART: u8 = 2;
const RETRY_US: u64 = 10_000_000;
const PREEMPTED: Error = b"interface_change_preempted";
pub(super) const SET_NO_ACK: Error = b"set_no_ack";

pub(super) fn copy(dst: &mut [u8], src: &[u8]) {
    for (out, byte) in dst.iter_mut().zip(src.iter().chain(core::iter::once(&0))) {
        *out = *byte;
        if *byte == 0 {
            break;
        }
    }
    if let Some(last) = dst.last_mut() {
        *last = 0;
    }
}

#[derive(Default)]
struct Retry {
    failures: u8,
    next: u64,
}

impl Retry {
    fn failed(&mut self, now: u64) {
        self.failures = self.failures.saturating_add(1);
        let shift = self.failures - 1;
        let delay = if shift > 50 {
            u64::MAX
        } else {
            10_000u64 << shift
        };
        self.next = now.saturating_add(delay);
    }
}

type Clock = extern "C" fn() -> u64;
type Uart = extern "C" fn(u8, *const u8, u32) -> i32;
type Selection = extern "C" fn(u8) -> i32;
type Power = extern "C" fn(&mut PumpPower);
type Publish = extern "C" fn(&Link);
type Exchange = extern "C" fn(u8, &mut PumpTurn) -> i32;
type Pressure = extern "C" fn(&Status, Option<&Event>);

#[repr(C)]
pub struct Driver {
    bus: BusDriver,
    start: unsafe extern "C" fn(Context) -> i32,
    receive: unsafe extern "C" fn(Context, *mut u8) -> i32,
    pressure: Pressure,
    clock: Clock,
    uart: Uart,
    selection: Selection,
    power: Power,
    publish: Publish,
    exchange: Exchange,
}

callback!(create, Create, () -> Context);
callback!(attach, Attach, (adc: bool) -> Context);
type Release = extern "C" fn(Context) -> i32;

// Only successful teardown consumes a resource. Normalize the driver's
// status here so this call has a distinct ABI from creating a handle on
// 32-bit platforms. The linked stack walk checks both dispatches.
#[inline(never)]
extern "C" fn release(driver: Release, handle: Context) -> bool {
    driver(handle) == 0
}
callback!(read, Read, (reg: u8, value: *mut u8) -> i32);
callback!(write, Write, (reg: u8, value: u8) -> i32);
callback!(probe, Probe, (address: u16) -> i32);

#[repr(C)]
pub struct BusDriver {
    create: Create,
    attach: Attach,
    remove: Release,
    destroy: Release,
    reset_pins: Release,
    read: Read,
    write: Write,
    probe: Probe,
    invalid_state: i32,
}

// Every successful driver allocation has a single non-copyable token. The
// driver borrows it synchronously. A failed release leaves that token live.
struct Bus(NonNull<c_void>);
struct Dimmer(NonNull<c_void>);
struct Adc(NonNull<c_void>);

enum Port {
    Closed,
    Installed,
    Uart,
    Ready(Bus, Dimmer, Option<Adc>),
    RemovingDimmer(Bus, Dimmer),
    RemovingBus(Bus),
    ResettingPins,
    RemovingAdc(Bus, Dimmer, Adc),
}

struct Pump<'a> {
    driver: &'a Driver,
    io: &'a mut Buffers,
    last_tx: u64,
    startup_retry: u64,
    last_failure: Error,
    retry: Retry,
    running: bool,
    port: Port,
}

impl Pump<'_> {
    fn close(&mut self) -> bool {
        use Port::*;
        let d = &self.driver.bus;
        // Leave Ready *before* tearing down. Each successful transition drops
        // exactly the handle the driver consumed. Retry from the first failure.
        loop {
            let (next, failed) = match core::mem::replace(&mut self.port, Closed) {
                Closed => return true,
                Installed | Uart => {
                    let _ = self.uart(FLUSH, &[], 0);
                    if self.uart(DELETE, &[], 0) != 0 {
                        (ResettingPins, false)
                    } else {
                        // Never issue a transfer on a partially removed port.
                        (Installed, true)
                    }
                }
                Ready(b, m, Some(a)) => (RemovingAdc(b, m, a), false),
                Ready(b, m, None) => (RemovingDimmer(b, m), false),
                RemovingAdc(b, m, a) => {
                    if release(d.remove, a.0.as_ptr()) {
                        (RemovingDimmer(b, m), false)
                    } else {
                        (RemovingAdc(b, m, a), true)
                    }
                }
                RemovingDimmer(b, m) => {
                    if release(d.remove, m.0.as_ptr()) {
                        (RemovingBus(b), false)
                    } else {
                        (RemovingDimmer(b, m), true)
                    }
                }
                RemovingBus(b) => {
                    if release(d.destroy, b.0.as_ptr()) {
                        (ResettingPins, false)
                    } else {
                        (RemovingBus(b), true)
                    }
                }
                ResettingPins => {
                    if release(d.reset_pins, core::ptr::null_mut()) {
                        (Closed, false)
                    } else {
                        (ResettingPins, true)
                    }
                }
            };
            self.port = next;
            if failed {
                return false;
            }
        }
    }

    fn open(&mut self) -> bool {
        if matches!(self.port, Port::Ready(..)) {
            return true;
        }
        if !self.close() {
            return false;
        }
        let d = &self.driver.bus;
        let Some(bus) = NonNull::new(create(d.create, core::ptr::null_mut())).map(Bus) else {
            return false;
        };
        let Some(dimmer) = NonNull::new(attach(d.attach, bus.0.as_ptr(), false)).map(Dimmer) else {
            self.port = Port::RemovingBus(bus);
            self.close();
            return false;
        };
        // A missing ADC is a pressure fault, not a dimmer startup failure.
        let adc = NonNull::new(attach(d.attach, bus.0.as_ptr(), true)).map(Adc);
        self.io.pressure.attached();
        self.port = Port::Ready(bus, dimmer, adc);
        true
    }
}

#[inline(never)]
extern "C" fn clock(f: Clock) -> u64 {
    f()
}
#[inline(never)]
extern "C" fn serial(f: Uart, op: u8, data: *const u8, arg: u32) -> i32 {
    f(op, data, arg)
}
#[inline(never)]
extern "C" fn selection(f: Selection, mode: u8) -> i32 {
    f(mode)
}
#[inline(never)]
extern "C" fn power(f: Power, sample: &mut PumpPower) {
    f(sample)
}
#[inline(never)]
extern "C" fn publish(f: Publish, link: &Link) {
    f(link)
}
#[inline(never)]
extern "C" fn exchange(f: Exchange, op: u8, turn: &mut PumpTurn) -> i32 {
    f(op, turn)
}
#[inline(never)]
extern "C" fn pressure(f: Pressure, status: &Status, event: Option<&Event>) {
    f(status, event)
}

struct Buffers {
    turn: PumpTurn,
    link: Link,
    last_shot: [u8; PumpTurn::EMPTY.shot_id.len()],
    pressure: Acquisition,
    status: MaybeUninit<Status>,
    event: MaybeUninit<Event>,
}

// Borrow the buffers for the task lifetime, including all transfer waits.
// SAFETY: ACTIVE is acquired before initialization. No reference is kept by
// the driver. Only a host adapter can finish and release the slot.
struct Slot(UnsafeCell<MaybeUninit<Buffers>>);
unsafe impl Sync for Slot {}
static ACTIVE: AtomicBool = AtomicBool::new(false);
static SLOT: Slot = Slot(UnsafeCell::new(MaybeUninit::uninit()));

#[unsafe(no_mangle)]
pub extern "C" fn coffee_pump_task(driver: &Driver) {
    if ACTIVE.swap(true, Ordering::Acquire) {
        return;
    }
    // SAFETY: the single owner has exclusive use of this storage.
    let slot = unsafe { &mut *SLOT.0.get() };
    let io = slot.write(Buffers {
        link: Link::EMPTY,
        turn: PumpTurn::EMPTY,
        last_shot: [0; PumpTurn::EMPTY.shot_id.len()],
        pressure: Acquisition::new(),
        status: MaybeUninit::uninit(),
        event: MaybeUninit::uninit(),
    });
    let mut pump = Pump {
        driver,
        io,
        port: Port::Closed,
        last_tx: 0,
        startup_retry: 0,
        last_failure: b"",
        retry: Retry::default(),
        running: true,
    };
    pump.run();
    #[cfg(not(target_arch = "xtensa"))]
    if pump.close() {
        ACTIVE.store(false, Ordering::Release);
    }
}

impl Pump<'_> {
    fn now(&self) -> u64 {
        clock(self.driver.clock)
    }

    fn send(&mut self, op: u8) -> i32 {
        #[cfg(any(target_arch = "xtensa", feature = "pump-host"))]
        {
            use super::state::capture_adapter as capture;
            let turn = &self.io.turn;
            match op {
                RESERVE => return i32::from(capture::reserve(&turn.shot_id)),
                DEBUG | CANCEL => {
                    capture::complete(&turn.shot_id, (op == DEBUG).then_some(&turn.receipt));
                    return 0;
                }
                _ => {}
            }
        }
        match op {
            #[cfg(any(target_arch = "xtensa", feature = "record-host", feature = "pump-host"))]
            STARTUP_GATE | SWITCH_GATE => {
                return i32::from(super::state::Access::prime_safe(op == STARTUP_GATE, || {
                    self.now()
                }));
            }
            #[cfg(any(target_arch = "xtensa", feature = "record-host", feature = "pump-host"))]
            TARGET | ACK | FAILED | TAKE | CURRENT | ISSUE | COMMITTED | FINISH | CANCELLED
            | AVAILABLE | STARTUP => {
                return super::state::Access::receipt(op, &mut self.io.turn);
            }
            CLAIM => self.io.turn.timeout_us = 1_000_000,
            START => self.io.turn.timeout_us = 3_000_000,
            _ => {}
        }
        exchange(self.driver.exchange, op, &mut self.io.turn)
    }

    fn publish(&self) {
        publish(self.driver.publish, &self.io.link);
    }

    fn sample(&mut self) {
        let io = match &mut self.port {
            Port::Ready(_, _, Some(adc)) => Some(Io {
                context: adc.0.as_ptr(),
                start: Some(self.driver.start),
                read: Some(self.driver.receive),
            }),
            _ => None,
        };
        let now = self.now();
        let available = self.i2c();
        let b = &mut self.io;
        let emitted = coffee_pressure_acquisition_step(
            Some(&mut b.pressure),
            io.as_ref(),
            available,
            now,
            Some(&mut b.event),
            Some(&mut b.status),
        );
        // SAFETY: all three required outputs are supplied. Acquisition
        // initializes both records on every such call.
        unsafe {
            pressure(
                self.driver.pressure,
                b.status.assume_init_ref(),
                emitted.then(|| b.event.assume_init_ref()),
            );
        }
    }

    fn i2c(&self) -> bool {
        matches!(self.port, Port::Ready(..))
    }
    fn ready(&self) -> bool {
        self.i2c() || matches!(self.port, Port::Uart)
    }
    fn uart(&self, op: u8, data: &[u8], arg: u32) -> i32 {
        serial(self.driver.uart, op, data.as_ptr(), arg)
    }

    fn begin(&mut self, mode: u8) -> bool {
        if mode == I2C {
            return self.open();
        }
        if matches!(self.port, Port::Uart) {
            return true;
        }
        if mode != UART || !self.close() || self.uart(INSTALL, &[], 0) == 0 {
            return false;
        }
        self.port = Port::Installed;
        if self.uart(ROUTE, &[], 0) == 0 {
            self.close();
            return false;
        }
        self.port = Port::Uart;
        true
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn lost_acks_back_off_without_wrapping_the_clock() {
        let mut retry = Retry::default();
        for delay in [10_000, 20_000, 40_000, 80_000, 160_000, 320_000, 640_000] {
            let at = retry.next;
            retry.failed(at);
            assert_eq!(retry.next - at, delay);
        }
        retry.failed(u64::MAX - 1);
        assert_eq!(retry.next, u64::MAX);
        for _ in 0..300 {
            retry.failed(1);
        }
        assert_eq!(retry.next, u64::MAX);
    }
}
