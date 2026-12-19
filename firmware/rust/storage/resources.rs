//! Two detached PSRAM rows. Only the storage task owns a row being
//! written. A producer may reuse its input immediately after submission.
#![forbid(unsafe_code)]
use super::{
    file_adapter::File,
    logs,
    request_adapter::now,
    resource_adapter::{Row, locked},
};
use crate::snapshots::DataPlaneStatus;
use core::ffi::CStr;

pub(super) const ROW_BYTES: usize = 2048;
const FILE_LIMIT: u64 = 4 * 1024 * 1024;
const TOTAL_LIMIT: u64 = 2 * FILE_LIMIT;
const CURRENT: &CStr = c"/sd/coffee-logs/resource-history.jsonl";
const PREVIOUS: &CStr = c"/sd/coffee-logs/resource-history-previous.jsonl";
type Error = &'static CStr;

struct Rows(Option<Row>, Option<Row>);
impl Rows {
    const EMPTY: Self = Self(None, None);

    fn pop(&mut self) -> Option<Row> {
        let row = self.0.take();
        self.0 = self.1.take();
        row
    }
    fn push(&mut self, row: Row) {
        // Only two rows exist. A loan always leaves room for its return.
        if self.0.is_none() {
            self.0 = Some(row);
        } else {
            debug_assert!(self.1.is_none());
            self.1 = Some(row);
        }
    }
    fn depth(&self) -> u32 {
        u32::from(self.0.is_some()) + u32::from(self.1.is_some())
    }
}

pub(super) struct Pool {
    free: Rows,
    ready: Rows,
    published: bool,
    state: u8,
    high: u32,
    dropped: u32,
    errors: u32,
    written: u32,
    recovered: u32,
    last_us: u64,
    max_us: u64,
    error: Option<Error>,
}
impl Pool {
    pub(super) const EMPTY: Self = Self {
        free: Rows::EMPTY,
        ready: Rows::EMPTY,
        published: false,
        state: 0,
        high: 0,
        dropped: 0,
        errors: 0,
        written: 0,
        recovered: 0,
        last_us: 0,
        max_us: 0,
        error: None,
    };

    pub(super) fn snapshot(&self, out: &mut DataPlaneStatus) {
        out.resource_history_state = self.state;
        out.resource_history_queue_depth = self.ready.depth();
        out.resource_history_queue_high_water = self.high;
        out.resource_history_dropped = self.dropped;
        out.resource_history_errors = self.errors;
        out.resource_history_rows = self.written;
        out.resource_history_recovered_tails = self.recovered;
        out.resource_history_last_write_us = self.last_us;
        out.resource_history_max_write_us = self.max_us;
        out.resource_history_error.fill(0);
        if let Some(error) = self.error {
            for (dst, src) in out
                .resource_history_error
                .iter_mut()
                .take(63)
                .zip(error.to_bytes())
            {
                *dst = *src;
            }
        }
    }

    fn publish(&mut self) {
        self.published |= self.free.depth() == 2;
    }

    fn take(&mut self) -> Option<Row> {
        if self.published {
            if let Some(row) = self.free.pop() {
                return Some(row);
            }
            self.error = Some(c"resource queue is full");
        } else {
            self.error = Some(c"resource queue is unavailable");
        }
        self.dropped = self.dropped.wrapping_add(1);
        None
    }

    fn finish(&mut self, result: Result<bool, Error>, elapsed: Option<u64>) {
        if let Some(us) = elapsed {
            self.last_us = us;
            self.max_us = self.max_us.max(us);
        }
        match result {
            Ok(recovered) => {
                self.written = self.written.wrapping_add(1);
                self.recovered = self.recovered.wrapping_add(u32::from(recovered));
                self.state = 1;
                self.error = None;
            }
            Err(error) => {
                self.dropped = self.dropped.wrapping_add(1);
                self.errors = self.errors.wrapping_add(1);
                self.error = Some(error);
            }
        }
    }
}

// Boot serializes setup and rollback. The workspace cannot check out
// a row until storage task creation has committed the handoff.
#[inline(never)]
pub(crate) fn prepare() {
    if locked(|pool| pool.free.0.is_some() || pool.published) {
        return;
    }
    let first = Row::allocate();
    let second = Row::allocate();
    match (first, second) {
        (Some(a), Some(b)) => locked(|pool| {
            pool.free = Rows(Some(a), Some(b));
            pool.state = 1;
            pool.error = None;
        }),
        (a, b) => {
            if let Some(row) = a.or(b) {
                row.free();
            }
            locked(|pool| {
                pool.state = 2;
                pool.errors = pool.errors.wrapping_add(1);
                pool.error = Some(c"resource queue allocation failed");
            });
        }
    }
}

