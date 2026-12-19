//! The main and recovery images share an eight-operation transaction.
//! The caller can only perform the current bounded command. Its receipt
//! determines whether a prepared journal generation can become current.
//! A reset always resumes from the last durable record.
#[cfg(any(feature = "update-host", target_arch = "xtensa"))]
mod activation;
#[cfg(any(feature = "board-host", target_arch = "xtensa"))]
mod board;
#[cfg(any(feature = "board-host", target_arch = "xtensa"))]
mod board_adapter;
#[cfg(any(feature = "queue-host", target_arch = "xtensa"))]
mod dispatch;
#[cfg(any(
    test,
    feature = "update-host",
    feature = "image-host",
    target_arch = "xtensa"
))]
mod identity;
#[cfg(any(feature = "image-host", target_arch = "xtensa"))]
mod image;
#[cfg(any(feature = "image-host", target_arch = "xtensa"))]
mod image_adapter;
#[cfg(any(feature = "update-host", target_arch = "xtensa"))]
mod journal;
#[cfg(any(feature = "journal-host", target_arch = "xtensa"))]
mod media;
#[cfg(any(feature = "journal-host", target_arch = "xtensa"))]
mod media_adapter;
#[cfg(any(feature = "update-host", feature = "sd-host", target_arch = "xtensa"))]
mod path;
#[cfg(any(feature = "update-host", target_arch = "xtensa"))]
mod readback;
mod record;
#[cfg(any(feature = "boot-host", target_arch = "xtensa"))]
mod recovery;
#[cfg(any(feature = "boot-host", target_arch = "xtensa"))]
mod recovery_adapter;
#[cfg(any(
    feature = "board-host",
    feature = "sd-host",
    feature = "recovery-host",
    target_arch = "xtensa"
))]
mod report;
#[cfg(any(
    feature = "board-host",
    feature = "sd-host",
    feature = "recovery-host",
    target_arch = "xtensa"
))]
mod report_adapter;
#[cfg(any(feature = "sd-host", target_arch = "xtensa"))]
mod sd;
#[cfg(any(feature = "sd-host", target_arch = "xtensa"))]
mod sd_adapter;
#[cfg(any(feature = "update-host", target_arch = "xtensa"))]
mod staging;
#[cfg(any(test, target_arch = "xtensa", feature = "stream-host"))]
mod stream;
#[cfg(any(test, target_arch = "xtensa", feature = "stream-host"))]
mod stream_adapter;
// Small host witnesses use only journal/status, or only queue admission.
// The firmware and the full update harness compile both halves.
#[cfg_attr(
    not(any(feature = "update-host", target_arch = "xtensa")),
    allow(dead_code)
)]
mod update;
mod update_adapter;
#[cfg(any(feature = "machine-host", target_arch = "xtensa"))]
pub(crate) use update_adapter::slot::{Consumer, coffee_receive_execute, coffee_update_mount};
#[cfg(any(feature = "screen-host", target_arch = "xtensa"))]
pub(crate) use update_adapter::view::display_present;
#[cfg(any(feature = "screen-host", target_arch = "xtensa"))]
pub(crate) use usb::{Authority as DisplayRecord, status::display_status};
mod usb;
#[cfg(any(target_arch = "xtensa", feature = "watch-host"))]
mod watch;
#[cfg(any(target_arch = "xtensa", feature = "watch-host"))]
mod watch_adapter;

#[cfg(not(target_arch = "xtensa"))]
mod transaction_adapter;
use record::{Record, coffee_ota_record_valid};

// Journal values are part of the installed wire format (ota_transaction.h).
const STAGED: u8 = 1;
const BACKUP_VERIFIED: u8 = 2;
const MAIN_COPYING: u8 = 3;
const MAIN_VERIFIED: u8 = 4;
pub(crate) const MAIN_SELECTED: u8 = 5;
const MAIN_CONFIRMED: u8 = 6;
const RESTORE_COPYING: u8 = 7;
const RESTORE_VERIFIED: u8 = 8;
pub(crate) const RESTORE_SELECTED: u8 = 9;
const ROLLBACK_CONFIRMED: u8 = 10;
pub(crate) const MAIN_CONFIRMING: u8 = 11;
pub(crate) const ROLLBACK_CONFIRMING: u8 = 12;

const UNKNOWN: i32 = 0;
const NEW: i32 = 1;
const PENDING: i32 = 2;
const VALID: i32 = 3;
const INVALID: i32 = 4;
const ABORTED: i32 = 5;

#[repr(u8)]
#[derive(Clone, Copy)]
enum Step {
    End = 0,
    // These steps require a verified journal write before continuing.
    Copying = MAIN_COPYING,
    Verified = MAIN_VERIFIED,
    Selected = MAIN_SELECTED,
    Confirmed = MAIN_CONFIRMED,
    Restoring = RESTORE_COPYING,
    Restored = RESTORE_VERIFIED,
    SelectRestore = RESTORE_SELECTED,
    RollbackConfirmed = ROLLBACK_CONFIRMED,
    Confirming = MAIN_CONFIRMING,
    RollbackConfirming = ROLLBACK_CONFIRMING,
    CheckCandidate = 13,
    CheckBackup,
    WriteCandidate,
    WriteBackup,
    VerifyCandidate,
    VerifyBackup,
    SelectSlot,
    MarkValid,
}

#[repr(i8)]
#[derive(Clone, Copy)]
enum Outcome {
    BadRelease = -9,
    BadJournal = -8,
    BadPhase = -2,
    Wait = 0,
    Reboot = 1,
    RebootRestored = 2,
    Done = 3,
    DoneRestored = 4,
}

