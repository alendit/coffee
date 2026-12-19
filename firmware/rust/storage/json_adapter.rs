//! Borrow the caller's initialized record and exclusive response buffer for
//! one write. Never expose a cursor until the whole JSON envelope fits.
use super::json::{Output, Page, Response};
use crate::snapshots::*;
use core::mem::MaybeUninit;

unsafe fn buffer<'a>(out: *mut MaybeUninit<u8>, capacity: usize) -> Option<&'a mut Output> {
    if out.is_null() || capacity == 0 || capacity > isize::MAX as usize {
        return None;
    }
    Some(unsafe { core::slice::from_raw_parts_mut(out, capacity) })
}

macro_rules! response {
    ($entry:ident,$ty:ty,$variant:ident $(,$offset:ident)?)=>{
        #[unsafe(no_mangle)]
        unsafe extern "C" fn $entry(record:Option<&$ty>,$($offset:u32,)?out:*mut MaybeUninit<u8>,capacity:usize)->usize{
            let (Some(record),Some(buf))=(record,unsafe{buffer(out,capacity)}) else {return 0};
            Response::$variant(record $(,$offset)?).write(buf).unwrap_or_default()
        }
    }
}
response!(coffee_shot_json_recipe, Recipe, Recipe);
response!(coffee_shot_json_shot_detail, ShotRecord, Detail);
response!(coffee_shot_json_review, ShotReview, Review);
response!(
    coffee_shot_json_shot_statistics_page,
    StatisticsPage,
    Statistics
);
response!(coffee_shot_json_shot_page, ShotPage, Shots, offset);
#[cfg(not(target_arch = "xtensa"))]
response!(coffee_shot_json_recipe_page, RecipePage, Recipes, offset);
#[cfg(not(target_arch = "xtensa"))]
response!(coffee_shot_json_sample_page, SamplePage, Samples, offset);

macro_rules! page {
    ($entry:ident,$ty:ty,$variant:ident $(,$columns:literal)?)=>{
        #[unsafe(no_mangle)]
        unsafe extern "C" fn $entry(page:Option<&$ty>,offset:u32,out:*mut MaybeUninit<u8>,capacity:usize,
        next:Option<&mut MaybeUninit<u32>>,eof:Option<&mut MaybeUninit<u8>>)->usize{
            let (Some(page),Some(buf),Some(next),Some(eof))=(page,unsafe{buffer(out,capacity)},next,eof) else {return 0};
            let Some((length,cursor,last))=Page::$variant(page $(,$columns)?).write(offset,buf) else {return 0};
            next.write(cursor);
            eof.write(u8::from(last));
            length
        }
    }
}
page!(coffee_shot_json_recipe_page_bounded, RecipePage, Recipes);
page!(
    coffee_shot_json_sample_page_bounded,
    SamplePage,
    Samples,
    false
);
page!(
    coffee_shot_json_sample_page_columns_bounded,
    SamplePage,
    Samples,
    true
);
page!(
    coffee_shot_json_thermal_page_columns_bounded,
    SamplePage,
    Thermal
);
page!(
    coffee_shot_json_scale_event_page_bounded,
    ScalePage,
    Scales,
    false
);
page!(
    coffee_shot_json_scale_event_page_columns_bounded,
    ScalePage,
    Scales,
    true
);
page!(
    coffee_shot_json_pressure_event_page_bounded,
    PressurePage,
    Pressures,
    false
);
page!(
    coffee_shot_json_pressure_event_page_columns_bounded,
    PressurePage,
    Pressures,
    true
);
