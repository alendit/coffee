//! Single recovery owner. No driver holds a borrow while the next command
//! is selected. A failed operation halts in recovery, never in the main app.
//! The NVS authority has priority over the journal even when it is corrupt.
include!(concat!(env!("OUT_DIR"), "/recovery_commands.rs"));

#[repr(transparent)]
#[derive(Default)]
pub struct Boot(u8);

impl Boot {
    fn next(&mut self, receipt: i32) -> u8 {
        self.0 = match (self.0, receipt) {
            (0, 0) => CONSOLE,
            (CONSOLE, 0) => INSPECT_SELF,
            (INSPECT_SELF, 1) => CONFIRM_SELF,
            (INSPECT_SELF | CONFIRM_SELF, 0) => CHECK_LAYOUT,
            (CHECK_LAYOUT, 0) => POWER,
            (POWER, 0) => RELEASE_LCD,
            (RELEASE_LCD, 0) => MOUNT,
            (MOUNT, 0) => AUTHORITY,
            (AUTHORITY, 1) => USB,
            (AUTHORITY, 0) => JOURNAL,
            (AUTHORITY, _) => BAD_AUTHORITY,
            (JOURNAL, 0) => INSPECT_MAIN,
            (INSPECT_MAIN, 0) => TRANSACTION,
            (TRANSACTION, 1 | 2) => REBOOT,
            (TRANSACTION, 3 | 4) => ALREADY_DONE,
            (TRANSACTION, 0) => MAIN_PENDING,
            (TRANSACTION, _) => TRANSACTION_ERROR,
            // USB and REBOOT cannot continue, including on an unexpected
            // return from the restart adapter. Unknown state fails closed.
            _ => HALT,
        };
        self.0
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_recovery_step(boot: &mut Boot, receipt: i32) -> u8 {
    boot.next(receipt)
}

#[cfg(test)]
mod tests {
    use super::*;
    fn through_mount(pending: bool) -> Boot {
        let mut boot = Boot::default();
        assert_eq!(boot.next(0), CONSOLE);
        assert_eq!(boot.next(0), INSPECT_SELF);
        if pending {
            assert_eq!(boot.next(1), CONFIRM_SELF);
        }
        for action in [CHECK_LAYOUT, POWER, RELEASE_LCD, MOUNT, AUTHORITY] {
            assert_eq!(boot.next(0), action);
        }
        boot
    }

    #[test]
    fn usb_never_falls_through_to_sd() {
        for pending in [false, true] {
            for lookup in [-2, -1, 1, 2] {
                let mut boot = through_mount(pending);
                assert_eq!(
                    boot.next(lookup),
                    if lookup == 1 { USB } else { BAD_AUTHORITY }
                );
                assert_eq!(boot.next(0), HALT);
            }
        }
    }

    #[test]
    fn failed_confirmation_or_board_setup_cannot_start_writes() {
        for failure in [
            CONSOLE,
            INSPECT_SELF,
            CONFIRM_SELF,
            CHECK_LAYOUT,
            POWER,
            RELEASE_LCD,
            MOUNT,
        ] {
            let mut boot = Boot::default();
            let mut action = boot.next(0);
            for _ in 0..7 {
                if action == failure {
                    break;
                }
                action = boot.next(i32::from(action == INSPECT_SELF));
            }
            assert_eq!(action, failure);
            assert_eq!(boot.next(-1), HALT);
            assert_eq!(boot.next(0), HALT);
        }
    }

    #[test]
    fn only_a_selected_image_reboots() {
        for outcome in -1..=5 {
            let mut boot = through_mount(true);
            assert_eq!(boot.next(0), JOURNAL);
            assert_eq!(boot.next(0), INSPECT_MAIN);
            assert_eq!(boot.next(0), TRANSACTION);
            assert_eq!(boot.next(outcome) == REBOOT, matches!(outcome, 1 | 2));
            assert_eq!(boot.next(0), HALT);
        }
    }
}
