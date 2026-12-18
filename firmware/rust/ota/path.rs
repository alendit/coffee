//! The two images use identical validated transaction IDs and file names.
#![forbid(unsafe_code)]
use super::record::Id;
#[derive(Clone, Copy)]
pub(super) struct Path([u8; 92]);
impl Path {
    pub(super) const EMPTY: Self = Self([0; 92]);
    pub(super) fn backup(&mut self, id: &Id) {
        self.set(id, b".backup");
    }
    #[cfg(any(feature = "update-host", target_arch = "xtensa"))]
    pub(super) fn temporary(&mut self, id: &Id) {
        self.set(id, b".backup.tmp");
    }
    pub(super) fn set(&mut self, id: &Id, suffix: &[u8]) {
        self.0.fill(0);
        for (out, byte) in self
            .0
            .iter_mut()
            .take(91)
            .zip(b"/sd/coffee-ota/".iter().chain(&id[..64]).chain(suffix))
        {
            *out = *byte;
        }
    }
    pub(super) fn bytes(&self) -> &[u8; 92] {
        &self.0
    }
}
