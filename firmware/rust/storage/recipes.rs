//! Durable, immutable recipe revisions. Selection and archive change only
//! the catalogue, never the active brew program.
#![forbid(unsafe_code)]
use super::sqlite_adapter::{Cursor, Store};
use crate::{
    brew::profile::{Program, coffee_profile_program_valid},
    snapshots::{Recipe, RecipeFields, RecipePage},
};
use core::{ffi::CStr, mem::MaybeUninit};
include!(concat!(env!("OUT_DIR"), "/recipe_constants.rs"));
mod edits;
const NOT_FOUND: i32 = 12;
const TOO_BIG: i32 = 18;
const CONSTRAINT: i32 = 19;
const MISUSE: i32 = 21;
const CORRUPT: i32 = 11;
const VICTORIA: u8 = 0;
pub(super) const STAGES: u8 = 1;
const DRAFT: u8 = 2;
type Result<T = ()> = core::result::Result<T, i32>;

pub(super) struct Profile<'a> {
    pub(super) kind: u32,
    pub(super) program: &'a Program,
    pub(super) source: &'a [u8],
}

pub(super) fn text(value: &[u8], empty: bool) -> bool {
    for (i, &b) in value.iter().enumerate() {
        match b {
            0 => return empty || i != 0,
            1..=31 | 127 => return false,
            _ => (),
        }
    }
    false
}
pub(super) fn entity(value: &[u8]) -> bool {
    for (i, &b) in value.iter().enumerate() {
        match b {
            0 => return i != 0,
            b'a'..=b'z' | b'0'..=b'9' | b'-' | b'_' => (),
            _ => return false,
        }
    }
    false
}

// The joined projection is shared by the library and durable shots.
macro_rules! recipe_query {
    ($prefix:literal,$tail:literal) => {{
        const SQL: &core::ffi::CStr = match core::ffi::CStr::from_bytes_with_nul(
            concat!(
                "SELECT ",
                $prefix,
                "r.id,rr.revision,rr.name,rr.coffee_kind,rr.coffee_beans,",
                "r.is_unspecified,r.archived,rr.coffee_weight_g,rr.grind_number,",
                "rr.grind_letter,rr.target_time_s,rr.target_output_g,",
                "rr.target_temperature_c,rr.pump_strength_percent,",
                "rr.preinfusion_enabled,rr.preinfusion_start_percent,",
                "rr.preinfusion_target_pressure_mbar,rr.bloom_duration_s,",
                "rr.profile_kind,rr.stage_count,rr.pressurized_bloom_duration_s ",
                $tail,
                "\0"
            )
            .as_bytes(),
        ) {
            Ok(sql) => sql,
            Err(_) => panic!("invalid recipe projection"),
        };
        SQL
    }};
}
pub(super) use recipe_query;

impl Cursor<'_> {
    pub(in crate::storage) fn recipe(&mut self, n: i32, r: &mut Recipe) {
        self.copy_text(n, &mut r.id);
        r.revision = self.column(n + 1) as u32;
        self.copy_text(n + 2, &mut r.name);
        self.copy_text(n + 3, &mut r.coffee_kind);
        self.copy_text(n + 4, &mut r.coffee_beans);
        r.is_unspecified = self.column(n + 5) as u8;
        r.archived = self.column(n + 6) as u8;
        r.coffee_weight_g = self.number(n + 7) as f32;
        r.grind_number = self.column(n + 8) as u8;
        r.grind_letter = self.bytes(n + 9).first().copied().unwrap_or(0);
        r.target_time_s = self.number(n + 10) as f32;
        r.target_output_g = self.number(n + 11) as f32;
        r.target_temperature_c = self.number(n + 12) as f32;
        r.pump_strength_percent = self.column(n + 13) as u8;
        r.preinfusion_enabled = self.column(n + 14) as u8;
        r.preinfusion_start_percent = self.column(n + 15) as u8;
        r.preinfusion_target_pressure_mbar = self.column(n + 16) as u16;
        r.bloom_duration_s = self.number(n + 17) as f32;
        r.profile_kind = self.column(n + 18) as u8;
        r.stage_count = self.column(n + 19) as u8;
        r.pressurized_bloom_duration_s = self.number(n + 20) as f32;
    }

    fn key(&mut self, id: &[u8], revision: u32) {
        self.text(1, id);
        self.int(2, revision.into());
    }
    pub(in crate::storage) fn one(&mut self) -> Result {
        self.next()?.then_some(()).ok_or(NOT_FOUND)
    }
}

const BY_REVISION: &CStr = recipe_query!(
    "",
    "FROM recipes r JOIN recipe_revisions rr ON rr.recipe_id=r.id WHERE r.id=? \
    AND rr.revision=?"
);
const SELECTED: &CStr = recipe_query!(
    "",
    "FROM selected_recipe s JOIN recipes r ON r.id=s.recipe_id JOIN \
    recipe_revisions rr ON rr.recipe_id=s.recipe_id AND rr.revision=s.revision \
    WHERE s.singleton=1"
);
const LIBRARY: &CStr = recipe_query!(
    "",
    "FROM recipes r JOIN recipe_revisions rr ON rr.recipe_id=r.id AND \
    rr.revision=r.current_revision WHERE (? OR r.archived=0) AND (? OR \
    rr.profile_kind!=2) ORDER BY r.id LIMIT ? OFFSET ?"
);
const SOURCE: &CStr = c"SELECT chunk_index,content FROM recipe_profile_text_chunks WHERE \
    recipe_id=? AND revision=? ORDER BY chunk_index";

