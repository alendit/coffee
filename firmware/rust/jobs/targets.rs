//! A workspace profile always wins over a legacy read in progress.
//! Target changes and their completed receipt publish under the same lock.
#![forbid(unsafe_code)]
#[cfg(any(target_arch = "xtensa", feature = "machine-host"))]
use core::ffi::CStr;

pub(crate) struct Targets {
    brew: f32,
    steam: f32,
    installed: bool,
}
impl Targets {
    pub(crate) const DEFAULT: Self = Self {
        brew: 94.0,
        steam: 140.0,
        installed: false,
    };
    pub(crate) fn snapshot(&self) -> (f32, f32, bool) {
        (self.brew, self.steam, self.installed)
    }
    #[cfg(any(target_arch = "xtensa", feature = "machine-host"))]
    fn fallback(&mut self, value: i32) -> &'static CStr {
        if !(0..=1500).contains(&value) {
            return c"default_target";
        }
        if self.installed {
            return c"python_profile";
        }
        self.brew = value as f32 / 10.0;
        c"legacy_nvs"
    }
    pub(crate) fn set(&mut self, value: f32, steam: bool) -> Option<i16> {
        if !(0.0..=150.0).contains(&value) {
            return None;
        }
        let tenths = crate::math::lrint(f64::from(value * 10.0)) as i16;
        let rounded = f32::from(tenths) / 10.0;
        if steam {
            self.steam = rounded;
        } else {
            self.brew = rounded;
            self.installed = true;
        }
        Some(tenths)
    }
}

// Never hold the directory lock over NVS. A workspace can install its
// profile during the read, so fallback rechecks the owner on commit.
#[cfg(any(target_arch = "xtensa", feature = "machine-host"))]
pub(crate) fn restore() -> &'static CStr {
    use crate::job_adapter::{payload::locked, read_legacy_target};
    if locked(|jobs| jobs.targets.installed) {
        return c"python_profile";
    }
    let value = read_legacy_target();
    locked(|jobs| jobs.targets.fallback(value))
}
