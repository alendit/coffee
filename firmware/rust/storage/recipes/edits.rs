//! Validate an edit before taking a write transaction. Commit the new
//! immutable revision, profile chunks and current pointer together.
use super::*;
use crate::recorder::same_id;

impl RecipeFields {
    fn normalize(&mut self, profile: Option<&Profile<'_>>) -> bool {
        if self.preinfusion_enabled == 0
            && self.preinfusion_start_percent == 0
            && self.preinfusion_target_pressure_mbar == 0
            && self.bloom_duration_s == 0.0
        {
            self.preinfusion_start_percent = 30;
            self.preinfusion_target_pressure_mbar = 3000;
            self.bloom_duration_s = 5.0;
        }
        let optional = profile.is_some();
        if !entity(&self.id)
            || same_id(&self.id, b"unspecified\0")
            || !text(&self.name, false)
            || !text(&self.coffee_kind, optional)
            || !text(&self.coffee_beans, optional)
            || !(0.0..=100.0).contains(&self.coffee_weight_g)
            || self.grind_number > 31
            || !matches!(self.grind_letter, 0 | b'A'..=b'I')
            || !(0.0..=600.0).contains(&self.target_time_s)
            || !(0.0..=2000.0).contains(&self.target_output_g)
            || !(0.0..=150.0).contains(&self.target_temperature_c)
            || self.pump_strength_percent > 100
            || self.preinfusion_enabled > 1
            || !(1..=100).contains(&self.preinfusion_start_percent)
            || !(100..=11000).contains(&self.preinfusion_target_pressure_mbar)
            || !(0.1..=30.0).contains(&self.bloom_duration_s)
            || !(0.0..=30.0).contains(&self.pressurized_bloom_duration_s)
        {
            return false;
        }
        match profile {
            None => {
                self.coffee_weight_g > 0.0
                    && self.grind_number > 0
                    && self.grind_letter != 0
                    && self.target_time_s > 0.0
                    && self.target_output_g > 0.0
            }
            Some(p) => {
                self.preinfusion_enabled == 0
                    && !p.source.is_empty()
                    && p.source.len() <= MAX_TEXT
                    && ((p.kind == u32::from(DRAFT) && p.program.version == 0)
                        || (p.kind == u32::from(STAGES)
                            && coffee_profile_program_valid(Some(p.program))))
            }
        }
    }

    fn bind(&self, row: &mut Cursor<'_>) {
        row.text(3, &self.name);
        row.text(4, &self.coffee_kind);
        row.text(5, &self.coffee_beans);
        row.real(6, self.coffee_weight_g);
        row.int(7, self.grind_number.into());
        row.text(8, &[self.grind_letter, 0]);
        row.real(9, self.target_time_s);
        row.real(10, self.target_output_g);
        if self.target_temperature_c > 0.0 {
            row.real(11, self.target_temperature_c);
        }
        row.int(12, self.pump_strength_percent.into());
        row.int(13, self.preinfusion_enabled.into());
        row.int(14, self.preinfusion_start_percent.into());
        row.int(15, self.preinfusion_target_pressure_mbar.into());
        row.real(16, self.bloom_duration_s);
        row.real(17, self.pressurized_bloom_duration_s);
    }
}

const CREATE: &CStr = c"INSERT INTO recipes(id,current_revision,archived,is_unspecified) \
    VALUES(?,1,0,0)";
const ADVANCE: &CStr =
    c"UPDATE recipes SET current_revision=? WHERE id=? AND current_revision=? AND \
    archived=0";
const ARCHIVE: &CStr = c"UPDATE recipes SET archived=1 WHERE id=? AND current_revision=?";
const RESET: &CStr = c"UPDATE selected_recipe SET recipe_id='unspecified',revision=1 WHERE \
    singleton=1 AND recipe_id=?";

