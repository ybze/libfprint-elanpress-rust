//! Minimal C ABI surface exported into `libelanpress_core.a`.
//!
//! All FFI entry points validate pointers and lengths and never unwind across FFI.

use core::slice;

use crate::{
    ELANPRESS_CORE_API_VERSION, TouchStats, frame_mean_abs_diff, measure_touch,
    rotate_column_major_le16,
};

/// Status codes returned by C FFI functions.
#[repr(C)]
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum ElanpressStatus {
    Ok = 0,
    InvalidArg = 1,
}

/// Return the compiled ABI version of `libelanpress_core`.
#[unsafe(no_mangle)]
pub extern "C" fn elanpress_core_api_version() -> u32 {
    ELANPRESS_CORE_API_VERSION
}

/// Rotate an ELAN column-major little-endian 16-bit raw USB buffer (`raw_len == width * height * 2`)
/// into row-major `uint16_t` pixels (`out_len == width * height`).
///
/// # Safety
/// `raw_le` must be valid for reads of `raw_len` bytes and `out` must be valid
/// for writes of `out_len` `uint16_t` elements (non-overlapping).
#[unsafe(no_mangle)]
pub unsafe extern "C" fn elanpress_core_rotate_frame(
    raw_le: *const u8,
    raw_len: usize,
    width: usize,
    height: usize,
    out: *mut u16,
    out_len: usize,
) -> ElanpressStatus {
    if raw_le.is_null() || out.is_null() {
        return ElanpressStatus::InvalidArg;
    }
    // SAFETY: Caller guarantees valid slices for the provided lengths; checked non-null above.
    let raw_slice = unsafe { slice::from_raw_parts(raw_le, raw_len) };
    let out_slice = unsafe { slice::from_raw_parts_mut(out, out_len) };
    if rotate_column_major_le16(raw_slice, width, height, out_slice) {
        ElanpressStatus::Ok
    } else {
        ElanpressStatus::InvalidArg
    }
}

/// Measure touch statistics for a row-major 16-bit frame relative to a clear background.
///
/// # Safety
/// `frame` and `background` must each be valid for reads of `len` `uint16_t`
/// elements, and `out_stats` must be valid for writes of one `TouchStats`.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn elanpress_core_measure_touch(
    frame: *const u16,
    background: *const u16,
    len: usize,
    pixel_delta_threshold: u16,
    min_coverage: f32,
    out_stats: *mut TouchStats,
) -> ElanpressStatus {
    if frame.is_null() || background.is_null() || out_stats.is_null() || len == 0 {
        return ElanpressStatus::InvalidArg;
    }
    // SAFETY: Caller guarantees valid slices of `len` elements and valid `out_stats`.
    let frame_slice = unsafe { slice::from_raw_parts(frame, len) };
    let bg_slice = unsafe { slice::from_raw_parts(background, len) };
    match measure_touch(frame_slice, bg_slice, pixel_delta_threshold, min_coverage) {
        Some(stats) => {
            unsafe { *out_stats = stats };
            ElanpressStatus::Ok
        }
        None => ElanpressStatus::InvalidArg,
    }
}

/// Compute mean absolute pixel difference between two row-major 16-bit frames.
///
/// # Safety
/// `a` and `b` must each be valid for reads of `len` `uint16_t` elements,
/// and `out_mean_abs_diff` must be valid for writes of one `float`.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn elanpress_core_frame_diff(
    a: *const u16,
    b: *const u16,
    len: usize,
    out_mean_abs_diff: *mut f32,
) -> ElanpressStatus {
    if a.is_null() || b.is_null() || out_mean_abs_diff.is_null() || len == 0 {
        return ElanpressStatus::InvalidArg;
    }
    // SAFETY: Caller guarantees valid buffers of `len` elements and valid `out_mean_abs_diff`.
    let a_slice = unsafe { slice::from_raw_parts(a, len) };
    let b_slice = unsafe { slice::from_raw_parts(b, len) };
    match frame_mean_abs_diff(a_slice, b_slice) {
        Some(diff) => {
            unsafe { *out_mean_abs_diff = diff };
            ElanpressStatus::Ok
        }
        None => ElanpressStatus::InvalidArg,
    }
}
