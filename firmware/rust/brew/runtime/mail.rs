//! One management producer at a time. Only the worker completes a request.
//! Expiry of the producer's wait never makes the storage reusable.
#![forbid(unsafe_code)]
use super::{CMD_ARM, CMD_WEIGHT_STOP, Command, Revocation, Status, copy_text, text};
include!(concat!(env!("OUT_DIR"), "/brew_launch.rs"));
use super::mail_adapter as port;
use core::{
    mem::MaybeUninit,
    sync::atomic::{AtomicBool, Ordering},
};

static STARTING: AtomicBool = AtomicBool::new(false);

// A competing launch cannot consume a driver's result or clean up
// handles while the initiating client is between platform calls.
#[inline(never)]
pub(crate) fn start(create_failed: &mut bool) -> bool {
    *create_failed = false;
    if STARTING.swap(true, Ordering::Acquire) {
        return false;
    }
    let mut ok = true;
    let result = loop {
        let op = port::advance(ok);
        if matches!(op, READY | FAILED) {
            break op == READY;
        }
        ok = port::launch(op);
        if op == CREATE && !ok {
            *create_failed = true;
        }
    };
    STARTING.store(false, Ordering::Release);
    result
}

#[repr(u32)]
pub(super) enum ResultCode {
    Ok = 0,
    Busy = 1,
    Timeout = 2,
    Unavailable = 3,
    Failed = 4,
}

fn wait(id: u32, mut remaining: u32) -> ResultCode {
    loop {
        match port::receipt(id) {
            0 if remaining == 0 => return ResultCode::Timeout,
            0 => {
                remaining -= 1;
                port::pause();
            }
            1.. => return ResultCode::Ok,
            _ => return ResultCode::Failed,
        }
    }
}

#[cfg(any(target_arch = "xtensa", feature = "machine-host"))]
pub(crate) fn submit_reset(request: &Command, timeout: u32) -> u32 {
    command(request, timeout, None) as u32
}

#[cfg(any(target_arch = "xtensa", feature = "machine-host"))]
pub(crate) fn revoke_session(
    id: &crate::client::Session,
    reason: &core::ffi::CStr,
    source: &core::ffi::CStr,
) {
    revoke(text(id), Some(reason.to_bytes()), Some(source.to_bytes()));
}

#[inline(never)]
pub(super) fn command(
    input: &Command,
    timeout: u32,
    status: Option<&mut MaybeUninit<Status>>,
) -> ResultCode {
    if !port::has_task() {
        return ResultCode::Unavailable;
    }
    if !port::try_lock(timeout) {
        return ResultCode::Busy;
    }
    let id = port::submit(input);
    let result = if id == 0 {
        ResultCode::Busy
    } else {
        let result = wait(id, timeout);
        port::coffee_brew_runtime_status(status);
        result
    };
    port::unlock();
    result
}

#[inline(never)]
pub(super) fn revoke(id: &[u8], reason: Option<&[u8]>, source: Option<&[u8]>) {
    if id.is_empty() || id.len() >= Revocation::EMPTY.session_id.len() {
        return;
    }
    let mut record = Revocation::EMPTY;
    record.monotonic_us = super::io::now();
    copy_text(&mut record.session_id, id);
    copy_text(&mut record.reason, reason.unwrap_or(b"unspecified"));
    copy_text(&mut record.source, source.unwrap_or(b"unspecified"));
    port::cancel(&record);
}

pub(super) struct Mailbox {
    pub(super) status: Status,
    pub(super) revoked: Revocation,
    pub(super) epoch: u32,
    launch: u8,
    next: u32,
    armed: [u8; 64],
    completed: u32,
    result: i32,
}
impl Mailbox {
    pub(super) const NEW: Self = Self {
        status: Status::EMPTY,
        revoked: Revocation::EMPTY,
        epoch: 0,
        launch: BEGIN,
        next: 0,
        armed: [0; 64],
        completed: 0,
        result: 0,
    };

    #[cfg(feature = "brew-host")]
    pub(super) fn ready_for_test(&mut self) {
        *self = Self::NEW;
        while self.launch(true) != READY {}
    }

    // FreeRTOS may run the task before CREATE returns. Never reset a
    // published snapshot or an attached session on the success edge.
    pub(super) fn launch(&mut self, ok: bool) -> u8 {
        self.launch = match self.launch {
            BEGIN | FAILED => {
                self.status = Status::EMPTY;
                self.status.steam_target_temperature_c = 140.0;
                self.status.sensor_age_ms = u32::MAX;
                BATCH
            }
            BATCH if !ok => self.failure("brew_event_batch_unavailable", FAILED),
            BATCH => {
                self.epoch = 1;
                MUTEX
            }
            MUTEX if !ok => self.failure("brew_management_lock_unavailable", FREE_BATCH),
            MUTEX => {
                copy_text(&mut self.status.reason, "awaiting_configuration");
                CREATE
            }
            CREATE if !ok => self.failure("brew_task_start_failed", DELETE_MUTEX),
            CREATE | READY => READY,
            DELETE_MUTEX => FREE_BATCH,
            _ => FAILED,
        };
        self.launch
    }
    fn failure(&mut self, message: &str, cleanup: u8) -> u8 {
        copy_text(&mut self.status.reason, message);
        self.status.phase = 8;
        cleanup
    }

    pub(super) fn submit(&mut self, command: &mut Command, input: &Command) -> u32 {
        if self.launch != READY {
            return 0;
        }
        self.next = self.next.wrapping_add(1).max(1);
        *command = *input;
        command.request_id = self.next;
        if matches!(command.kind, CMD_ARM | CMD_WEIGHT_STOP) {
            command.epoch = self.epoch;
        }
        self.next
    }

    pub(super) fn publish(&mut self, status: &Status, complete: bool) {
        self.status = *status;
        if complete {
            self.completed = status.command_id;
            self.result = status.command_result;
        }
    }

    pub(super) fn receipt(&self, id: u32) -> i32 {
        if id != self.completed {
            0
        } else if self.result == 0 {
            1
        } else {
            -1
        }
    }

    pub(super) fn arm(&mut self, command: &Command) -> bool {
        if command.epoch != self.epoch {
            return false;
        }
        self.armed = command.session_id;
        true
    }

    pub(super) fn disarm(&mut self) {
        self.armed[0] = 0;
    }

    pub(super) fn revoke(&mut self, record: &Revocation, pending: Option<&Command>) -> bool {
        let session = text(&record.session_id);
        let matches = pending.is_some_and(|command| {
            command.kind == CMD_ARM
                && command.epoch == self.epoch
                && text(&command.session_id) == session
        });
        if session.is_empty() || (!matches && text(&self.armed) != session) {
            return false;
        }
        let count = self.revoked.count.saturating_add(1);
        self.revoked = *record;
        self.revoked.count = count;
        self.revoked.epoch = self.epoch;
        self.disarm();
        self.epoch = self.epoch.wrapping_add(1);
        true
    }
}
