//! The storage task borrows a sealed capture. Emit the V1 header, the
//! original decision/command order and the terminal posterior atomically.
#![forbid(unsafe_code)]
use super::sqlite_adapter::{Cursor, Store};
use crate::{
    recorder::same_id,
    snapshots::{
        CommandWire, DebugPage, DebugSlot, DebugSnapshot, DecisionWire, PumpDebug, PumpReceipt,
        SnapshotWire,
    },
};
use core::{ffi::CStr, mem::offset_of};

const VERSION: u16 = 1;
const READY: u8 = 2;
const STAGED: u16 = 1 << 8;
const MISUSE: i32 = 21;
const CORRUPT: i32 = 11;
type Result = core::result::Result<(), i32>;
const INSERT: &CStr = c"INSERT INTO main.shot_flow_debug_events(shot_id,event_sequence,\
    event_at_us,kind,format_version,payload) VALUES(?,?,?,?,?,?)";
const PAGE: &CStr = c"SELECT event_sequence,event_at_us,kind,format_version,payload \
    FROM shot_flow_debug_events WHERE shot_id=? ORDER BY event_sequence LIMIT ? OFFSET ?";

impl PumpDebug {
    fn record(&self) -> DecisionWire {
        DecisionWire {
            format_version: VERSION,
            flags: self.flags,
            sequence: self.sequence,
            pressure_sequence: self.pressure_sequence,
            scale_sequence: self.scale_sequence,
            independent_observations: self.independent_observations,
            decision_us: self.decision_us,
            pressure_received_us: self.pressure_received_us,
            scale_received_us: self.scale_received_us,
            pressure_mbar: self.pressure_mbar,
            weight_cg: self.weight_cg,
            reported_flow_cg_s: self.reported_flow_cg_s,
            target_flow_g_s: self.target_flow_g_s,
            predicted_flow_g_s: self.predicted_flow_g_s,
            target_drive_percent: self.target_drive_percent,
            observed_prediction_error_g_s: self.observed_prediction_error_g_s,
            desired_percent: self.desired_percent,
            acknowledged_percent: self.acknowledged_percent,
            flow_error_percent: self.flow_error_percent,
            stage: self.stage,
            profile_pump: self.profile_pump,
            forecast_bar: self.forecast_bar,
            preview_bar: self.preview_bar,
            shadow_drive_percent: self.shadow_drive_percent,
        }
    }
}
impl PumpReceipt {
    fn record(&self) -> CommandWire {
        CommandWire {
            format_version: VERSION,
            flags: self.reserved.into(),
            sequence: self.sequence,
            desired_generation: self.desired_generation,
            sent_us: self.sent_us,
            acknowledged_us: self.acknowledged_us,
            retry_deadline_us: self.retry_deadline_us,
            finished_us: self.finished_us,
            percent: self.percent,
            result: self.result,
            interface_mode: self.interface_mode,
        }
    }
}

impl Cursor<'_> {
    fn append(&mut self, id: &[u8], sequence: u32, at: u64, kind: u8, payload: &[u8]) -> Result {
        let at = i64::try_from(at).map_err(|_| MISUSE)?;
        self.text(1, id);
        self.int(2, sequence.into());
        self.int(3, at);
        self.int(4, kind.into());
        self.int(5, VERSION.into());
        self.blob(6, payload);
        self.repeat()
    }

    fn snapshot(&mut self, s: &DebugSnapshot, terminal: Option<&DebugSlot>) -> Result {
        let (seq, kind, d, c) = match terminal {
            None => (0, 1, 0, 0),
            Some(slot) => (
                slot.next_sequence,
                4,
                slot.dropped_decisions,
                slot.dropped_commands,
            ),
        };
        let row: SnapshotWire = s.record(d, c);
        self.append(&s.shot_id, seq, s.captured_us, kind, row.payload())
    }
    fn decision(&mut self, id: &[u8], d: &PumpDebug) -> Result {
        let row = d.record();
        let data = row.payload();
        let payload = if d.flags & STAGED != 0 {
            data
        } else {
            data.get(..offset_of!(DecisionWire, stage)).ok_or(MISUSE)?
        };
        self.append(id, d.sequence, d.decision_us, 2, payload)
    }
    // A command payload and a full model snapshot are never needed
    // together. Keep each wire allocation in its own call frame.
    #[inline(never)]
    fn command(&mut self, id: &[u8], c: &PumpReceipt) -> Result {
        self.append(id, c.sequence, c.finished_us, 3, c.record().payload())
    }
}