impl Store {
    fn insert_revision(
        &mut self,
        fields: &RecipeFields,
        revision: u32,
        profile: Option<&Profile<'_>>,
    ) -> Result {
        self.statement(
            c"INSERT INTO recipe_revisions(recipe_id,revision,name,coffee_kind,\
        coffee_beans,coffee_weight_g,grind_number,grind_letter,target_time_s,\
        target_output_g,target_temperature_c,pump_strength_percent,\
        preinfusion_enabled,preinfusion_start_percent,\
        preinfusion_target_pressure_mbar,bloom_duration_s,\
        pressurized_bloom_duration_s,profile_kind,stage_count,profile_program,\
        created_monotonic_us) VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,0)",
            c"prepare recipe revision",
            c"insert recipe revision",
            |row| {
                row.key(&fields.id, revision);
                fields.bind(row);
                row.int(18, profile.map_or(0, |p| p.kind.into()));
                row.int(19, profile.map_or(0, |p| p.program.count.into()));
                if let Some(p) = profile.filter(|p| p.kind == u32::from(STAGES)) {
                    row.blob(20, p.program.wire());
                }
                row.write()
            },
        )?;
        let Some(profile) = profile else {
            return Ok(());
        };
        self.statement(
            c"INSERT INTO recipe_profile_text_chunks VALUES(?,?,?,?)",
            c"prepare recipe profile source",
            c"insert recipe profile source",
            |row| {
                for (index, chunk) in profile.source.chunks(TEXT_CHUNK).enumerate() {
                    row.key(&fields.id, revision);
                    row.int(3, index as i64);
                    row.blob(4, chunk);
                    row.repeat()?;
                }
                Ok(())
            },
        )
    }

    fn expect_current(&mut self, id: &[u8], expected: u32, revising: bool) -> Result<bool> {
        let (current, archived) = self.current(id)?;
        if revising && archived {
            return Err(self.error(c"archived recipes cannot be revised", CONSTRAINT));
        }
        if expected != current {
            return Err(self.error(c"recipe revision conflict", CONSTRAINT));
        }
        Ok(archived)
    }

    pub(in crate::storage) fn edit<'a>(
        &mut self,
        fields: &mut RecipeFields,
        profile: Option<&Profile<'_>>,
        create: bool,
        out: &'a mut MaybeUninit<Recipe>,
    ) -> Result<&'a mut Recipe> {
        let expected = fields.expected_revision;
        if create != (expected == 0) || !fields.normalize(profile) {
            return Err(MISUSE);
        }
        self.error(c"", 0);
        let id = &fields.id;
        let next = expected.wrapping_add(1);
        self.write_transaction(|db| {
            if create {
                db.statement(CREATE, c"prepare recipe creation", c"create recipe", |q| {
                    q.text(1, id);
                    q.write()
                })?;
            } else {
                db.expect_current(id, expected, true)?;
            }
            db.insert_revision(fields, next, profile)?;
            if !create {
                db.statement(
                    ADVANCE,
                    c"prepare recipe revision update",
                    c"update recipe revision",
                    |q| {
                        q.int(1, next.into());
                        q.text(2, id);
                        q.int(3, expected.into());
                        q.write()
                    },
                )?;
                if db.changes() != 1 {
                    return Err(db.failed(c"update recipe revision", CONSTRAINT));
                }
            }
            Ok(())
        })?;
        self.revision(id, next, out)
    }

    pub(in crate::storage) fn archive(&mut self, id: &[u8], expected: u32) -> Result {
        if expected == 0 || same_id(id, b"unspecified\0") {
            return Err(MISUSE);
        }
        self.error(c"", 0);
        self.write_transaction(|db| {
            if db.expect_current(id, expected, false)? {
                return Ok(());
            }
            db.statement(ARCHIVE, c"prepare recipe archive", c"archive recipe", |q| {
                q.key(id, expected);
                q.write()
            })?;
            db.statement(
                RESET,
                c"prepare archived recipe selection reset",
                c"reset archived selection",
                |q| {
                    q.text(1, id);
                    q.write()
                },
            )
        })
    }
    pub(in crate::storage) fn select<'a>(
        &mut self,
        id: &[u8],
        revision: u32,
        out: &'a mut MaybeUninit<Recipe>,
        program: Option<&mut Program>,
    ) -> Result<&'a mut Recipe> {
        if revision == 0 {
            return Err(MISUSE);
        }
        self.error(c"", 0);
        // Do not publish even a valid revision until the update commits.
        let mut candidate = MaybeUninit::uninit();
        let selected = self.detail_recipe(id, revision, &mut candidate)?;
        if selected.archived != 0 {
            return Err(self.error(c"archived recipe cannot be selected", CONSTRAINT));
        }
        if selected.profile_kind == DRAFT {
            return Err(self.error(c"draft recipe cannot be selected", CONSTRAINT));
        }
        if let Some(program) = program {
            self.load_program(selected, program)?;
        }
        self.write_transaction(|db| {
            db.statement(
                c"UPDATE selected_recipe SET recipe_id=?,revision=? WHERE singleton=1",
                c"prepare recipe selection",
                c"select recipe",
                |q| {
                    q.key(id, revision);
                    q.write()
                },
            )?;
            if db.changes() != 1 {
                return Err(NOT_FOUND);
            }
            Ok(())
        })?;
        Ok(out.write(*selected))
    }
}
