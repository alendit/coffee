//! Cold-boot hardware.json admission. Only the five schema objects can
//! be opened. Unknown fields, escaped strings and arrays are rejected
//! immediately, without recursing into values or allocating a JSON tree.
use super::{UartConfig, coffee_validate_uart_pair};
use core::mem::MaybeUninit;

const PINS: u64 = (1 << 1)
    | (1 << 2)
    | (1 << 6)
    | (1 << 7)
    | (1 << 8)
    | (1 << 9)
    | (1 << 10)
    | (1 << 17)
    | (1 << 18);
const BASIS: &[u8] = b"Bianca 9600 8N1 inverted RX/TX; unverified for Victoria";

struct Reader<'a>(&'a [u8]);

impl<'a> Reader<'a> {
    fn trim(&mut self) {
        while let [1..=32, rest @ ..] = self.0 {
            self.0 = rest;
        }
    }

    fn take(&mut self, token: &[u8]) -> bool {
        self.trim();
        if let Some(rest) = self.0.strip_prefix(token) {
            self.0 = rest;
            true
        } else {
            false
        }
    }

    // All keys and string values have a fixed ASCII spelling. No accepted
    // spelling contains a backslash or an embedded control character.
    fn text(&mut self) -> Option<&'a [u8]> {
        self.take(b"\"").then_some(())?;
        let n = self.0.iter().position(|&b| b == b'"')?;
        let (token, tail) = self.0.split_at_checked(n)?;
        self.0 = tail.split_first()?.1;
        Some(token)
    }

    fn integer(&mut self) -> Option<i32> {
        self.trim();
        if let [b'0', rest @ ..] = self.0 {
            self.0 = rest;
            // Another digit would fail the required separator check.
            return Some(0);
        }
        let mut number = None;
        while let [digit @ b'0'..=b'9', rest @ ..] = self.0 {
            let previous: i32 = number.unwrap_or(0);
            number = Some(
                previous
                    .checked_mul(10)?
                    .checked_add(i32::from(digit - b'0'))?,
            );
            self.0 = rest;
        }
        number
    }

    fn boolean(&mut self) -> Option<bool> {
        if self.take(b"true") {
            Some(true)
        } else {
            self.take(b"false").then_some(false)
        }
    }

    // Each visitor consumes one known value and returns its schema bit.
    // Count and uniqueness together require all keys, in any order.
    fn object(
        &mut self,
        count: u8,
        mut field: impl FnMut(&mut Self, &[u8]) -> Option<u16>,
    ) -> Option<()> {
        self.take(b"{").then_some(())?;
        let mut seen = 0;
        for i in 0..count {
            if i != 0 && !self.take(b",") {
                return None;
            }
            let key = self.text()?;
            self.take(b":").then_some(())?;
            let bit = field(self, key)?;
            if seen & bit != 0 {
                return None;
            }
            seen |= bit;
        }
        self.take(b"}").then_some(())
    }

    fn uart(&mut self, id: u8, port: &mut UartConfig) -> Option<()> {
        port.id = id;
        self.object(11, |r, key| {
            Some(match key {
                b"kind" if r.text()? == b"uart" => 1,
                b"enabled" if r.boolean()? => 2,
                b"id" if r.integer()? == i32::from(id) => 4,
                b"rx" => {
                    port.rx = r.integer()?;
                    8
                }
                b"tx" => {
                    port.tx = r.integer()?;
                    16
                }
                b"baudrate" => {
                    port.baudrate = r.integer()?;
                    32
                }
                b"bits" => {
                    port.bits = r.integer()?;
                    64
                }
                b"parity" => {
                    port.parity = if r.take(b"null") {
                        -1
                    } else {
                        match r.text()? {
                            b"even" => 0,
                            b"odd" => 1,
                            _ => return None,
                        }
                    };
                    128
                }
                b"stop" => {
                    port.stop = r.integer()?;
                    256
                }
                b"invert_rx" => {
                    port.invert_rx = r.boolean()?;
                    512
                }
                b"invert_tx" => {
                    port.invert_tx = r.boolean()?;
                    1024
                }
                _ => return None,
            })
        })
    }

    fn i2c(&mut self, pins: &mut u64) -> Option<()> {
        self.object(5, |r, key| {
            Some(match key {
                b"kind" if r.text()? == b"i2c" => 1,
                b"enabled" if !r.boolean()? => 2,
                b"frequency" if (10_000..=400_000).contains(&r.integer()?) => 4,
                b"sda" | b"scl" => {
                    let bit = 1u64.checked_shl(r.integer()? as u32)?;
                    if *pins & bit == 0 {
                        return None;
                    }
                    *pins &= !bit;
                    if key == b"sda" { 8 } else { 16 }
                }
                _ => return None,
            })
        })
    }

    fn interfaces(&mut self, ports: &mut [UartConfig; 2], pins: &mut u64) -> Option<()> {
        self.object(3, |r, key| {
            Some(match key {
                b"lcc" => {
                    r.uart(0, &mut ports[0])?;
                    1
                }
                b"gicar" => {
                    r.uart(1, &mut ports[1])?;
                    2
                }
                b"external_i2c" => {
                    r.i2c(pins)?;
                    4
                }
                _ => return None,
            })
        })
    }

    fn profile(&mut self, ports: &mut [UartConfig; 2]) -> Option<()> {
        let mut pins = PINS;
        self.object(5, |r, key| {
            Some(match key {
                b"schema_version" if r.integer()? == 1 => 1,
                b"mode" if r.text()? == b"bench" => 2,
                b"machine_io_enabled" if r.boolean()? => 4,
                b"uart_basis" if r.text()? == BASIS => 8,
                b"interfaces" => {
                    r.interfaces(ports, &mut pins)?;
                    16
                }
                _ => return None,
            })
        })?;
        self.trim();
        (self.0.is_empty() && coffee_validate_uart_pair(Some(ports), pins, 1200, 115200))
            .then_some(())
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn coffee_machine_profile_decode(
    bytes: *const u8,
    size: usize,
    out: Option<&mut MaybeUninit<[UartConfig; 2]>>,
) -> bool {
    let Some(out) = out else { return false };
    if bytes.is_null() || !(1..=4096).contains(&size) {
        return false;
    }
    // SAFETY: the flash owner supplies the exact initialized file length.
    let bytes = unsafe { core::slice::from_raw_parts(bytes, size) };
    let mut reader = Reader(bytes.strip_prefix(b"\xef\xbb\xbf").unwrap_or(bytes));
    let mut ports = Default::default();
    if reader.profile(&mut ports).is_none() {
        return false;
    }
    out.write(ports);
    true
}
