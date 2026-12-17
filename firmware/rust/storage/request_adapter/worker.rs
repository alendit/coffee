use super::{RECIPE_CREATE, RECIPE_REVISE, REVIEW_SAVE, Request};
use crate::{
    brew::profile::Program,
    snapshots::*,
    storage::{
        database::Handle,
        recipes::Profile,
        sqlite_adapter::{ProfileWrite, Store},
    },
};
use core::{mem::MaybeUninit, slice};

unsafe extern "C" {
    #[link_name = "coffee_brew_tick"]
    pub(in crate::storage) safe fn now() -> u64;
}

impl Request {
    pub(in crate::storage) fn edit<'a>(
        &'a self,
        fields: &mut RecipeFields,
    ) -> Result<Option<Profile<'a>>, i32> {
        if !matches!(self.kind, RECIPE_CREATE | RECIPE_REVISE) {
            return Err(21);
        }
        *fields = self.recipe.fields;
        let profile = unsafe { self.recipe.profile.cast::<ProfileWrite>().as_ref() };
        profile.map(ProfileWrite::borrow).transpose()
    }
    pub(in crate::storage) fn review(&self) -> Option<&ShotReview> {
        if self.kind != REVIEW_SAVE {
            return None;
        }
        Some(unsafe { &self.payload.review })
    }
}

// These are the only typed views of the query arena. A new mutable
// borrow resets the selected member, ending any previous view. All
// members contain plain numbers and arrays with valid all-zero values.
#[repr(C)]
#[derive(Clone, Copy)]
struct Selection {
    recipe: MaybeUninit<Recipe>,
    program: Program,
}
#[repr(C)]
#[derive(Clone, Copy)]
struct Edit {
    recipe: MaybeUninit<Recipe>,
    fields: RecipeFields,
}

macro_rules! scratch {
    ($($name:ident:$ty:ty),*)=>{
        #[repr(C)]
        union Slot {
            edit:Edit, selection:Selection,
            $($name:$ty),*
        }
        pub(in crate::storage) struct Scratch<'a>(&'a mut MaybeUninit<Slot>);
        impl Scratch<'_>{
            $(pub(in crate::storage) fn $name(&mut self)-> &mut $ty {
                unsafe {
                    let p=self.0.as_mut_ptr().cast::<$ty>();
                    p.write_bytes(0,1);
                    &mut *p
                }
            })*
        }
    };
}
scratch!(
    recipes:RecipePage,
    detail:ShotRecord,
    shots:ShotPage,
    statistics:StatisticsPage,
    samples:SamplePage,
    scale:ScalePage,
    pressure:PressurePage,
    debug:DebugPage,
    stop:StopLearning,
    temperature:TemperatureLearning,
    review:MaybeUninit<ShotReview>
);
const _: () = {
    assert!(size_of::<Slot>() <= crate::storage::learning::QUERY_BYTES);
    assert!(align_of::<Slot>() <= align_of::<u64>());
};
impl Scratch<'_> {
    pub(in crate::storage) fn selection(&mut self) -> (&mut MaybeUninit<Recipe>, &mut Program) {
        unsafe {
            let p = self.0.as_mut_ptr().cast::<Selection>();
            p.write_bytes(0, 1);
            (&mut (*p).recipe, &mut (*p).program)
        }
    }
    pub(in crate::storage) fn edit(&mut self) -> (&mut MaybeUninit<Recipe>, &mut RecipeFields) {
        unsafe {
            let p = self.0.as_mut_ptr().cast::<Edit>();
            p.write_bytes(0, 1);
            (&mut (*p).recipe, &mut (*p).fields)
        }
    }
}

// Private to the storage owner. Only initialized thermal records can
// reach the response writer. Never expose a mutable uninitialized slice
// to the application or let the driver exceed the supplied page size.
impl Store {
    pub(in crate::storage) fn recording_thermal(
        &mut self,
        w: crate::storage::history::Window<'_>,
        history: bool,
        page: &mut SamplePage,
    ) -> Result<(), i32> {
        (page.thermal_count, page.thermal_eof) =
            self.thermal_page(w, 0, history, &mut page.thermal_samples, |row| row)?;
        Ok(())
    }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_db_query(
    owner: Handle,
    request: &Request,
    slot: *mut MaybeUninit<Slot>,
    bytes: usize,
    json: *mut MaybeUninit<u8>,
    capacity: usize,
    reply: &mut QueryReply,
) -> i32 {
    let start = now();
    *reply = QueryReply::EMPTY;
    reply.publication = match request.kind {
        super::STOP_LEARNING_UPDATE | super::STOP_LEARNING_RESET => super::STOP,
        super::TEMPERATURE_LEARNING_RESET => super::TEMPERATURE,
        _ => 0,
    };
    if request.submitted_at_us != 0 {
        reply.queue_us = start.wrapping_sub(request.submitted_at_us) as u32;
    }
    if slot.is_null()
        || !slot.is_aligned()
        || bytes < size_of::<Slot>()
        || json.is_null()
        || capacity > isize::MAX as usize
    {
        return -1;
    }
    let Some(mut store) = Store::client(owner) else {
        return -1;
    };
    if store.fit_slot().is_some() {
        return 5;
    } // SQLITE_BUSY
    let mut scratch = Scratch(unsafe { &mut *slot });
    let output = unsafe { slice::from_raw_parts_mut(json, capacity) };
    match request.run(&mut store, &mut scratch, output, reply) {
        Ok(()) => 0,
        Err(rc) => {
            if !store.available() {
                reply.retry_at_us = now().wrapping_add(5_000_000);
            }
            rc
        }
    }
}
