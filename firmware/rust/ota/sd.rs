//! SD recovery borrows one workspace for the full boot transaction.
//! No erase before both files pass validation. No boot selection until a
//! verified partition and its journal intent agree.
#![forbid(unsafe_code)]
use super::{
    Step,
    identity::Scanner,
    image, image_adapter as file, media,
    path::Path,
    record::{Id, Record},
    recover, sd_adapter as io,
    usb::hex,
};
use core::{ffi::CStr, mem::MaybeUninit};

pub(super) type Block = [MaybeUninit<u8>; 16384];
pub(super) struct Workspace {
    path: Path,
    checks: image::Checks,
    diagnostic: media::Diagnostic,
}
impl Workspace {
    pub(super) const EMPTY: Self = Self {
        path: Path::EMPTY,
        checks: image::Checks::EMPTY,
        diagnostic: media::Diagnostic::EMPTY,
    };
}
struct Recovery<'a> {
    report: &'a mut super::report::Report,
    readback: &'a mut Record,
    space: &'a mut Workspace,
    block: &'a mut Block,
    active: media::Active,
    detail: Option<&'static CStr>,
}

#[derive(Clone, Copy)]
enum Image {
    Candidate,
    Backup,
}
impl Image {
    fn info(self, r: &Record) -> (u32, &Id, &Id) {
        match self {
            Self::Candidate => (
                u32::from_le_bytes(r.candidate_bytes),
                &r.candidate_digest,
                &r.candidate,
            ),
            Self::Backup => (r.backup_size(), &r.backup_digest, &r.previous),
        }
    }
    fn path<'a>(self, path: &'a mut Path, r: &Record) -> file::Path<'a> {
        match self {
            Self::Candidate => path.set(&r.transaction, b".candidate"),
            Self::Backup => path.backup(&r.transaction),
        }
        file::Path::new(path)
    }
    fn phase(
        self,
        report: &mut super::report::Report,
        candidate: &'static CStr,
        backup: &'static CStr,
    ) {
        report.phase(match self {
            Self::Candidate => candidate,
            Self::Backup => backup,
        })
    }
}

// Every read advances by one 16 KiB block except for the final partial
// block. Delay at each completed 64 KiB boundary across a pass.
fn progress(offset: u32) {
    if offset & 65535 == 0 {
        file::yield_image();
    }
}

impl Recovery<'_> {
    #[inline(never)]
    fn check(&mut self, img: Image, r: &Record) -> bool {
        img.phase(self.report, c"verify-candidate-file", c"verify-backup-file");
        let (size, digest, id) = img.info(r);
        self.detail = image::verify(
            img.path(&mut self.space.path, r),
            size,
            Some(digest),
            Some(id),
            self.block,
            &mut self.space.checks,
        )
        .err();
        img.phase(
            self.report,
            c"verify-candidate-file-done",
            c"verify-backup-file-done",
        );
        self.detail.is_none()
    }

    #[inline(never)]
    fn copy(&mut self, img: Image, r: &Record) -> bool {
        img.phase(self.report, c"copy-candidate-main", c"copy-backup-main");
        let (size, ..) = img.info(r);
        let Some(mut file) = img.path(&mut self.space.path, r).open() else {
            return false;
        };
        let Some(mut writer) = io::Writer::begin(size) else {
            return false;
        };
        let mut offset = 0;
        while offset < size {
            let count = (size - offset).min(self.block.len() as u32) as usize;
            let Some(bytes) = self
                .block
                .get_mut(..count)
                .and_then(|block| file.read(block))
            else {
                break;
            };
            if !writer.write(bytes) {
                break;
            }
            offset += count as u32;
            progress(offset);
        }
        // As in the installed recovery image, a read-only close after all
        // bytes were written does not override the ESP verification result.
        drop(file);
        if offset != size {
            // Drop aborts the writer after closing the source.
            return false;
        }
        let ok = writer.end();
        img.phase(
            self.report,
            c"copy-candidate-main-done",
            c"copy-backup-main-done",
        );
        ok
    }

    #[inline(never)]
    fn verify(&mut self, img: Image, r: &Record) -> bool {
        img.phase(self.report, c"verify-candidate-main", c"verify-backup-main");
        let (size, digest, id) = img.info(r);
        if io::verified_size() != size {
            return false;
        }
        let Some(mut hash) = self.space.checks.contexts[0].start() else {
            return false;
        };
        let mut offset = 0;
        while offset < size {
            let Some(bytes) = io::read(offset, size - offset, self.block) else {
                return false;
            };
            if !hash.update(bytes) {
                return false;
            }
            offset += bytes.len() as u32;
            progress(offset);
        }
        hash.finish().is_some_and(|got| &hex(&got) == digest)
            && release(&mut self.space.checks.scanner, self.block, size).matches(id)
    }

    fn perform(&mut self, step: Step, r: &Record) -> bool {
        use Image::*;
        match step {
            Step::CheckCandidate => self.check(Candidate, r),
            Step::CheckBackup => self.check(Backup, r),
            Step::WriteCandidate => self.copy(Candidate, r),
            Step::WriteBackup => self.copy(Backup, r),
            Step::VerifyCandidate => self.verify(Candidate, r),
            Step::VerifyBackup => self.verify(Backup, r),
            Step::SelectSlot => io::select(),
            _ if step.journal() => {
                self.report.phase(c"persist-journal");
                if let Err((slot, code)) = self.active.commit(r, self.readback) {
                    io::failed(slot, r, code);
                    return false;
                }
                true
            }
            _ => false,
        }
    }
}

#[inline(never)]
fn release<'a>(scanner: &'a mut Scanner, block: &mut Block, size: u32) -> &'a Scanner {
    let mut offset = 0;
    *scanner = Scanner::EMPTY;
    while offset < size {
        let Some(bytes) = io::read(offset, size - offset, block) else {
            break;
        };
        offset += bytes.len() as u32;
        progress(offset);
        scanner.feed(bytes);
        if scanner.found() {
            break;
        }
    }
    scanner
}

pub(super) struct Receipt {
    pub(super) code: i32,
    pub(super) detail: Option<&'static CStr>,
}
pub(super) fn run(
    report: &mut super::report::Report,
    space: &mut Workspace,
    block: &mut Block,
    slots: &mut MaybeUninit<([Record; 2], Record)>,
) -> Result<Receipt, &'static CStr> {
    if !io::directory() {
        return Err(c"cannot create SD transaction directory");
    }
    report.phase(c"journal-load");
    let (records, readback) = io::initialize(slots);
    let active = media::load(media::FIRST, media::SECOND, records, &mut space.diagnostic);
    if active == media::Active::Absent {
        return Err(c"no valid durable OTA journal; cannot claim rollback");
    };
    let [a, b] = records;
    let (current, next) = if active == media::Active::First {
        (a, b)
    } else {
        (b, a)
    };
    report.phase(c"journal-loaded");
    io::loaded(current);
    let slot = io::state();
    report.phase(c"main-inspection");
    let id = release(&mut space.checks.scanner, block, io::verified_size());
    report.phase(c"main-inspected");
    report.phase(c"transaction-step");
    let plan = recover(
        current.phase,
        slot,
        id.matches(&current.candidate),
        id.matches(&current.previous),
    );
    let mut recovery = Recovery {
        report,
        readback,
        space,
        block,
        active,
        detail: None,
    };
    let result = plan.execute(current, next, |step, r| recovery.perform(step, r));
    recovery.report.phase(c"transaction-step-result");
    Ok(Receipt {
        code: result,
        detail: recovery.detail,
    })
}
