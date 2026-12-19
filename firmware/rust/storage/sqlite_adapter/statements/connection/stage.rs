//! PSRAM is a zeroed, aligned Stage allocation. Applying an event pins
//! this allocation until the last receipt, even across a fatal VFS error.
use super::{DB, Handle, MISUSE, Store};
use crate::{
    snapshots::{ShotEvent, ShotLoss},
    storage::admission::Stage,
};

unsafe extern "C" {
    fn coffee_sqlite_vfs_error_scope_begin();
    fn coffee_sqlite_vfs_error_scope_end();
}

impl Store {
    pub(in crate::storage) fn error_scope<T>(&mut self, call: impl FnOnce(&mut Self) -> T) -> T {
        unsafe {
            coffee_sqlite_vfs_error_scope_begin();
        }
        let value = call(self);
        unsafe {
            coffee_sqlite_vfs_error_scope_end();
        }
        value
    }
}

impl Store {
    #[cfg(any(target_arch = "xtensa", feature = "delivery-host"))]
    #[inline(always)]
    pub(in crate::storage) fn apply(
        &mut self,
        event: Option<&ShotEvent>,
        loss: Option<&ShotLoss>,
    ) -> i32 {
        // The task and owner pair is checked for each admission.
        unsafe { coffee_db_apply(self.task, self.owner, event, loss) }
    }
}

#[inline(never)]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_db_apply(
    task: Handle,
    owner: Handle,
    event: Option<&ShotEvent>,
    loss: Option<&ShotLoss>,
) -> i32 {
    let mut store = Store { task, owner };
    let Some(loan) = DB.access(task, owner, |s| {
        if s.busy() {
            return Err(5);
        }
        let Some(stage) = s.available_stage() else {
            return Ok(None);
        };
        if !s.admit() {
            return Err(5);
        }
        Ok(Some(stage.cast::<Stage>()))
    }) else {
        return MISUSE;
    };
    match loan {
        Err(code) => code,
        Ok(None) => store.run_admission(None, event, loss),
        Ok(Some(mut stage)) => {
            // SAFETY: the session marks this loan active before returning
            // the pointer. Neither close nor a nested caller can obtain it.
            let rc = store.run_admission(Some(unsafe { stage.as_mut() }), event, loss);
            super::super::cleanup(task, owner, true);
            rc
        }
    }
}

impl Store {
    pub(in crate::storage) fn pending_shot(&self, id: &[u8]) -> Option<bool> {
        DB.access(self.task, self.owner, |s| {
            // SAFETY: no mutable Stage loan exists and the session is borrowed.
            s.available_stage()
                .map(|stage| unsafe { stage.cast::<Stage>().as_ref() }.pending(id))
        })
        .flatten()
    }
}
