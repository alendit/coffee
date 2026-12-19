//! SD mount, error handling and activation of the dependent services.
//! Only a probed card allows the task to open files or reuse its mount.
#![forbid(unsafe_code)]
use super::{
    card_adapter::{self as sd, Card},
    request_adapter::restore::checkpoint,
    worker_adapter::Workspace,
};
use core::ffi::CStr;

pub(super) fn number(out: &mut [u8; 11], code: i32) -> &[u8] {
    let mut value = code.unsigned_abs();
    let mut digits = out.iter_mut().rev();
    for byte in digits.by_ref() {
        *byte = b'0' + (value % 10) as u8;
        value /= 10;
        if value == 0 {
            break;
        }
    }
    if code < 0 {
        if let Some(byte) = digits.next() {
            *byte = b'-';
        }
    }
    let count = digits.len();
    out.get(count..).unwrap_or_default()
}

#[inline(never)]
fn failure(stage: &'static [u8], operation: i32, errno: i32, card: i32) {
    let mut digits = [0; 11];
    let mut message = [0; 64];
    let bytes = stage
        .iter()
        .chain(b" op=")
        .chain(sd::name(operation).to_bytes())
        .chain(b" errno=")
        .chain(number(&mut digits, errno))
        .chain(b" card=")
        .chain(sd::name(card).to_bytes());
    for (to, from) in message.iter_mut().take(63).zip(bytes) {
        *to = *from;
    }
    super::health::error(super::request_adapter::restore::terminated(&message));
}

pub(super) struct Volume {
    _card: Card,
}
impl Volume {
    #[inline(always)]
    fn acquire() -> Option<Self> {
        if let sd::Bus::Failed(error) = sd::bus() {
            super::health::error(sd::name(error));
            return None;
        }
        let card = match Card::mount() {
            Ok(card) => card,
            Err(operation) => {
                failure(b"mount", operation, 0, 0);
                return None;
            }
        };
        if let Err((operation, errno)) = card.probe() {
            failure(b"info", operation, errno, card.status());
            // IDF consumes the card before unregistering the VFS path.
            // A late error cannot be retried with that same pointer.
            card.release();
            return None;
        }
        let created = sd::log_directory();
        super::health::ready();
        if !created {
            super::health::error(c"cannot create capture log directory");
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
            super::health::error(error);
        }
        super::logs::mount(self.logs().1);
        if initial {
            checkpoint(c"capture_log_open_enter", c"enter", None);
        }
        let log = self.logs().0.open_current();
        report(
            initial,
            c"capture_log_open_returned",
            log,
            c"capture log open failed",
        );
        if !log {
            super::health::error(c"cannot open capture log");
        }
        self.open(&volume, initial);
        Some(volume)
    }
}
