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
    if !ptr_ok(raw_le, raw_len)
        || !ptr_ok(out, out_len)
        || width.checked_mul(height).filter(|&n| n > 0) != Some(out_len)
        || out_len.checked_mul(2) != Some(raw_len)
    {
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
    if !ptr_ok(frame, len) || !ptr_ok(background, len) || !ptr_ok(out_stats, 1) || len == 0 {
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
    if !ptr_ok(a, len) || !ptr_ok(b, len) || !ptr_ok(out_mean_abs_diff, 1) || len == 0 {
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

// M3 ABI additions. Handles are opaque, exclusively owned, and not thread-safe.
use crate::dataset::{PressMetadata, PressRecord, TimedFrame};
/// Target uncovered zone on the finger map, not a physical slide direction.
#[repr(C)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum ElanpressGuidance {
    Center,
    Up,
    UpRight,
    Right,
    DownRight,
    Down,
    DownLeft,
    Left,
    UpLeft,
    Complete,
}
impl From<crate::mosaic::GuidanceDirection> for ElanpressGuidance {
    fn from(value: crate::mosaic::GuidanceDirection) -> Self {
        use crate::mosaic::GuidanceDirection as G;
        match value {
            G::Center => Self::Center,
            G::Up => Self::Up,
            G::UpRight => Self::UpRight,
            G::Right => Self::Right,
            G::DownRight => Self::DownRight,
            G::Down => Self::Down,
            G::DownLeft => Self::DownLeft,
            G::Left => Self::Left,
            G::UpLeft => Self::UpLeft,
            G::Complete => Self::Complete,
        }
    }
}
#[repr(C)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum ElanpressEnrollOutcome {
    Accepted,
    Completed,
    RetryQuality,
    RetryNeedOverlap,
    RetryMoveFinger,
}
impl From<crate::mosaic::EnrollOutcome> for ElanpressEnrollOutcome {
    fn from(value: crate::mosaic::EnrollOutcome) -> Self {
        use crate::mosaic::EnrollOutcome as O;
        match value {
            O::Accepted => Self::Accepted,
            O::Completed => Self::Completed,
            O::RetryQuality => Self::RetryQuality,
            O::RetryNeedOverlap => Self::RetryNeedOverlap,
            O::RetryMoveFinger => Self::RetryMoveFinger,
        }
    }
}
use crate::mosaic::{EnrollmentConfig, EnrollmentSession, GRID_H, GRID_W, process_record};
use crate::template::{FingerTemplate, MAX_TEMPLATE_BYTES};

pub struct ElanpressEnrollSession {
    inner: EnrollmentSession,
}
pub struct ElanpressTemplate {
    inner: FingerTemplate,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct ElanpressEnrollReport {
    pub outcome: ElanpressEnrollOutcome,
    pub accepted_patches: u32,
    /// 0 signals five-region coverage: min 12, max 20; all five regions full.
    /// Center uses four scans; Top/Right/Bottom/Left each use two scans.
    /// Safety ceiling completes at 20 even if some regions remain unlit.
    pub target_patches: u32,
    pub match_score: f32,
    pub novel_ratio: f32,
    pub contact_fraction: f32,
    pub quality_clarity: f32,
    /// Last accepted scan pose; retries never expose a failed match pose.
    pub canvas_x: f32,
    pub canvas_y: f32,
    pub canvas_angle_deg: f32,
    pub next_guidance: ElanpressGuidance,
    /// Center [0]: 0/.25/.5/.75/1; Top/Right/Bottom/Left [1/3/5/7]: 0/.5/1.
    /// Diagonals [2/4/6/8] are the minimum of their adjacent cardinal fills.
    pub sector_fill: [f32; 9],
    pub grid_width: u32,
    pub grid_height: u32,
}
#[repr(C)]
#[derive(Clone, Copy)]
pub struct ElanpressVerifyReport {
    pub matched: bool,
    pub quality_ok: bool,
    pub score: f32,
    pub best_patch_index: i32,
    pub consistent_neighbors: u32,
    pub overlap_pixels: u32,
    pub contact_fraction: f32,
    pub canvas_x: f32,
    pub canvas_y: f32,
    pub canvas_angle_deg: f32,
}

fn ptr_ok<T>(p: *const T, n: usize) -> bool {
    !p.is_null()
        && (p as usize).is_multiple_of(std::mem::align_of::<T>())
        && n.checked_mul(std::mem::size_of::<T>())
            .is_some_and(|bytes| bytes <= isize::MAX as usize)
}
fn guarded(f: impl FnOnce() -> ElanpressStatus) -> ElanpressStatus {
    std::panic::catch_unwind(std::panic::AssertUnwindSafe(f)).unwrap_or(ElanpressStatus::InvalidArg)
}
/// Only supported dimensions are 150x52. Target 0 selects coverage-driven mode:
/// Five center + three units per cardinal edge; safety ceiling 24 accepted patches.
/// Targets 1..=28 retain fixed-count completion. Returns NULL on error.
#[unsafe(no_mangle)]
pub extern "C" fn elanpress_enroll_new(
    width: u32,
    height: u32,
    target_patches: u32,
) -> *mut ElanpressEnrollSession {
    std::panic::catch_unwind(|| {
        if width != 150 || height != 52 {
            return std::ptr::null_mut();
        }
        let config = if target_patches == 0 {
            EnrollmentConfig::coverage_driven()
        } else if target_patches <= 28 {
            EnrollmentConfig {
                target_patches: target_patches as usize,
                max_patches: 28,
                ..Default::default()
            }
        } else {
            return std::ptr::null_mut();
        };
        EnrollmentSession::new(config).map_or(std::ptr::null_mut(), |inner| {
            Box::into_raw(Box::new(ElanpressEnrollSession { inner }))
        })
    })
    .unwrap_or(std::ptr::null_mut())
}

// SAFETY: caller must provide valid, aligned, non-overlapping allocations of
// the documented sizes. Numeric bounds are checked before any input slice.
unsafe fn input_record(
    frames: *const u16,
    times: *const u32,
    count: usize,
    bg: *const u16,
) -> Option<PressRecord> {
    if !(1..=256).contains(&count)
        || !ptr_ok(frames, count * 7800)
        || !ptr_ok(times, count)
        || (!bg.is_null() && !ptr_ok(bg, 7800))
    {
        return None;
    }
    let times = unsafe { slice::from_raw_parts(times, count) };
    if times.windows(2).any(|p| p[0] > p[1]) {
        return None;
    }
    let frames = unsafe { slice::from_raw_parts(frames, count * 7800) };
    if frames.iter().any(|&p| p > 16383) {
        return None;
    }
    let background = if bg.is_null() {
        Vec::new()
    } else {
        unsafe { slice::from_raw_parts(bg, 7800) }.to_vec()
    };
    Some(PressRecord {
        meta: PressMetadata {
            width: 150,
            height: 52,
            ..Default::default()
        },
        background,
        frames: frames
            .as_chunks::<7800>()
            .0
            .iter()
            .zip(times)
            .map(|(p, &timestamp_ms)| TimedFrame {
                timestamp_ms,
                pixels: p.to_vec(),
            })
            .collect(),
    })
}

/// Feed row-major raw frames. Optional grid needs >=80*48 bytes; NULL ignores cap.
/// Invalid input/capacity does not consume a press. Completed sessions are immutable.
/// # Safety
/// Session is a live exclusive handle. Frames have count*7800 u16, timestamps
/// count u32, optional background 7800 u16. Outputs are writable and do not alias
/// each other or any inputs/handle. All pointers must be aligned and valid.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn elanpress_enroll_feed_frames(
    session: *mut ElanpressEnrollSession,
    frames_concat_u16: *const u16,
    timestamps_ms: *const u32,
    frame_count: usize,
    background_u16_or_null: *const u16,
    out_report: *mut ElanpressEnrollReport,
    out_grid_or_null: *mut u8,
    grid_cap: usize,
) -> ElanpressStatus {
    guarded(|| {
        if !ptr_ok(session, 1)
            || !ptr_ok(out_report, 1)
            || (!out_grid_or_null.is_null()
                && (grid_cap < GRID_W * GRID_H || !ptr_ok(out_grid_or_null, grid_cap)))
        {
            return ElanpressStatus::InvalidArg;
        }
        let Some(record) = (unsafe {
            input_record(
                frames_concat_u16,
                timestamps_ms,
                frame_count,
                background_u16_or_null,
            )
        }) else {
            return ElanpressStatus::InvalidArg;
        };
        let Some(image) = process_record(&record) else {
            return ElanpressStatus::InvalidArg;
        };
        let step = unsafe { &mut *session }.inner.feed_press(&image);
        let report = ElanpressEnrollReport {
            outcome: step.outcome.into(),
            accepted_patches: step.coverage.accepted_patches as u32,
            target_patches: step.coverage.target_patches as u32,
            match_score: step.match_score,
            novel_ratio: step.novel_ratio,
            contact_fraction: step.contact_fraction,
            quality_clarity: step.quality_clarity,
            canvas_x: step.coverage.last_pose.x,
            canvas_y: step.coverage.last_pose.y,
            canvas_angle_deg: step.coverage.last_pose.angle_deg,
            next_guidance: step.coverage.next_guidance.into(),
            sector_fill: step.coverage.sector_fill,
            grid_width: GRID_W as u32,
            grid_height: GRID_H as u32,
        };
        unsafe {
            out_report.write(report);
            if !out_grid_or_null.is_null() {
                std::ptr::copy_nonoverlapping(
                    step.coverage.cells.as_ptr(),
                    out_grid_or_null,
                    GRID_W * GRID_H,
                );
            }
        }
        ElanpressStatus::Ok
    })
}

/// Export any nonempty connected session (including partial enrollment).
/// # Safety
/// Session is live. Writable, nonaliasing out_buf_ptr/out_len receive ownership
/// of a Rust buffer, to be freed ONLY with elanpress_buffer_free(ptr,len).
#[unsafe(no_mangle)]
pub unsafe extern "C" fn elanpress_enroll_export_template(
    session: *const ElanpressEnrollSession,
    out_buf_ptr: *mut *mut u8,
    out_len: *mut usize,
) -> ElanpressStatus {
    guarded(|| {
        if !ptr_ok(out_buf_ptr, 1) || !ptr_ok(out_len, 1) {
            return ElanpressStatus::InvalidArg;
        }
        unsafe {
            out_buf_ptr.write(std::ptr::null_mut());
            out_len.write(0);
        }
        if !ptr_ok(session, 1) {
            return ElanpressStatus::InvalidArg;
        }
        let Ok(template) = unsafe { &*session }.inner.template() else {
            return ElanpressStatus::InvalidArg;
        };
        let bytes = template.to_bytes().into_boxed_slice();
        let len = bytes.len();
        let ptr = Box::into_raw(bytes) as *mut u8;
        unsafe {
            out_buf_ptr.write(ptr);
            out_len.write(len);
        }
        ElanpressStatus::Ok
    })
}
/// Decode and precompute all patch FFTs once. Error clears output to NULL.
/// # Safety
/// Data is readable for len bytes; out_template is writable, aligned and does
/// not alias data. Caller owns returned handle; free exactly once.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn elanpress_template_from_bytes(
    data: *const u8,
    len: usize,
    out_template: *mut *mut ElanpressTemplate,
) -> ElanpressStatus {
    guarded(|| {
        if !ptr_ok(out_template, 1) {
            return ElanpressStatus::InvalidArg;
        }
        unsafe {
            out_template.write(std::ptr::null_mut());
        }
        if len > MAX_TEMPLATE_BYTES || !ptr_ok(data, len) {
            return ElanpressStatus::InvalidArg;
        }
        let Ok(inner) = FingerTemplate::from_bytes(unsafe { slice::from_raw_parts(data, len) })
        else {
            return ElanpressStatus::InvalidArg;
        };
        unsafe {
            out_template.write(Box::into_raw(Box::new(ElanpressTemplate { inner })));
        }
        ElanpressStatus::Ok
    })
}
/// # Safety
/// Template is NULL or a live handle returned by from_bytes.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn elanpress_template_patch_count(template: *const ElanpressTemplate) -> u32 {
    if !ptr_ok(template, 1) {
        return 0;
    }
    unsafe { &*template }.inner.patches().len() as u32
}
/// Raw-sequence verification. Strict score >0.70; neighbors never boost score.
/// # Safety
/// Template is live; same frame/background/timestamp contracts as enrollment.
/// Report is writable, aligned and does not alias inputs or handle.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn elanpress_template_verify_frames(
    template: *const ElanpressTemplate,
    frames_concat_u16: *const u16,
    timestamps_ms: *const u32,
    frame_count: usize,
    background_u16_or_null: *const u16,
    workers: u32,
    out_report: *mut ElanpressVerifyReport,
) -> ElanpressStatus {
    guarded(|| {
        if !ptr_ok(template, 1) || !ptr_ok(out_report, 1) {
            return ElanpressStatus::InvalidArg;
        }
        let Some(record) = (unsafe {
            input_record(
                frames_concat_u16,
                timestamps_ms,
                frame_count,
                background_u16_or_null,
            )
        }) else {
            return ElanpressStatus::InvalidArg;
        };
        let Some(image) = process_record(&record) else {
            return ElanpressStatus::InvalidArg;
        };
        let r = unsafe { &*template }.inner.verify(&image, workers as usize);
        unsafe {
            out_report.write(ElanpressVerifyReport {
                matched: r.matched,
                quality_ok: r.quality_ok,
                score: r.score,
                best_patch_index: r.best_patch_index.map_or(-1, |i| i as i32),
                consistent_neighbors: r.consistent_neighbors as u32,
                overlap_pixels: r.overlap_pixels as u32,
                contact_fraction: r.contact_fraction,
                canvas_x: r.pose.x,
                canvas_y: r.pose.y,
                canvas_angle_deg: r.pose.angle_deg,
            });
        }
        ElanpressStatus::Ok
    })
}
/// NULL is allowed.
/// # Safety
/// Handle must originate from enroll_new and be freed exactly once, with no users.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn elanpress_enroll_free(session: *mut ElanpressEnrollSession) {
    if ptr_ok(session, 1) {
        unsafe {
            drop(Box::from_raw(session));
        }
    }
}
/// NULL is allowed.
/// # Safety
/// Handle must originate from template_from_bytes and be freed exactly once.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn elanpress_template_free(template: *mut ElanpressTemplate) {
    if ptr_ok(template, 1) {
        unsafe {
            drop(Box::from_raw(template));
        }
    }
}
/// NULL is allowed; no C free/realloc may be used on exported buffers.
/// # Safety
/// Exact pointer AND length returned by export_template, freed exactly once.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn elanpress_buffer_free(ptr: *mut u8, len: usize) {
    if ptr_ok(ptr, len) {
        unsafe {
            drop(Box::from_raw(std::ptr::slice_from_raw_parts_mut(ptr, len)));
        }
    }
}
