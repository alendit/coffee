//! Notification counts describe the radio over its lifetime. Disconnecting
//! clears the link and its attributes but preserves these observations.
#![forbid(unsafe_code)]
use super::Owner;

#[derive(Clone, Copy)]
#[repr(C)]
pub(crate) struct Counters {
    callbacks: u32,
    matches: u32,
    rejections: u32,
    copies_failed: u32,
    handoffs_failed: u32,
    ingress: u32,
    connection: u16,
    attribute: u16,
    length: u16,
    ingress_connection: u16,
    ingress_attribute: u16,
    reason: u8,
}

impl Counters {
    pub(super) const NEW: Self = Self {
        callbacks: 0,
        matches: 0,
        rejections: 0,
        copies_failed: 0,
        handoffs_failed: 0,
        ingress: 0,
        connection: 0,
        attribute: 0,
        length: 0,
        ingress_connection: 0,
        ingress_attribute: 0,
        reason: 0,
    };

    pub(crate) fn failed(&mut self, copied: bool) {
        let count = if copied {
            self.reason = 6;
            &mut self.handoffs_failed
        } else {
            self.reason = 5;
            &mut self.copies_failed
        };
        *count = count.wrapping_add(1);
    }
}

impl Owner {
    pub(crate) fn ingress(&mut self, connection: u16, attribute: u16) {
        if self.link.on_handle(connection) {
            let count = &mut self.notifications;
            count.ingress = count.ingress.saturating_add(1);
            count.ingress_connection = connection;
            count.ingress_attribute = attribute;
        }
    }

    pub(crate) fn notify(
        &mut self,
        generation: u32,
        connection: u16,
        attribute: u16,
        length: usize,
        present: bool,
    ) -> bool {
        let reason = self
            .link
            .route(self.ready(), generation, connection, attribute, present);
        let counts = &mut self.notifications;
        counts.callbacks = counts.callbacks.wrapping_add(1);
        counts.connection = connection;
        counts.attribute = attribute;
        counts.length = length.min(u16::MAX as usize) as u16;
        counts.reason = reason as u8;
        let count = if reason == 0 {
            &mut counts.matches
        } else {
            &mut counts.rejections
        };
        *count = count.wrapping_add(1);
        reason == 0
    }
}
