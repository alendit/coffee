//! The main and recovery images share an eight-operation transaction.
//! The caller can only perform the current bounded command. Its receipt
//! determines whether a prepared journal generation can become current.
//! A reset always resumes from the last durable record.
#[cfg(any(feature = "update-host", target_arch = "xtensa"))]
mod activation;
mod identity;
mod identity_adapter;
#[cfg(any(feature = "image-host", target_arch = "xtensa"))]
mod image;
#[cfg(any(feature = "image-host", target_arch = "xtensa"))]
mod image_adapter;
#[cfg(any(feature = "update-host", target_arch = "xtensa"))]
mod journal;
#[cfg(any(feature = "update-host", target_arch = "xtensa"))]
mod readback;
mod record;
mod recovery;
#[cfg(any(feature = "update-host", target_arch = "xtensa"))]
mod staging;
#[cfg(any(test, target_arch = "xtensa", feature = "stream-host"))]
mod stream;
#[cfg(any(test, target_arch = "xtensa", feature = "stream-host"))]
mod stream_adapter;
mod update;
mod update_adapter;
mod usb;
#[cfg(any(target_arch = "xtensa", feature = "watch-host"))]
mod watch;
#[cfg(any(target_arch = "xtensa", feature = "watch-host"))]
mod watch_adapter;

use core::mem::MaybeUninit;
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

#[repr(C)]
pub struct Plan {
    steps: [Step; 8],
    outcome: Outcome,
}

const _: () = assert!(size_of::<Plan>() == 9);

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

// An executor is initialized and consumed by the same synchronous adapter.
// Only the Rust owner sees this state. An operation is outstanding between
// turns, so an unsuccessful write never advances the durable generation.
#[repr(C)]
pub struct Transaction {
    plan: Plan,
    cursor: u8,
}

const _: () = {
    assert!(size_of::<Transaction>() == 10);
    assert!(align_of::<Transaction>() == 1);
};

const PERSIST: i32 = 21;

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

#[unsafe(no_mangle)]
pub unsafe extern "C" fn coffee_ota_begin(
    dest: &mut MaybeUninit<Transaction>,
    current: Option<&Record>,
    slot: i32,
    release: *const u8,
    confirming: bool,
) -> bool {
    let Some(current) = current.filter(|r| coffee_ota_record_valid(Some(r))) else {
        return false;
    };
    let id = unsafe { record::read_id(release) };
    if confirming && id.is_none() {
        return false;
    }
    let candidate = id == Some(&current.candidate);
    let previous = id == Some(&current.previous);
    let plan = if confirming {
        confirm(current.phase, candidate, previous)
    } else {
        recover(current.phase, slot, candidate, previous)
    };
    dest.write(Transaction { plan, cursor: 0 });
    true
}

impl Transaction {
    fn step(&self, index: u8) -> Step {
        self.plan
            .steps
            .get(index as usize)
            .copied()
            .unwrap_or(Step::End)
    }

    fn advance(&mut self, current: &mut Record, staged: &mut Record, success: bool) -> i32 {
        if self.cursor != 0 {
            let previous = self.step(self.cursor - 1);
            if !success {
                return previous.failure();
            }
            if previous.journal() {
                *current = *staged;
            }
        }
        let step = self.step(self.cursor);
        if matches!(step, Step::End) {
            return self.plan.outcome as i32;
        }
        self.cursor += 1;
        if step.journal() {
            if !coffee_ota_record_valid(Some(current)) {
                return -8;
            }
            current.successor(step as u8, staged);
            if !coffee_ota_record_valid(Some(staged)) {
                return -8;
            }
            PERSIST
        } else {
            step as i32
        }
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_ota_advance(
    transaction: &mut Transaction,
    current: &mut Record,
    staged: &mut Record,
    success: bool,
) -> i32 {
    transaction.advance(current, staged, success)
}
