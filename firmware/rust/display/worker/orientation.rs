//! Apply a detached request from the display task. The UI lock protects
//! sprite replacement. No panel operation runs under the data-plane lock.
#![forbid(unsafe_code)]
use super::{Operation::*, Panel};
use crate::display::rotation::Geometry;

#[derive(Default)]
#[repr(C)]
pub(super) struct Turn {
    generation: u32,
    requested: u8,
    previous: u8,
    pub(super) touch: bool,
    paused: bool,
    width: i32,
    height: i32,
}

impl Turn {
    pub(super) fn prepare(&mut self) {
        self.requested = crate::display::rotation_adapter::initial();
    }

    pub(super) fn opened(&self) -> bool {
        crate::display::rotation_adapter::open(self.requested, self.width, self.height)
    }
}

impl Panel<'_> {
    pub(super) fn orient(&mut self) -> Option<bool> {
        self.perform(Inspect)?;
        let change = &self.turn.orientation;
        if !self.turn.result || (change.touch && !change.paused) {
            return Some(false);
        }
        self.perform(LockUi)?;
        if !self.turn.result {
            return Some(false);
        }
        let result = self.replace_canvas();
        self.perform(UnlockUi)?;
        if !result? {
            return Some(false);
        }
        super::super::capture_adapter::rotate(self.turn.orientation.generation);
        self.perform(PushBlank)?;
        crate::wake_adapter::ui();
        Some(true)
    }

    fn replace_canvas(&mut self) -> Option<bool> {
        // The touch worker may have started or the workspace may have
        // replaced the token while we were acquiring the UI lock.
        self.perform(Begin)?;
        if !self.turn.result {
            return Some(false);
        }
        self.perform(Configure)?;
        let turn = &self.turn.orientation;
        let wanted = Geometry::new(turn.requested, 0);
        let valid =
            turn.width == i32::from(wanted.width) && turn.height == i32::from(wanted.height);
        if valid {
            self.perform(Allocate)?;
        }
        if !valid || !self.turn.result {
            // Recover the last committed geometry, even if a newer
            // request arrived during allocation. The completion token
            // belongs to the failed operation until Reject publishes it.
            self.perform(Restore)?;
            let turn = &mut self.turn.orientation;
            let old = Geometry::new(turn.previous, 0);
            turn.width = i32::from(old.width);
            turn.height = i32::from(old.height);
            self.perform(Allocate)?;
            self.perform(Reject)?;
            return Some(false);
        }
        self.perform(Clear)?;
        self.perform(Commit)?;
        Some(true)
    }
}
