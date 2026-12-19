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
use core::{
    ffi::{CStr, c_char},
    mem::MaybeUninit,
    slice,
};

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

unsafe extern "C" {
    safe fn coffee_data_plane_control_owner_wake_ui();
    fn coffee_storage_detail(owner: Handle) -> *const c_char;
    fn coffee_storage_health(owner: Handle, state: u8, fallback: *const c_char);
    fn finish_stop_learning_request(
        state: Option<&StopLearning>,
        loaded: bool,
        error: *const c_char,
    );
    fn finish_temperature_learning_request(
        state: Option<&TemperatureLearning>,
        loaded: bool,
        reset: bool,
        error: *const c_char,
    );
}

pub(in crate::storage) fn wake() {
    coffee_data_plane_control_owner_wake_ui();
}

fn text(message: Option<&CStr>) -> *const c_char {
    message.map_or(core::ptr::null(), CStr::as_ptr)
}

pub(in crate::storage) fn stop(state: Option<&StopLearning>, error: Option<&CStr>) {
    unsafe { finish_stop_learning_request(state, state.is_some(), text(error)) }
}

pub(in crate::storage) fn temperature(state: Option<&TemperatureLearning>, error: Option<&CStr>) {
    unsafe {
        finish_temperature_learning_request(state, state.is_some(), state.is_some(), text(error))
    }
}

pub(in crate::storage) struct Query {
    owner: Handle,
    slot: *mut MaybeUninit<Slot>,
    json: *mut MaybeUninit<u8>,
}

impl Query {
    #[inline(always)]
    pub(in crate::storage) fn execute(
        &mut self,
        request: &Request,
        reply: &mut JobDelivery,
    ) -> Result<Option<&[u8]>, (i32, bool)> {
        if self.slot.is_null() || !self.slot.is_aligned() || self.json.is_null() {
            return Err((-1, false));
        }
        let mut store = Store::client(self.owner).ok_or((-1, false))?;
        if store.fit_slot().is_some() {
            return Err((5, false)); // SQLITE_BUSY
        }
        // SAFETY: the single storage worker supplies disjoint PSRAM arenas,
        // checked at the call site. A pending fit retains exclusive use.
        let mut scratch = Scratch(unsafe { &mut *self.slot });
        let output = unsafe { slice::from_raw_parts_mut(self.json, SHOT_JOB_RESULT_MAX) };
        request
            .run(&mut store, &mut scratch, output, reply)
            .map_err(|code| (code, !store.available()))?;
        let len = reply.length as usize;
        if !crate::jobs::Jobs::accepts(len, output.len()) {
            return Ok(None);
        }
        // SAFETY: the encoder reports only initialized bytes on success.
        // Its borrow of the output has ended. The returned prefix keeps
        // this query borrowed until delivery releases the source.
        Ok(Some(unsafe {
            slice::from_raw_parts(output.as_ptr().cast(), len)
        }))
    }
    pub(in crate::storage) fn detail(&self) -> Option<&CStr> {
        // SAFETY: the task owns its NUL-terminated diagnostic until the next DB call.
        let s = unsafe { CStr::from_ptr(coffee_storage_detail(self.owner)) };
        (!s.is_empty()).then_some(s)
    }
    pub(in crate::storage) fn degraded(&self, message: &CStr) {
        unsafe { coffee_storage_health(self.owner, 2, message.as_ptr()) }
    }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_db_query(
    owner: Handle,
    request: &Request,
    slot: *mut MaybeUninit<Slot>,
    json: *mut MaybeUninit<u8>,
    retry: &mut u64,
) -> i32 {
    request.process(Query { owner, slot, json }, retry)
}
