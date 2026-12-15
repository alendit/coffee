//! The main and recovery images share one bounded transaction planner.
//! Validate the on-disk record before entry. The platform executes the
//! commands in order, stopping at the first failure. A power cut restarts
//! planning from the last durable phase, never from a saved plan.
use core::mem::MaybeUninit;

// Journal values are part of the installed wire format (ota_transaction.h).
const STAGED: u8 = 1;
const BACKUP_VERIFIED: u8 = 2;
const MAIN_COPYING: u8 = 3;
const MAIN_VERIFIED: u8 = 4;
const MAIN_SELECTED: u8 = 5;
const MAIN_CONFIRMED: u8 = 6;
const RESTORE_COPYING: u8 = 7;
const RESTORE_VERIFIED: u8 = 8;
const RESTORE_SELECTED: u8 = 9;
const ROLLBACK_CONFIRMED: u8 = 10;
const MAIN_CONFIRMING: u8 = 11;
const ROLLBACK_CONFIRMING: u8 = 12;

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

#[unsafe(no_mangle)]
pub extern "C" fn coffee_ota_plan(
    phase: u8,
    slot: i32,
    candidate: bool,
    previous: bool,
    confirming: bool,
    out: &mut MaybeUninit<Plan>,
) {
    out.write(if confirming {
        confirm(phase, candidate, previous)
    } else {
        recover(phase, slot, candidate, previous)
    });
}
