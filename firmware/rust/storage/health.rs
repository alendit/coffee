//! The storage worker publishes detached status. Boot can report an
//! allocation failure before that worker exists. Both use the same lock.
#![forbid(unsafe_code)]
#[cfg(any(
    target_arch = "xtensa",
    feature = "delivery-host",
    feature = "update-host"
))]
use super::health_adapter as io;
use super::health_adapter::locked;
use crate::snapshots::DataPlaneStatus;
use core::ffi::CStr;

pub(super) struct Health {
    media: u8,
    error: [u8; 64],
    errors: u32,
    database: u8,
    detail: [u8; 64],
    operation: [u8; 32],
    minimum: Option<u32>,
    #[cfg(any(target_arch = "xtensa", feature = "update-host"))]
    warned: bool,
}

const fn starting() -> [u8; 64] {
    let mut out = [0; 64];
    let mut i = 0;
    while i < 8 {
        out[i] = b"starting"[i];
        i += 1;
    }
    out
}

impl Health {
    pub(super) const EMPTY: Self = Self {
        media: 0,
        error: starting(),
        errors: 0,
        database: 0,
        detail: [0; 64],
        operation: [0; 32],
        minimum: None,
        #[cfg(any(target_arch = "xtensa", feature = "update-host"))]
        warned: false,
    };

    #[cfg(any(target_arch = "xtensa", feature = "machine-host"))]
    pub(super) fn bind(&mut self) {
        self.database = 0;
        self.detail = starting();
    }

    pub(super) fn snapshot(&self, out: &mut DataPlaneStatus) {
        out.storage_state = self.media;
        out.storage_error = self.error;
        out.storage_errors = self.errors;
        out.shot_store_state = self.database;
        out.shot_store_error = self.detail;
        out.storage_operation = self.operation;
        out.storage_stack_min_free_bytes = self.minimum.unwrap_or(0);
    }
}

fn copy<const N: usize>(out: &mut [u8; N], value: &[u8]) {
    out.fill(0);
    for (dst, src) in out.iter_mut().take(N - 1).zip(value) {
        *dst = *src;
    }
}

#[cfg(any(target_arch = "xtensa", feature = "logs-host"))]
#[inline(never)]
pub(super) fn error(message: &CStr) {
    locked(|health| {
        health.errors = health.errors.saturating_add(1);
        health.media = 2;
        copy(&mut health.error, message.to_bytes());
    });
}

#[cfg(any(target_arch = "xtensa", feature = "machine-host"))]
pub(super) fn ready() {
    locked(|health| {
        health.media = 1;
        health.error.fill(0);
    });
}

#[cfg(any(target_arch = "xtensa", feature = "delivery-host"))]
#[inline(never)]
pub(super) fn database(failure: Option<&CStr>) {
    let changed = locked(|health| {
        let state = if failure.is_some() { 2 } else { 1 };
        let changed = health.database != state;
        health.database = state;
        copy(&mut health.detail, failure.map_or(&[][..], CStr::to_bytes));
        changed
    });
    if changed {
        io::wake()
    }
}

#[cfg(any(
    target_arch = "xtensa",
    feature = "logs-host",
    feature = "update-host",
    feature = "pump-host"
))]
#[inline(never)]
pub(crate) fn operation(name: &'static CStr) -> bool {
    let bytes = name.to_bytes();
    locked(|health| {
        let current = &mut health.operation;
        if current.get(bytes.len()) == Some(&0) && current.starts_with(bytes) {
            return false;
        }
        copy(current, bytes);
        true
    })
}

#[cfg(any(target_arch = "xtensa", feature = "update-host"))]
pub(crate) fn transition(name: &'static CStr, report: bool) {
    if operation(name) && report {
        io::transition(name)
    }
}

#[cfg(any(target_arch = "xtensa", feature = "update-host"))]
#[inline(never)]
pub(crate) fn sample() -> u32 {
    const RESERVE: u32 = 2048;
    let free = io::stack_free();
    let warn = locked(|health| {
        health.minimum = Some(health.minimum.unwrap_or(free).min(free));
        if free >= RESERVE || health.warned {
            return false;
        }
        health.warned = true;
        true
    });
    if warn {
        io::warning(RESERVE)
    }
    free
}
