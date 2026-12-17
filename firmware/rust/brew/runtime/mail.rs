//! One management producer at a time. Only the worker completes a request.
//! Expiry of the producer's wait never makes the storage reusable.
#![forbid(unsafe_code)]
use super::{CMD_ARM, CMD_WEIGHT_STOP, Command, Revocation, Status, copy_text, text};
include!(concat!(env!("OUT_DIR"), "/brew_launch.rs"));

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