struct Plan {
    steps: [Step; 8],
    outcome: Outcome,
}

impl Plan {
    fn new<const N: usize>(outcome: Outcome, steps: [Step; N]) -> Self {
        const {
            assert!(N <= 8);
        }
        let mut plan = Plan {
            outcome,
            steps: [Step::End; 8],
        };
        for (dst, src) in plan.steps.iter_mut().zip(steps) {
            *dst = src;
        }
        plan
    }
}

// Confirmation never reads the SD backup. A restart in Confirming repeats
// the idempotent mark-valid operation before committing the terminal phase.
fn confirm(phase: u8, candidate: bool, previous: bool) -> Plan {
    use Outcome::*;
    use Step::*;
    match phase {
        MAIN_SELECTED if candidate => Plan::new(Done, [Confirming, MarkValid, Confirmed]),
        MAIN_CONFIRMING if candidate => Plan::new(Done, [MarkValid, Confirmed]),
        RESTORE_SELECTED if previous => Plan::new(
            DoneRestored,
            [RollbackConfirming, MarkValid, RollbackConfirmed],
        ),
        ROLLBACK_CONFIRMING if previous => Plan::new(DoneRestored, [MarkValid, RollbackConfirmed]),
        _ => Plan::new(BadRelease, []),
    }
}

fn recover(phase: u8, slot: i32, candidate: bool, previous: bool) -> Plan {
    use Outcome::*;
    use Step::*;
    match phase {
        MAIN_CONFIRMED => return Plan::new(Done, []),
        ROLLBACK_CONFIRMED => return Plan::new(DoneRestored, []),
        STAGED => return Plan::new(BadPhase, []),
        // A valid slot can finish a torn confirmation only after the
        // corresponding confirming intent reached the journal.
        MAIN_CONFIRMING if slot == VALID && candidate => return Plan::new(Done, [Confirmed]),
        ROLLBACK_CONFIRMING if slot == VALID && previous => {
            return Plan::new(DoneRestored, [RollbackConfirmed]);
        }
        MAIN_VERIFIED | MAIN_SELECTED if slot == VALID && candidate => {
            return Plan::new(BadJournal, []);
        }
        RESTORE_SELECTED if slot == VALID && previous => return Plan::new(BadJournal, []),
        _ => {}
    }
    if (matches!(slot, ABORTED | INVALID) && phase >= MAIN_VERIFIED)
        || (slot == UNKNOWN && phase == MAIN_SELECTED)
        || matches!(
            phase,
            RESTORE_COPYING | RESTORE_VERIFIED | RESTORE_SELECTED | ROLLBACK_CONFIRMING
        )
    {
        return Plan::new(
            RebootRestored,
            [
                CheckBackup,
                Restoring,
                WriteBackup,
                VerifyBackup,
                Restored,
                SelectRestore,
                SelectSlot,
            ],
        );
    }
    match phase {
        MAIN_SELECTED if matches!(slot, NEW | PENDING) => Plan::new(Wait, []),
        MAIN_SELECTED => Plan::new(
            Reboot,
            [CheckCandidate, CheckBackup, VerifyCandidate, SelectSlot],
        ),
        MAIN_VERIFIED => Plan::new(
            Reboot,
            [
                CheckCandidate,
                CheckBackup,
                VerifyCandidate,
                Selected,
                SelectSlot,
            ],
        ),
        BACKUP_VERIFIED | MAIN_COPYING => Plan::new(
            Reboot,
            [
                CheckCandidate,
                CheckBackup,
                Copying,
                WriteCandidate,
                VerifyCandidate,
                Verified,
                Selected,
                SelectSlot,
            ],
        ),
        // Preserve the deployed refusal to overwrite an unconfirmed intent.
        MAIN_CONFIRMING => Plan::new(BadJournal, [CheckCandidate, CheckBackup]),
        _ => Plan::new(BadPhase, []),
    }
}

impl Step {
    fn failure(self) -> i32 {
        match self {
            Self::CheckCandidate => -3,
            Self::CheckBackup => -4,
            Self::WriteCandidate | Self::WriteBackup => -5,
            Self::VerifyCandidate | Self::VerifyBackup => -6,
            Self::SelectSlot | Self::MarkValid => -7,
            _ => -8,
        }
    }

    fn journal(self) -> bool {
        matches!(
            self,
            Self::Copying
                | Self::Verified
                | Self::Selected
                | Self::Confirmed
                | Self::Restoring
                | Self::Restored
                | Self::SelectRestore
                | Self::RollbackConfirmed
                | Self::Confirming
                | Self::RollbackConfirming
        )
    }
}

// A plan is consumed exactly once, with both records loaned for this turn.
// Command arguments are immutable. Never publish a failed journal write.
impl Plan {
    #[inline(never)]
    fn execute(
        self,
        current: &mut Record,
        staged: &mut Record,
        mut apply: impl FnMut(Step, &Record) -> bool,
    ) -> i32 {
        for step in self.steps {
            if matches!(step, Step::End) {
                break;
            }
            if step.journal() {
                if !coffee_ota_record_valid(Some(current)) {
                    return -8;
                }
                current.successor(step as u8, staged);
                if !coffee_ota_record_valid(Some(staged)) || !apply(step, staged) {
                    return -8;
                }
                *current = *staged;
            } else if !apply(step, current) {
                return step.failure();
            }
        }
        self.outcome as i32
    }
}