impl Store {
    pub(super) fn write_debug(&mut self, slot: &DebugSlot) -> Result {
        let a = &slot.start_snapshot;
        let b = &slot.end_snapshot;
        let id = &a.shot_id;
        if slot.state != READY
            || slot.end_snapshot_valid == 0
            || a.format_version != VERSION
            || b.format_version != VERSION
            || !super::recipes::text(id, false)
            || !same_id(id, &b.shot_id)
        {
            return Err(MISUSE);
        }
        let mut decisions = slot
            .decisions
            .get(..slot.decision_count as usize)
            .ok_or(MISUSE)?;
        let mut commands = slot
            .commands
            .get(..slot.command_count as usize)
            .ok_or(MISUSE)?;
        let pending = self.pending_shot(id).ok_or(12)?;
        let rc = self.debug_owner(id, pending);
        if rc != 0 {
            return Err(rc);
        }
        self.write_transaction(|db| {
            db.statement(
                INSERT,
                c"prepare flow debug batch insert",
                c"write shot flow debug record",
                |row| {
                    row.snapshot(a, None)?;
                    // Both streams are monotone. Compare the next two entries
                    // without sorting or allocating another capture buffer.
                    loop {
                        match (decisions.split_first(), commands.split_first()) {
                            (Some((d, rest)), Some((c, _))) if d.sequence < c.sequence => {
                                row.decision(id, d)?;
                                decisions = rest;
                            }
                            (_, Some((c, rest))) => {
                                row.command(id, c)?;
                                commands = rest;
                            }
                            (Some((d, rest)), None) => {
                                row.decision(id, d)?;
                                decisions = rest;
                            }
                            (None, None) => break,
                        }
                    }
                    row.snapshot(b, Some(slot))
                },
            )
        })
    }

    pub(super) fn debug_page(
        &mut self,
        id: &[u8],
        offset: u32,
        limit: u16,
        page: &mut DebugPage,
    ) -> Result {
        if offset > 100_000 || limit == 0 || usize::from(limit) > page.records.len() {
            return Err(25);
        }
        self.statement(
            c"SELECT 1 FROM shots WHERE id=?",
            c"check flow debug owner",
            c"check flow debug owner",
            |q| {
                q.text(1, id);
                q.next()?.then_some(()).ok_or(12)
            },
        )?;
        self.statement(
            PAGE,
            c"prepare shot flow debug page",
            c"read shot flow debug page",
            |q| {
                q.text(1, id);
                q.int(2, i64::from(limit) + 1);
                q.int(3, offset.into());
                for record in page.records.iter_mut().take(limit.into()) {
                    if !q.next()? {
                        page.eof = 1;
                        break;
                    }
                    if q.column(3) != i64::from(VERSION) {
                        return Err(CORRUPT);
                    }
                    record.sequence = q.column(0) as u64;
                    record.at_us = q.column(1) as u64;
                    record.kind = q.column(2) as u8;
                    record.format_version = VERSION as u8;
                    let data = q.bytes(4);
                    if data.is_empty() || data.len() > record.payload.len() {
                        return Err(CORRUPT);
                    }
                    record.payload_length = data.len() as u16;
                    for (to, from) in record.payload.iter_mut().zip(data) {
                        *to = *from;
                    }
                    page.count += 1;
                }
                if page.count == limit {
                    page.eof = u8::from(!q.next()?);
                }
                Ok(())
            },
        )?;
        page.next_offset = offset + u32::from(page.count);
        Ok(())
    }
}
