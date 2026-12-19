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

impl Caption {
    fn discard(&mut self, count: usize) {
        if count == 0 {
            return;
        }
        self.len = self.len.saturating_sub(count);
        for i in 0..=self.len {
            let value = self.bytes.get(i + count).copied().unwrap_or(0);
            if let Some(byte) = self.bytes.get_mut(i) {
                *byte = value;
            }
        }
    }
}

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

    // The driver consumes a NUL-terminated caption synchronously. Temporarily
    // terminate each measured prefix and keep the unprinted suffix in place.
    fn prefix(&mut self, op: Op, y: i32, line: &mut Caption, end: usize) -> i32 {
        let Some(next) = line.bytes.get_mut(end) else {
            return self.caption(op, y, line);
        };
        let saved = core::mem::take(next);
        let result = self.caption(op, y, line);
        if let Some(next) = line.bytes.get_mut(end) {
            *next = saved;
        }
        result
    }

    #[inline(never)]
    fn wrap(&mut self, line: &mut Caption, y: i32, step: i32, rows: i32) {
        let width = i32::from(self.width) - 24;
        for row in 0..rows {
            let spaces = line.bytes.iter().take_while(|&&b| b == b' ').count();
            line.discard(spaces);
            if line.len == 0 {
                break;
            }
            let mut space = 0;
            let mut end = line.len;
            let mut consumed = end;
            for i in 0..line.len {
                let Some(&byte) = line.bytes.get(i) else {
                    break;
                };
                if byte == b'\n' {
                    end = i;
                    consumed = i + 1;
                    break;
                }
                if self.prefix(Op::Measure, 0, line, i + 1) > width {
                    end = if space != 0 { space } else { i.max(1) };
                    consumed = end + usize::from(space != 0);
                    break;
                }
                if byte == b' ' {
                    space = i;
                }
            }
            self.prefix(Op::Text, y + row * step, line, end);
            line.discard(consumed);
        }
        line.clear();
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
        let mut line = Caption::default();
        line.append(phase);
        self.wrap(&mut line, 70, 14, 2);
        self.font(9);
        self.color(MUTED);
        let note: &[u8] = match view.phase {
            Installing => b"Checking and flashing; device will restart",
            Confirming => b"Waiting for a healthy boot confirmation",
            Restoring => b"Checking the restored firmware",
            _ => b"",
        };
        line.append(note);
        self.wrap(&mut line, 102, 12, 2);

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
        self.wrap(&mut line, 216, 12, 4);
    }
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
extern "C" fn coffee_test_overlay(canvas: &mut Canvas<'_>, status: &UploadStatus) {
    if let Some(view) = status.view() {
        canvas.overlay(status, view);
    }
}