pub(crate) fn publish() {
    locked(Pool::publish);
}

#[inline(never)]
pub(crate) fn rollback() {
    let mut rows = locked(|pool| {
        if pool.published {
            Rows::EMPTY
        } else {
            core::mem::replace(&mut pool.free, Rows::EMPTY)
        }
    });
    while let Some(row) = rows.pop() {
        row.free();
    }
}

pub(super) fn submit(line: &[u8]) -> u8 {
    if line.len() > ROW_BYTES || line.last() != Some(&b'\n') {
        return 2;
    }
    let Some(mut row) = locked(Pool::take) else {
        return 0;
    };
    row.copy(line);
    locked(|pool| {
        pool.ready.push(row);
        pool.high = pool.high.max(pool.ready.depth());
    });
    1
}

#[inline(never)]
pub(super) fn drain(mounted: bool, scratch: &mut super::log_adapter::Arena) -> bool {
    let Some(row) = locked(|pool| pool.ready.pop()) else {
        return false;
    };
    super::health::operation(c"resource-history");
    let (result, elapsed) = if mounted {
        let start = now();
        let result = append(row.bytes());
        (result, Some(now().wrapping_sub(start)))
    } else {
        (Err(c"storage is unavailable"), None)
    };
    locked(|pool| pool.finish(result, elapsed));
    if result.is_ok() {
        logs::refresh(scratch);
    }
    // Preserve backpressure until the catalog reflects the completed write.
    locked(|pool| pool.free.push(row));
    true
}

#[inline(never)]
fn sync(file: File) -> bool {
    let flushed = file.flush();
    let synced = flushed && file.sync();
    file.close() && synced
}

#[inline(never)]
fn recover() -> Result<bool, Error> {
    let Some(mut file) = File::open(CURRENT, c"r+b").map_err(|_| c"resource tail open failed")?
    else {
        return Ok(false);
    };
    if !file.seek_end() {
        return Err(c"resource tail seek failed");
    }
    let size = file.position().ok_or(c"resource tail size failed")?;
    if size == 0 {
        return Ok(false);
    }
    if !file.seek(size - 1) {
        return Err(c"resource tail seek failed");
    }
    if file.read_byte() == Some(b'\n') {
        return Ok(false);
    }
    // A reset may leave a partial row. Keep its bytes, but terminate
    // the row so the offline reader can skip it without losing the next.
    let repaired = file.seek_end() && file.newline();
    if !sync(file) || !repaired {
        return Err(c"resource tail recovery failed");
    }
    Ok(true)
}

#[inline(never)]
fn rotate() -> Result<(), Error> {
    let bytes = File::stat(CURRENT)
        .ok()
        .map(Option::unwrap_or_default)
        .ok_or(c"resource current stat failed")?;
    if File::remove(PREVIOUS) < 0 {
        return Err(c"resource previous remove failed");
    }
    if bytes != 0 && !File::rename(CURRENT, PREVIOUS) {
        return Err(c"resource rotation rename failed");
    }
    Ok(())
}

#[inline(never)]
fn append(line: &[u8]) -> Result<bool, Error> {
    let recovered = recover()?;
    let current = File::stat(CURRENT)
        .ok()
        .map(Option::unwrap_or_default)
        .ok_or(c"resource current stat failed")?;
    let previous = File::stat(PREVIOUS)
        .ok()
        .map(Option::unwrap_or_default)
        .ok_or(c"resource previous stat failed")?;
    if current > TOTAL_LIMIT - line.len() as u64 {
        return Err(c"resource ring exceeds its byte budget");
    }
    let after = current + line.len() as u64;
    if after > FILE_LIMIT || previous > TOTAL_LIMIT - after {
        rotate()?;
    }
    let mut file = File::open(CURRENT, c"ab")
        .ok()
        .flatten()
        .ok_or(c"resource current open failed")?;
    let written = file.write(line);
    if !sync(file) || !written {
        return Err(c"resource row write or sync failed");
    }
    Ok(recovered)
}
