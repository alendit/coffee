//! SD mount, error handling and activation of the dependent services.
//! Only a probed card allows the task to open files or reuse its mount.
#![forbid(unsafe_code)]
use super::{
    card_adapter::{self as sd, Card},
    request_adapter::restore::checkpoint,
    worker_adapter::Workspace,
};
use core::ffi::CStr;

pub(super) struct Volume {
    _card: Card,
}
impl Volume {
    #[inline(always)]
    fn acquire() -> Option<Self> {
        if let sd::Bus::Failed(error) = sd::bus() {
            sd::bus_error(error);
            return None;
        }
        let card = match Card::mount() {
            Ok(card) => card,
            Err(operation) => {
                sd::failure(c"mount", operation, 0, 0);
                return None;
            }
        };
        if let Err((operation, errno)) = card.probe() {
            sd::failure(c"info", operation, errno, card.status());
            // IDF consumes the card before unregistering the VFS path.
            // A late error cannot be retried with that same pointer.
            card.release();
            return None;
        }
        let created = sd::log_directory();
        sd::ready();
        if !created {
            sd::error(c"cannot create capture log directory");
        }
        Some(Self { _card: card })
    }
}

#[inline(always)]
fn report(initial: bool, stage: &'static CStr, ok: bool, error: &'static CStr) {
    if initial {
        if ok {
            checkpoint(stage, c"ok", None)
        } else {
            checkpoint(stage, c"degraded", Some(error))
        }
    }
}

impl Workspace {
    #[inline(never)]
    pub(super) fn mount(&mut self, initial: bool) -> Option<Volume> {
        if initial {
            checkpoint(c"storage_mount_enter", c"enter", None);
        }
        let volume = Volume::acquire();
        report(
            initial,
            c"storage_mount_returned",
            volume.is_some(),
            c"storage mount failed",
        );
        let volume = volume?;

        // OTA, capture and SQLite have independent error reporting.
        // Failure of one optional service must not prevent the others.
        if let Err(error) = self.restore_update() {
            sd::error(error);
        }
        sd::refresh();
        while sd::log_bytes() > 100 * 1024 * 1024 && sd::prune() {}
        sd::refresh();
        if initial {
            checkpoint(c"capture_log_open_enter", c"enter", None);
        }
        let log = sd::open_log();
        report(
            initial,
            c"capture_log_open_returned",
            log,
            c"capture log open failed",
        );
        if !log {
            sd::error(c"cannot open capture log");
        }
        self.open(&volume, initial);
        Some(volume)
    }
}
