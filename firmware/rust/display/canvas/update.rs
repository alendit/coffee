//! Draw from one detached OTA snapshot. The display task acknowledges
//! installation only after the matching frame has completed its transfer.
use super::*;
use crate::{
    display::text::FixedText,
    ota::{MAIN_CONFIRMING, MAIN_SELECTED, RESTORE_SELECTED, ROLLBACK_CONFIRMING},
    snapshots::UploadStatus,
};

#[cfg(any(target_arch = "xtensa", feature = "screen-host"))]
#[repr(C)]
pub(in crate::display) struct Update<'a> {
    status: UploadStatus,
    canvas: Canvas<'a>,
}

#[derive(Clone, Copy, PartialEq, Debug)]
pub(in crate::display) enum Phase {
    Queued,
    Receiving,
    Verifying,
    Activating,
    Installing,
    Confirming,
    Restoring,
    Failed,
}

#[derive(Clone, Copy, PartialEq, Debug)]
pub(in crate::display) struct View {
    phase: Phase,
    percent: u8,
    transfer: Option<u8>,
}

impl UploadStatus {
    fn view(&self) -> Option<View> {
        use Phase::*;
        let mut transfer = None;
        let (phase, percent) = match self.state {
            0 | 8 => return None,
            _ if self.error[0] != 0 => (Failed, 0),
            1 => (Queued, 2),
            2 => {
                // Reserve the remaining progress for verification, flashing and boot.
                let current = if self.size_bytes != 0 {
                    let part = u64::from(self.received_bytes.min(self.size_bytes)) * 100;
                    let value = (part / u64::from(self.size_bytes.max(1))) as u8;
                    transfer = Some(value);
                    value
                } else {
                    0
                };
                (Receiving, 5 + (u16::from(current) * 60 / 100) as u8)
            }
            3 => (Verifying, 70),
            4 => match self.journal_phase {
                MAIN_SELECTED | MAIN_CONFIRMING => (Confirming, 98),
                RESTORE_SELECTED | ROLLBACK_CONFIRMING => (Restoring, 98),
                _ => (Activating, 76),
            },
            5 => (Activating, 86),
            6 => (Installing, 93),
            7 => (Failed, 0),
            _ => return None,
        };
        Some(View {
            phase,
            percent,
            transfer,
        })
    }
}

#[cfg(any(target_arch = "xtensa", feature = "screen-host"))]
impl Update<'_> {
    pub(in crate::display) fn presented(&self) {
        crate::ota::display_present(&self.status.transaction_id);
    }

    pub(in crate::display) fn view(&self) -> Option<View> {
        self.status.view()
    }

    pub(in crate::display) fn paint(&mut self, view: View) -> bool {
        self.canvas.overlay(&self.status, view);
        view.phase == Phase::Installing
    }
}

type Caption = FixedText<80>;
impl Canvas<'_> {
    #[inline(never)]
    fn caption(&mut self, op: Op, y: i32, line: &Caption) -> i32 {
        self.send_with(
            &Mark {
                op,
                x: 12,
                y: y as i16,
                x2: 0,
                y2: 0,
                color: 0,
                text: UiPayload::default(),
            },
            Some(&line.bytes),
        )
    }

    #[inline(never)]
    fn wrap(&mut self, mut text: &[u8], y: i32, step: i32, rows: i32) {
        let width = i32::from(self.width) - 24;
        for row in 0..rows {
            while let Some(rest) = text.strip_prefix(b" ") {
                text = rest;
            }
            if matches!(text.first(), None | Some(0)) {
                break;
            }
            let mut line = Caption::default();
            let mut space = 0;
            let mut consumed = 0;
            for &byte in text {
                if byte == 0 || line.full() {
                    break;
                }
                if byte == b'\n' {
                    consumed += 1;
                    break;
                }
                line.push(byte);
                consumed += 1;
                if self.caption(Op::Measure, 0, &line) > width {
                    if space != 0 {
                        if let Some(c) = line.bytes.get_mut(space) {
                            *c = 0;
                        }
                        consumed = space + 1;
                    } else if line.len > 1 {
                        consumed -= 1;
                        if let Some(c) = line.bytes.get_mut(consumed) {
                            *c = 0;
                        }
                    }
                    break;
                }
                if byte == b' ' {
                    space = consumed - 1;
                }
            }
            self.caption(Op::Text, y + row * step, &line);
            let Some(rest) = text.get(consumed..) else {
                break;
            };
            text = rest;
        }
    }

    #[inline(never)]
    fn overlay(&mut self, status: &UploadStatus, view: View) {
        use Phase::*;
        let failed = view.phase == Failed;
        self.shape(Op::Clear, (0, 0), (0, 0), BACKGROUND);
        self.color(TEXT);
        self.font(18);
        self.text(Op::Text, 12, 24, b"Firmware update");
        self.color(if failed { ERROR } else { ACCENT });
        self.font(12);
        let phase: &[u8] = match view.phase {
            Queued => b"Preparing update",
            Receiving => b"Receiving firmware",
            Verifying => b"Checking firmware",
            Activating => b"Preparing installation",
            Installing => b"Installing firmware",
            Confirming => b"Checking installed firmware",
            Restoring => b"Checking restored firmware",
            Failed => b"Update failed",
        };
        self.wrap(phase, 70, 14, 2);
        self.font(9);
        self.color(MUTED);
        let note: &[u8] = match view.phase {
            Installing => b"Checking and flashing; device will restart",
            Confirming => b"Waiting for a healthy boot confirmation",
            Restoring => b"Checking the restored firmware",
            _ => b"",
        };
        self.wrap(note, 102, 12, 2);

        let mut line = Caption::default();
        if !failed {
            let width = i32::from(self.width) - 24;
            self.shape(Op::Outline, (12, 164), (width, 16), LINE);
            let filled = (width - 4).max(0) * i32::from(view.percent) / 100;
            if filled > 0 {
                self.rect(14, 166, filled, 12, ACCENT);
            }
            line.append(b"Overall progress ~");
            line.unsigned(u32::from(view.percent));
            line.push(b'%');
            self.color(TEXT);
            self.caption(Op::Text, 188, &line);
            line.clear();
        }
        if let Some(percent) = view.transfer {
            line.append(b"Received ");
            line.unsigned(status.received_bytes / 1024);
            line.append(b" / ");
            line.unsigned(status.size_bytes / 1024);
            line.append(b" KiB (");
            line.unsigned(u32::from(percent));
            line.append(b"%)");
        } else if failed && status.error[0] != 0 {
            self.color(ERROR);
            line.append(b"Error: ");
            line.append(&status.error[..63]);
        } else {
            self.color(TEXT);
        }
        self.wrap(&line.bytes, 216, 12, 4);
    }
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
extern "C" fn coffee_test_overlay(canvas: &mut Canvas<'_>, status: &UploadStatus) {
    if let Some(view) = status.view() {
        canvas.overlay(status, view);
    }
}
