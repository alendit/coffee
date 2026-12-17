//! Decode the synchronous storage queue ABI. No input pointer or borrowed
//! SQLite storage is retained. The large outputs stay in the caller's PSRAM.
#[cfg(not(target_arch = "xtensa"))]
use super::identifier;
use super::{Handle, MISUSE, Store};
#[cfg(not(target_arch = "xtensa"))]
use crate::snapshots::RecipePage;
use crate::{
    brew::profile::Program,
    snapshots::Recipe,
    storage::recipes::{MAX_TEXT, Profile},
};
use core::{mem::MaybeUninit, slice};

#[cfg(not(target_arch = "xtensa"))]
use crate::storage::request_adapter::RecipeEdit as Input;
#[repr(C)]
pub(in crate::storage) struct ProfileWrite {
    program: Program,
    kind: u32,
    text_length: usize,
    text: *const u8,
}

impl ProfileWrite {
    pub(in crate::storage) fn borrow(&self) -> Result<Profile<'_>, i32> {
        if self.text.is_null() || self.text_length > MAX_TEXT {
            return Err(MISUSE);
        }
        // Either binding holds the separate profile allocation for the
        // entire storage call. Text follows the validated fixed header.
        Ok(Profile {
            program: &self.program,
            kind: self.kind,
            source: unsafe { slice::from_raw_parts(self.text, self.text_length) },
        })
    }
}

impl Program {
    // Program consists solely of dense numeric arrays (layout assertions
    // in brew::profile). All bit patterns including old data are valid.
    pub(in crate::storage) fn wire(&self) -> &[u8] {
        unsafe { slice::from_raw_parts(core::ptr::from_ref(self).cast(), size_of::<Self>()) }
    }
    pub(in crate::storage) fn copy_prefix(&mut self, bytes: &[u8]) {
        let n = bytes.len().min(size_of::<Self>());
        unsafe {
            core::ptr::copy_nonoverlapping(bytes.as_ptr(), core::ptr::from_mut(self).cast(), n)
        }
    }
}

fn result(
    owner: Handle,
    out: Option<&mut MaybeUninit<Recipe>>,
    run: impl FnOnce(&mut Store, &mut MaybeUninit<Recipe>) -> Result<(), i32>,
) -> i32 {
    let (Some(mut store), Some(out)) = (Store::client(owner), out) else {
        return MISUSE;
    };
    run(&mut store, out).err().unwrap_or(0)
}