impl Store {
    fn current(&mut self, id: &[u8]) -> Result<(u32, bool)> {
        self.statement(
            c"SELECT current_revision,archived FROM recipes WHERE id=?",
            c"read recipe revision",
            c"read recipe revision",
            |row| {
                row.text(1, id);
                row.one()?;
                Ok((row.column(0) as u32, row.column(1) != 0))
            },
        )
        .map_err(|code| {
            if code == NOT_FOUND {
                self.error(c"recipe does not exist", code)
            } else {
                code
            }
        })
    }
    fn revision<'a>(
        &mut self,
        id: &[u8],
        revision: u32,
        out: &'a mut MaybeUninit<Recipe>,
    ) -> Result<&'a mut Recipe> {
        self.statement(
            BY_REVISION,
            c"read recipe revision",
            c"read recipe revision",
            |row| {
                row.key(id, revision);
                row.one()?;
                let recipe = out.write(Recipe::EMPTY);
                row.recipe(0, recipe);
                Ok(recipe)
            },
        )
    }
    pub(super) fn detail_recipe<'a>(
        &mut self,
        id: &[u8],
        revision: u32,
        out: &'a mut MaybeUninit<Recipe>,
    ) -> Result<&'a mut Recipe> {
        let revision = if revision == 0 {
            self.current(id)?.0
        } else {
            revision
        };
        self.revision(id, revision, out).map_err(|code| {
            if code == NOT_FOUND {
                self.error(c"recipe revision does not exist", code)
            } else {
                code
            }
        })
    }
    // A selected revision cannot be published without its validated
    // program. Both outputs are part of the task's one reserved arena.
    #[cfg(any(feature = "machine-host", target_arch = "xtensa"))]
    pub(super) fn selection<'a>(
        &mut self,
        r: &'a mut MaybeUninit<Recipe>,
        program: &mut Program,
    ) -> Result<&'a Recipe> {
        let selected = self.selected(r)?;
        self.load_program(selected, program)?;
        Ok(selected)
    }

    pub(super) fn selected<'a>(
        &mut self,
        out: &'a mut MaybeUninit<Recipe>,
    ) -> Result<&'a mut Recipe> {
        self.statement(
            SELECTED,
            c"read selected recipe",
            c"read selected recipe",
            |row| {
                row.one()?;
                let recipe = out.write(Recipe::EMPTY);
                row.recipe(0, recipe);
                Ok(recipe)
            },
        )
    }
    pub(super) fn library(
        &mut self,
        offset: u32,
        limit: u16,
        archived: bool,
        drafts: bool,
        page: &mut RecipePage,
    ) -> Result {
        if offset > 100_000 || limit == 0 || usize::from(limit) > page.recipes.len() {
            return Err(25);
        }
        self.statement(
            LIBRARY,
            c"prepare recipe page",
            c"read recipe page",
            |row| {
                row.int(1, archived.into());
                row.int(2, drafts.into());
                row.int(3, i64::from(limit) + 1);
                row.int(4, offset.into());
                for recipe in page.recipes.iter_mut().take(limit.into()) {
                    if !row.next()? {
                        page.eof = 1;
                        break;
                    }
                    row.recipe(0, recipe);
                    page.count += 1;
                }
                if page.count == limit {
                    page.eof = u8::from(!row.next()?);
                }
                Ok(())
            },
        )?;
        page.next_offset = offset + u32::from(page.count);
        Ok(())
    }

    // The adapter zeroes the entire program including v2's trailing scope
    // table. Never retain a SQLite blob or load a partial current program.
    pub(super) fn load_program(&mut self, recipe: &Recipe, out: &mut Program) -> Result {
        match recipe.profile_kind {
            VICTORIA => return Ok(()),
            STAGES => (),
            _ => return Err(CONSTRAINT),
        }
        let length = self.statement(
            c"SELECT profile_program FROM recipe_revisions WHERE recipe_id=? AND revision=?",
            c"read recipe profile",
            c"read recipe profile",
            |row| {
                row.key(&recipe.id, recipe.revision);
                row.one()?;
                let bytes = row.bytes(0);
                if bytes.len() > size_of::<Program>() {
                    return Err(TOO_BIG);
                }
                if bytes.is_empty() {
                    return Err(CORRUPT);
                }
                out.copy_prefix(bytes);
                Ok(bytes.len())
            },
        )?;
        let legacy = length == V1_SIZE && out.version as usize == V1_VERSION;
        let current = length == size_of::<Program>() && out.version as usize == VERSION;
        if legacy {
            out.version = VERSION as u32;
        }
        if (!legacy && !current)
            || out.count != u32::from(recipe.stage_count)
            || !coffee_profile_program_valid(Some(out))
        {
            return Err(self.error(c"stored recipe program is invalid", CORRUPT));
        }
        Ok(())
    }

    pub(super) fn profile_text(
        &mut self,
        recipe: &Recipe,
        output: &mut [core::mem::MaybeUninit<u8>],
        length: &mut usize,
    ) -> Result {
        self.statement(
            SOURCE,
            c"read recipe profile text",
            c"read recipe profile text",
            |row| {
                row.key(&recipe.id, recipe.revision);
                *length = 0;
                let mut index = 0;
                let mut output = output;
                while row.next()? {
                    if row.column(0) != index {
                        return Err(CORRUPT);
                    }
                    index += 1;
                    let bytes = row.bytes(1);
                    if bytes.is_empty() || bytes.len() > TEXT_CHUNK {
                        return Err(CORRUPT);
                    }
                    let Some((head, rest)) = output.split_at_mut_checked(bytes.len()) else {
                        return Err(TOO_BIG);
                    };
                    for (to, from) in head.iter_mut().zip(bytes) {
                        to.write(*from);
                    }
                    output = rest;
                    *length += bytes.len();
                }
                if *length == 0 { Err(NOT_FOUND) } else { Ok(()) }
            },
        )
    }
}
