//! Scalar libm boundary shared by control, recording and calibration.
//! No buffers or state cross it. Keep C long at the target width.
unsafe extern "C" {
    pub(crate) safe fn expf(x: f32) -> f32;
    pub(crate) safe fn logf(x: f32) -> f32;
    pub(crate) safe fn hypotf(x: f32, y: f32) -> f32;
    pub(crate) safe fn powf(x: f32, y: f32) -> f32;
    pub(crate) safe fn sqrt(x: f64) -> f64;
    pub(crate) safe fn llround(x: f64) -> i64;
    pub(crate) safe fn lrint(x: f64) -> core::ffi::c_long;
}
