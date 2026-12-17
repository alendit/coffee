//! Decode the synchronous storage queue ABI. No input pointer or borrowed
//! SQLite storage is retained. The large outputs stay in the caller's PSRAM.
use super::{Handle, MISUSE, Store};
use crate::{
    brew::profile::Program,
    snapshots::{Recipe, RecipeFields, RecipePage},
    storage::{
        events::ID_BYTES,
        recipes::{MAX_TEXT, Profile, entity},
    },
};
use core::{mem::MaybeUninit, slice};

unsafe extern "C" {
    fn storage_task_id() -> Handle;
}

impl Store {
    fn client(owner: Handle) -> Option<Self> {
        let mut store = Self {
            task: unsafe { storage_task_id() },
            owner,
        };
        store.available().then_some(store)
    }
}

#[repr(C)]
struct Input {
    fields: RecipeFields,
    profile: *const ProfileWrite,
}
#[repr(C)]
struct ProfileWrite {
    program: Program,
    kind: u32,
    text_length: usize,
    text: *const u8,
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

// Copy before borrowing the output. A caller may use the previous
// result's own ID as input, or pass a short C string.
unsafe fn identifier(p: *const u8) -> Option<[u8; ID_BYTES]> {
    if p.is_null() {
        return None;
    }
    let mut key = [0; ID_BYTES];
    for (n, byte) in key.iter_mut().enumerate() {
        *byte = unsafe { p.add(n).read() };
        if *byte == 0 {
            return entity(&key).then_some(key);
        }
    }
    None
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

unsafe fn edit(
    owner: Handle,
    input: Option<&Input>,
    out: Option<&mut MaybeUninit<Recipe>>,
    create: bool,
) -> i32 {
    result(owner, out, |store, recipe| {
        let input = input.ok_or(MISUSE)?;
        let profile = if let Some(p) = unsafe { input.profile.as_ref() } {
            if p.text.is_null() || p.text_length > MAX_TEXT {
                return Err(MISUSE);
            }
            Some(Profile {
                program: &p.program,
                kind: p.kind,
                source: unsafe { slice::from_raw_parts(p.text, p.text_length) },
            })
        } else {
            None
        };
        let mut fields = input.fields;
        store.edit(&mut fields, profile.as_ref(), create, recipe)
    })
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_shot_store_recipe_create(
    owner: Handle,
    input: Option<&Input>,
    out: Option<&mut MaybeUninit<Recipe>>,
) -> i32 {
    unsafe { edit(owner, input, out, true) }
}
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_shot_store_recipe_revise(
    owner: Handle,
    input: Option<&Input>,
    out: Option<&mut MaybeUninit<Recipe>>,
) -> i32 {
    unsafe { edit(owner, input, out, false) }
}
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

fn zero_program(out: &mut MaybeUninit<Program>) -> &mut Program {
    unsafe {
        out.as_mut_ptr().write_bytes(0, 1);
        out.assume_init_mut()
    }
}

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
        store.select(&key, revision, r, program.map(zero_program))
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
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_shot_store_selected_recipe(
    owner: Handle,
    out: Option<&mut MaybeUninit<Recipe>>,
) -> i32 {
    result(owner, out, Store::selected)
}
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
