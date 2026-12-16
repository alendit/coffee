//! The telemetry consumer owns both partial wire frames. Headers and
//! checksums come from the same descriptors as the forwarding owner.
use crate::control::protocol::*;
use crate::snapshots::RxFrame;
include!(concat!(env!("OUT_DIR"), "/rx_commands.rs"));

#[repr(C)]
struct Prefix<const N: usize> {
    times: [u64; N],
    bytes: [u8; N],
    length: u8,
}

#[repr(C)]
pub struct Frames {
    lcc: Prefix<{ FRAMES[0].0.length as usize }>,
    gicar: Prefix<{ FRAMES[1].0.length as usize }>,
}
const _: () = assert!(size_of::<Frames>() == STORAGE_BYTES && align_of::<Frames>() <= 8);

impl<const N: usize> Prefix<N> {
    fn consume<const CHANNEL: usize>(&mut self, input: &[u8], at: u64, out: &mut RxFrame) {
        let wire = &FRAMES[CHANNEL].0;
        for &byte in input {
            out.used += 1;
            if self.length == 0 && byte != wire.header {
                continue;
            }
            let i = usize::from(self.length);
            let Some(slot) = self.bytes.get_mut(i) else {
                self.length = 0;
                out.rejected = 1;
                return;
            };
            *slot = byte;
            self.times[i] = at;
            self.length += 1;
            if usize::from(self.length) < N {
                continue;
            }
            if wire.accepts(&self.bytes) {
                out.first_us = self.times[0];
                for (dst, &src) in out.bytes.iter_mut().zip(&self.bytes) {
                    *dst = src;
                }
                out.ready = 1;
                self.length = 0;
                return;
            }
            // Only discard up to the next possible header. A candidate
            // inside a damaged frame can span the following capture.
            out.rejected = 1;
            let mut copied = 0;
            for i in 1..N {
                if copied == 0 && self.bytes[i] != wire.header {
                    continue;
                }
                // A retained byte moves strictly left into the existing prefix.
                if copied < i {
                    self.bytes[copied] = self.bytes[i];
                    self.times[copied] = self.times[i];
                    copied += 1;
                }
            }
            self.length = copied as u8;
        }
    }
}

fn temperature([hi, lo, flag]: [u8; 3]) -> f32 {
    if hi > 127 || lo > 127 || !matches!(flag, 0 | 127) {
        return f32::NAN;
    }
    let raw = (u16::from(hi) << 8) | u16::from(lo) | if flag == 127 { 128 } else { 0 };
    if !(2..=1018).contains(&raw) {
        return f32::NAN;
    }
    let adc = f64::from(raw);
    unsafe extern "C" {
        fn pow(x: f64, y: f64) -> f64;
        fn log(x: f64) -> f64;
    }
    // Same newlib functions, operation order and double precision as
    // the upstream thermistor calibration.
    let ratio = (1018.15 - adc) / (adc - 1.56789);
    let resistance = 7181.23 * unsafe { pow(ratio, 8000.0 / 8043.0) };
    let scaled = unsafe { log(resistance / 50000.0) };
    (1.0 / (scaled / 4018.0 + 1.0 / 298.15) - 273.15) as f32
}

impl RxFrame {
    fn bit(&self, (offset, mask): (usize, u8)) -> u8 {
        u8::from(self.bytes.get(offset).is_some_and(|x| x & mask != 0))
    }
}

/// # Safety
/// The sole telemetry consumer supplies an exclusive prefix buffer and
/// detached result. A nonempty capture is readable for the supplied length
/// and does not overlap either buffer. No pointer survives the call.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn coffee_telemetry_next(
    frames: &mut Frames,
    out: &mut RxFrame,
    at: u64,
    bytes: *const u8,
    length: usize,
    channel: u8,
) {
    out.used = 0;
    out.ready = 0;
    out.rejected = 0;
    if channel == DISCARD || bytes.is_null() || length > MAX_CHUNK {
        frames.gicar.length = 0;
        frames.lcc.length = 0;
    } else {
        let input = unsafe { core::slice::from_raw_parts(bytes, length) };
        match channel {
            LCC => {
                frames.lcc.consume::<0>(input, at, out);
                if out.ready != 0 {
                    out.heater = out.bit(HEATER);
                    out.pump = out.bit(BREW_PATH_PUMP);
                    out.valve = out.bit(BREW_PATH_VALVE);
                }
            }
            GICAR => {
                frames.gicar.consume::<1>(input, at, out);
                if out.ready != 0 {
                    out.sensor = temperature([out.bytes[8], out.bytes[9], out.bytes[10]]);
                    out.brew = out.bit(BREW_BUTTON);
                    out.steam = out.bit(STEAM_BUTTON);
                    out.water = out.bit(HOT_WATER_BUTTON);
                }
            }
            _ => {}
        }
    }
    out.lcc_prefix = frames.lcc.length;
    out.gicar_prefix = frames.gicar.length;
}
