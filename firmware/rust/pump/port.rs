//! Exclusive owner of Port A. The FreeRTOS task lends its state to the worker
//! for the task lifetime. No handle is published with the link snapshot.
use crate::{
    Context,
    pressure::{Acquisition, Event, Io, Status, coffee_pressure_acquisition_step},
};
use core::{ffi::c_void, mem::MaybeUninit, ptr::NonNull};

callback!(worker, Worker, () -> ());
callback!(create, Create, () -> Context);
callback!(attach, Attach, (adc: bool) -> Context);
callback!(release, Release, () -> bool);
callback!(read, Read, (reg: u8, value: *mut u8) -> i32);
callback!(write, Write, (reg: u8, value: u8) -> i32);
callback!(probe, Probe, (address: u16) -> i32);

#[repr(C)]
pub struct Driver {
    run: Worker,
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
    Ready(Bus, Dimmer, Option<Adc>),
    RemovingDimmer(Bus, Dimmer),
    RemovingBus(Bus),
    ResettingPins,
    RemovingAdc(Bus, Dimmer, Adc),
}

pub struct Pump {
    driver: &'static Driver,
    port: Port,
    pressure: Acquisition,
}

impl Pump {
    fn close(&mut self) -> bool {
        use Port::*;
        let d = self.driver;
        // Leave Ready *before* tearing down. Each successful transition drops
        // exactly the handle the driver consumed. Retry from the first failure.
        loop {
            let (next, failed) = match core::mem::replace(&mut self.port, Closed) {
                Closed => return true,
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
        let d = self.driver;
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
        self.pressure.attached();
        self.port = Port::Ready(bus, dimmer, adc);
        true
    }
}

// FreeRTOS supplies a static adapter table. The callback runs synchronously
// and must neither retain the loan nor reenter an active operation. Production
// runs forever. A host worker can return after draining a finite trace.
#[unsafe(no_mangle)]
pub extern "C" fn coffee_pump_task(driver: &'static Driver) {
    let mut pump = Pump {
        driver,
        port: Port::Closed,
        pressure: Acquisition::new(),
    };
    worker(driver.run, (&raw mut pump).cast());
    pump.close();
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_port_open(pump: &mut Pump) -> bool {
    pump.open()
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_port_close(pump: &mut Pump) -> bool {
    pump.close()
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_port_ready(pump: &Pump) -> bool {
    matches!(pump.port, Port::Ready(..))
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_port_read(pump: &mut Pump, reg: u8, value: *mut u8) -> i32 {
    match &mut pump.port {
        Port::Ready(_, dimmer, _) => read(pump.driver.read, dimmer.0.as_ptr(), reg, value),
        _ => pump.driver.invalid_state,
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_port_write(pump: &mut Pump, reg: u8, value: u8) -> i32 {
    match &mut pump.port {
        Port::Ready(_, dimmer, _) => write(pump.driver.write, dimmer.0.as_ptr(), reg, value),
        _ => pump.driver.invalid_state,
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_port_probe(pump: &mut Pump, address: u16) -> i32 {
    match &mut pump.port {
        Port::Ready(bus, _, _) => probe(pump.driver.probe, bus.0.as_ptr(), address),
        _ => pump.driver.invalid_state,
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_port_wakeup(pump: &Pump) -> u64 {
    if coffee_port_ready(pump) {
        pump.pressure.wakeup()
    } else {
        0
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_port_sample(
    pump: &mut Pump,
    start: unsafe extern "C" fn(Context) -> i32,
    receive: unsafe extern "C" fn(Context, *mut u8) -> i32,
    now: u64,
    event: &mut MaybeUninit<Event>,
    status: &mut MaybeUninit<Status>,
) -> bool {
    let io = match &mut pump.port {
        Port::Ready(_, _, Some(adc)) => Some(Io {
            context: adc.0.as_ptr(),
            start: Some(start),
            read: Some(receive),
        }),
        _ => None,
    };
    let ready = coffee_port_ready(pump);
    coffee_pressure_acquisition_step(
        Some(&mut pump.pressure),
        io.as_ref(),
        ready,
        now,
        Some(event),
        Some(status),
    )
}
