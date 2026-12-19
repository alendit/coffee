//! CoreS3 recovery runs once. Probe both identities and read the complete
//! register set before writing. Leave all unrelated rails untouched.
#![forbid(unsafe_code)]
use super::board_adapter::{self as io, Bus, Device};
use core::ffi::CStr;

type Result<T = ()> = core::result::Result<T, &'static CStr>;

struct Update<'a> {
    chip: &'a Device<'a>,
    register: u8,
    previous: u8,
    desired: u8,
}
impl<'a> Update<'a> {
    fn read(chip: &'a Device<'a>, register: u8, mask: u8, bits: u8) -> Result<Self> {
        let previous = chip.read(register).ok_or(c"SD rail register read failed")?;
        Ok(Self {
            chip,
            register,
            previous,
            desired: (previous & !mask) | bits,
        })
    }
}

#[inline(never)]
fn power(bus: &Bus) -> Result {
    let aw = bus
        .attach(0x58)
        .ok_or(c"CoreS3 AW9523 I2C device setup failed")?;
    let axp = bus
        .attach(0x34)
        .ok_or(c"CoreS3 AXP2101 I2C device setup failed")?;
    if aw.read(0x10).ok_or(c"AW9523 probe I2C failed")? != 0x23 {
        return Err(c"AW9523 identity mismatch");
    }
    if axp.read(0x03).ok_or(c"AXP2101 probe I2C failed")? != 0x4a {
        return Err(c"AXP2101 identity mismatch");
    }
    let changes = [
        // Preload P1.7 high before switching the boost pin to output.
        Update::read(&aw, 0x03, 0x80, 0x80)?,
        Update::read(&aw, 0x05, 0x80, 0)?,
        // Set ALDO4 to 3.3 V before enabling it.
        Update::read(&axp, 0x95, 0x1f, 0x1c)?,
        Update::read(&axp, 0x90, 0x08, 0x08)?,
    ];
    for change in &changes {
        if change.previous != change.desired && !change.chip.write(change.register, change.desired)
        {
            return Err(c"SD rail register write failed");
        }
    }
    for change in &changes {
        if change.chip.read(change.register) != Some(change.desired) {
            return Err(c"SD rail readback mismatch");
        }
    }
    Ok(())
}

pub(super) fn mount(start: &mut u64, report: &mut super::report::Report) -> Result {
    report.phase(c"core-s3-sd-power");
    let bus = Bus::open().ok_or(c"CoreS3 internal I2C bus init failed")?;
    power(&bus)?;
    report.phase(c"core-s3-sd-powered");
    report.phase(c"shared-lcd-cs-idle");
    // LCD and SD share SPI2. A high output latch alone is insufficient.
    // Preload it, enable input and output, then verify the actual pin.
    if !io::latch() || !io::configure() || !io::latch() || !io::released() {
        return Err(c"cannot deassert CoreS3 LCD CS before SD SPI mount");
    }
    report.phase(c"shared-lcd-cs-ready");
    report.phase(c"sd-mount");
    *start = io::clock();
    if !io::mount() {
        return Err(c"SD card is absent or could not be mounted");
    }
    report.phase(c"sd-mounted");
    Ok(())
}
