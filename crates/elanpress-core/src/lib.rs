//! Core fingerprint processing, guided mosaic enrollment, and matching engine
//! for ELAN press-type capacitive sensors (target: 04f3:0c4d, 150x52).
//!
//! This crate exposes both a native Rust API (`rlib`) for offline evaluation
//! and guided enrollment UI, and a minimal C ABI (`staticlib`) in [`ffi`] for
//! static linking into a standard `libfprint` driver.

pub mod dataset;
pub mod ffi;
pub mod fft;
pub mod matcher;
pub mod mosaic;
pub mod preprocess;
pub mod template;

/// ABI version 2 adds mosaic/template functions; all version-1 M0 symbols,
/// signatures, status values and semantics remain unchanged.
pub const ELANPRESS_CORE_API_VERSION: u32 = 2;

/// Default sensor touch threshold in raw 14-bit ADC delta units (matches `elanpress`).
pub const DEFAULT_TOUCH_PIXEL_DELTA: u16 = 1200;

/// Default minimum covered-pixel fraction to classify a frame as touched.
pub const DEFAULT_TOUCH_MIN_COVERAGE: f32 = 0.12;

/// Summary statistics of a frame relative to a clear background frame.
#[repr(C)]
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct TouchStats {
    /// Mean positive delta above background across all pixels.
    pub mean_delta: f32,
    /// Fraction of pixels in `[0.0, 1.0]` with delta `>= pixel_delta_threshold`.
    pub coverage: f32,
    /// Whether `coverage >= min_coverage`.
    pub has_touch: bool,
}

/// Rigid 2D placement of a probe frame relative to a reference / mosaic frame.
#[repr(C)]
#[derive(Debug, Clone, Copy, PartialEq, Default)]
pub struct Pose2D {
    pub dx: f32,
    pub dy: f32,
    pub angle_rad: f32,
}

/// Feedback category for guided mosaic enrollment.
#[repr(C)]
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum EnrollAction {
    /// Press accepted and anchored into the finger map.
    Accept = 0,
    /// Image contrast, stability, or contact area is insufficient; press firmly.
    RetryQuality = 1,
    /// Press landed almost identically on an already-covered region; shift slightly.
    RetryDuplicate = 2,
    /// Press jumped too far from the current map with no reliable overlap; move back slightly.
    RetryNoOverlap = 3,
}

/// Rotate an ELAN column-major raw 16-bit little-endian frame (`w * h * 2` bytes)
/// into row-major `u16` pixels (`out.len() == w * h`).
///
/// ELAN wire layout stores `w` columns, each of height `h` (`raw_px[y + x * h]`),
/// and rotates to `out[y * w + x]`.
pub fn rotate_column_major_le16(
    raw_le: &[u8],
    width: usize,
    height: usize,
    out: &mut [u16],
) -> bool {
    let Some(npix) = width.checked_mul(height) else {
        return false;
    };
    let Some(expected_bytes) = npix.checked_mul(2) else {
        return false;
    };
    if npix == 0 || raw_le.len() != expected_bytes || out.len() != npix {
        return false;
    }

    for y in 0..height {
        let row_offset = y * width;
        for x in 0..width {
            let src_idx = (y + x * height) * 2;
            out[row_offset + x] = u16::from_le_bytes([raw_le[src_idx], raw_le[src_idx + 1]]);
        }
    }
    true
}

/// Compute touch presence statistics for a row-major 16-bit frame against a background frame.
pub fn measure_touch(
    frame: &[u16],
    background: &[u16],
    pixel_delta_threshold: u16,
    min_coverage: f32,
) -> Option<TouchStats> {
    if frame.is_empty() || frame.len() != background.len() {
        return None;
    }

    let mut sum: u64 = 0;
    let mut covered: usize = 0;
    for (&px, &bg) in frame.iter().zip(background.iter()) {
        let d = px.saturating_sub(bg);
        sum += u64::from(d);
        if d >= pixel_delta_threshold {
            covered += 1;
        }
    }

    let n = frame.len() as f32;
    let coverage = (covered as f32) / n;
    Some(TouchStats {
        mean_delta: (sum as f32) / n,
        coverage,
        has_touch: coverage >= min_coverage,
    })
}

/// Compute mean absolute pixel difference between two same-sized frames (used for
/// landing-stability / motion detection in capture).
pub fn frame_mean_abs_diff(a: &[u16], b: &[u16]) -> Option<f32> {
    if a.is_empty() || a.len() != b.len() {
        return None;
    }
    let sum: u64 = a
        .iter()
        .zip(b.iter())
        .map(|(&x, &y)| u64::from(x.abs_diff(y)))
        .sum();
    Some((sum as f32) / (a.len() as f32))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn rotate_column_major_matches_elan_layout() {
        // w = 3 columns, h = 2 rows; column-major values:
        // col 0: (x=0,y=0)=10, (x=0,y=1)=20
        // col 1: (x=1,y=0)=30, (x=1,y=1)=40
        // col 2: (x=2,y=0)=50, (x=2,y=1)=60
        let raw_u16: [u16; 6] = [10, 20, 30, 40, 50, 60];
        let mut raw_le = Vec::with_capacity(12);
        for v in raw_u16 {
            raw_le.extend_from_slice(&v.to_le_bytes());
        }
        let mut out = [0u16; 6];
        assert!(rotate_column_major_le16(&raw_le, 3, 2, &mut out));
        // Row-major: row 0 = [10, 30, 50], row 1 = [20, 40, 60]
        assert_eq!(out, [10, 30, 50, 20, 40, 60]);
    }

    #[test]
    fn rotate_rejects_mismatched_buffers() {
        let mut out = [0u16; 4];
        assert!(!rotate_column_major_le16(&[0u8; 6], 2, 2, &mut out));
        assert!(!rotate_column_major_le16(&[0u8; 8], 0, 2, &mut out));
        assert!(!rotate_column_major_le16(&[0u8; 8], 2, 2, &mut [0u16; 3]));
    }

    #[test]
    fn touch_measurement_distinguishes_clear_and_touch() {
        let bg = vec![2000u16; 100];
        let clear = vec![2010u16; 100];
        let s_clear = measure_touch(
            &clear,
            &bg,
            DEFAULT_TOUCH_PIXEL_DELTA,
            DEFAULT_TOUCH_MIN_COVERAGE,
        )
        .unwrap();
        assert!(!s_clear.has_touch);
        assert_eq!(s_clear.coverage, 0.0);
        assert!((s_clear.mean_delta - 10.0).abs() < 1e-3);

        let mut touch = bg.clone();
        for px in touch.iter_mut().take(50) {
            *px = 5000;
        }
        let s_touch = measure_touch(
            &touch,
            &bg,
            DEFAULT_TOUCH_PIXEL_DELTA,
            DEFAULT_TOUCH_MIN_COVERAGE,
        )
        .unwrap();
        assert!(s_touch.has_touch);
        assert!((s_touch.coverage - 0.5).abs() < 1e-6);
        assert!((s_touch.mean_delta - 1500.0).abs() < 1e-3);
    }

    #[test]
    fn frame_diff_detects_motion_vs_steady() {
        let a = [1000u16, 2000, 3000, 4000];
        let b = [1000u16, 2010, 2990, 4000];
        let diff = frame_mean_abs_diff(&a, &b).unwrap();
        assert!((diff - 5.0).abs() < 1e-6);
        assert!(frame_mean_abs_diff(&a, &b[..3]).is_none());
    }
}