#[cfg(not(target_arch = "xtensa"))]
unsafe fn edit(
    owner: Handle,
    input: Option<&Input>,
    out: Option<&mut MaybeUninit<Recipe>>,
    create: bool,
) -> i32 {
    result(owner, out, |store, recipe| {
        let input = input.ok_or(MISUSE)?;
        let profile = unsafe { input.profile.cast::<ProfileWrite>().as_ref() }
            .map(ProfileWrite::borrow)
            .transpose()?;
        let mut fields = input.fields;
        store
            .edit(&mut fields, profile.as_ref(), create, recipe)
            .map(|_| ())
    })
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_shot_store_recipe_create(
    owner: Handle,
    input: Option<&Input>,
    out: Option<&mut MaybeUninit<Recipe>>,
) -> i32 {
    unsafe { edit(owner, input, out, true) }
}
#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_shot_store_recipe_revise(
    owner: Handle,
    input: Option<&Input>,
    out: Option<&mut MaybeUninit<Recipe>>,
) -> i32 {
    unsafe { edit(owner, input, out, false) }
}
#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_shot_store_recipe_archive(
    owner: Handle,
    id: *const u8,
    expected: u32,
) -> i32 {
    let (Some(mut store), Some(id)) = (Store::client(owner), unsafe { identifier(id) }) else {
        return MISUSE;
    };
    store.archive(&id, expected).err().unwrap_or(0)
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_db_selection(
    owner: Handle,
    out: Option<&mut MaybeUninit<Recipe>>,
    program: Option<&mut MaybeUninit<Program>>,
) -> i32 {
    result(owner, out, |store, r| {
        if store.fit_slot().is_some() {
            return Err(5);
        }
        store.selection(r, zero_program(program.ok_or(MISUSE)?))
    })
}

fn zero_program(out: &mut MaybeUninit<Program>) -> &mut Program {
    unsafe {
        out.as_mut_ptr().write_bytes(0, 1);
        out.assume_init_mut()
    }
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_shot_store_recipe_select_program(
    owner: Handle,
    id: *const u8,
    revision: u32,
    out: *mut MaybeUninit<Recipe>,
    program: Option<&mut MaybeUninit<Program>>,
) -> i32 {
    let Some(key) = (unsafe { identifier(id) }) else {
        return MISUSE;
    };
    result(owner, unsafe { out.as_mut() }, |store, r| {
        let mut candidate = MaybeUninit::uninit();
        let selected = store.select(&key, revision, &mut candidate, program.map(zero_program))?;
        r.write(*selected);
        Ok(())
    })
}
#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_shot_store_recipe_select(
    owner: Handle,
    id: *const u8,
    revision: u32,
    out: *mut MaybeUninit<Recipe>,
) -> i32 {
    unsafe { coffee_shot_store_recipe_select_program(owner, id, revision, out, None) }
}
#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_shot_store_selected_recipe(
    owner: Handle,
    out: Option<&mut MaybeUninit<Recipe>>,
) -> i32 {
    result(owner, out, |db, r| db.selected(r).map(|_| ()))
}
#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_shot_store_recipe_detail(
    owner: Handle,
    id: *const u8,
    revision: u32,
    out: *mut MaybeUninit<Recipe>,
) -> i32 {
    let Some(key) = (unsafe { identifier(id) }) else {
        return MISUSE;
    };
    result(owner, unsafe { out.as_mut() }, |store, r| {
        store.detail_recipe(&key, revision, r).map(|_| ())
    })
}
#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_shot_store_recipe_library(
    owner: Handle,
    offset: u32,
    limit: u16,
    archived: bool,
    drafts: bool,
    page: Option<&mut MaybeUninit<RecipePage>>,
) -> i32 {
    let (Some(mut store), Some(page)) = (Store::client(owner), page) else {
        return 25;
    };
    let page = unsafe {
        page.as_mut_ptr().write_bytes(0, 1);
        page.assume_init_mut()
    };
    store
        .library(offset, limit, archived, drafts, page)
        .err()
        .unwrap_or(0)
}
#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_shot_store_recipe_page(
    owner: Handle,
    offset: u32,
    limit: u16,
    archived: bool,
    page: Option<&mut MaybeUninit<RecipePage>>,
) -> i32 {
    unsafe { coffee_shot_store_recipe_library(owner, offset, limit, archived, true, page) }
}
#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_shot_store_recipe_program(
    owner: Handle,
    recipe: Option<&Recipe>,
    program: Option<&mut MaybeUninit<Program>>,
) -> i32 {
    let (Some(mut store), Some(recipe), Some(program)) = (Store::client(owner), recipe, program)
    else {
        return MISUSE;
    };
    store
        .load_program(recipe, zero_program(program))
        .err()
        .unwrap_or(0)
}
#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_shot_store_recipe_profile_text(
    owner: Handle,
    recipe: Option<&Recipe>,
    out: *mut MaybeUninit<u8>,
    capacity: usize,
    length: Option<&mut MaybeUninit<usize>>,
) -> i32 {
    let (Some(mut store), Some(recipe), Some(length)) = (Store::client(owner), recipe, length)
    else {
        return MISUSE;
    };
    if out.is_null() || capacity > isize::MAX as usize {
        return MISUSE;
    }
    let buffer = unsafe { slice::from_raw_parts_mut(out, capacity) };
    store
        .profile_text(recipe, buffer, length.write(0))
        .err()
        .unwrap_or(0)
}
