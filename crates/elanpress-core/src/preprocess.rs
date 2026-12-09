//! DC-invariant ridge extraction. No decisions depend on absolute background mean.
use crate::dataset::PressRecord;

#[derive(Clone, Copy, Debug, Default)]
pub struct Quality {
    pub contact_fraction: f32,
    pub ridge_contrast: f32,
    pub coherence: f32,
    pub clarity: f32,
    /// Mean absolute adjacent-frame change in the selected window (ADC units).
    pub stability: f32,
}
#[derive(Clone, Debug)]
pub struct RidgeImage {
    pub width: usize,
    pub height: usize,
    pub pixels: Vec<f32>,
    pub mask: Vec<bool>,
    /// Doubled gradient angle (cos(2a), sin(2a)), smoothed structure tensor.
    pub orientation: Vec<[f32; 2]>,
    pub quality: Quality,
}
#[derive(Clone, Debug)]
pub struct FusedFrame {
    pub pixels: Vec<f32>,
    pub indices: Vec<usize>,
    pub stability: f32,
}
/// Nearest recorded timestamp, ties select the earlier frame. No quality selection.
pub fn select_single_frame_at_ms(record: &PressRecord, ms: u32) -> Option<FusedFrame> {
    let (i, f) = record
        .frames
        .iter()
        .enumerate()
        .min_by_key(|(_, f)| f.timestamp_ms.abs_diff(ms))?;
    Some(FusedFrame {
        pixels: f.pixels.iter().map(|&x| x as f32).collect(),
        indices: vec![i],
        stability: 0.,
    })
}
/// Contiguous, high-energy steady window, restricted to 120..600ms. Averaging is
/// deliberately not applied to arbitrary nonadjacent frames (would blur motion).
pub fn fuse_steady(record: &PressRecord, max_frames: usize) -> Option<FusedFrame> {
    let w = record.meta.width as usize;
    let h = record.meta.height as usize;
    if w < 8
        || h < 8
        || record.frames.is_empty()
        || record.frames.iter().any(|f| f.pixels.len() != w * h)
    {
        return None;
    }
    // One raw pass per frame: local second differences remove DC and slow
    // shading. Tile activity approximates contact without Gaussian/tensor work.
    let activity: Vec<_> = record
        .frames
        .iter()
        .map(|f| {
            let mut active = 0usize;
            let mut tiles = 0usize;
            let mut energy = 0f32;
            for by in (3..h - 3).step_by(8) {
                for bx in (3..w - 3).step_by(8) {
                    let mut e = 0f32;
                    let mut count = 0;
                    for y in (by..(by + 8).min(h - 3)).step_by(2) {
                        for x in (bx..(bx + 8).min(w - 3)).step_by(2) {
                            let i = y * w + x;
                            if f.pixels[i] > 1 && f.pixels[i] < 16382 {
                                let c = f.pixels[i] as f32;
                                let gx = f.pixels[i - 2] as f32 + f.pixels[i + 2] as f32 - 2. * c;
                                let gy = f.pixels[i - 2 * w] as f32 + f.pixels[i + 2 * w] as f32
                                    - 2. * c;
                                e += gx * gx + gy * gy;
                                count += 1;
                            }
                        }
                    }
                    let e = e / count.max(1) as f32;
                    active += usize::from(count >= 4 && e > 80f32.powi(2));
                    tiles += 1;
                    energy += e;
                }
            }
            (
                active as f32 / tiles.max(1) as f32,
                (energy / tiles.max(1) as f32).sqrt(),
            )
        })
        .collect();
    let coverage: Vec<_> = activity.iter().map(|q| q.0).collect();
    // Adjacent differences cached once; sliding window updates are O(1).
    let deltas: Vec<_> = record
        .frames
        .windows(2)
        .map(|f| crate::frame_mean_abs_diff(&f[0].pixels, &f[1].pixels).unwrap())
        .collect();
    let mut prefix = vec![0.];
    for &d in &deltas {
        prefix.push(prefix.last().unwrap() + d);
    }
    let peak = coverage.iter().copied().fold(0., f32::max);
    let eligible: Vec<_> = record
        .frames
        .iter()
        .enumerate()
        .filter(|(i, f)| {
            (120..=600).contains(&f.timestamp_ms)
                && coverage[*i] >= 0.8 * peak
                && coverage[*i] > 0.05
        })
        .map(|(i, _)| i)
        .collect();
    let mut longest = 0;
    let mut run = 0;
    let mut previous = None;
    for &i in &eligible {
        run = if previous == i.checked_sub(1) {
            run + 1
        } else {
            1
        };
        longest = longest.max(run);
        previous = Some(i);
    }
    let k = max_frames.clamp(1, 8).min(longest);
    let mut best: Option<(f32, Vec<usize>)> = None;
    if k > 0 {
        for ids in eligible.windows(k) {
            if ids.windows(2).any(|p| p[1] != p[0] + 1) {
                continue;
            }
            let diff = (prefix[*ids.last().unwrap()] - prefix[ids[0]]) / (k - 1).max(1) as f32;
            let q = activity[ids[k / 2]];
            let merit = diff / ((q.0 + 0.1) * q.1.max(40.));
            if best.as_ref().is_none_or(|b| merit < b.0) {
                best = Some((merit, ids.to_vec()));
            }
        }
    }
    let ids = best.map(|b| b.1).unwrap_or_else(|| {
        vec![
            coverage
                .iter()
                .enumerate()
                .max_by(|a, b| a.1.total_cmp(b.1))
                .unwrap()
                .0,
        ]
    });
    let mut pixels = vec![0.; w * h];
    for &i in &ids {
        for (d, &s) in pixels.iter_mut().zip(&record.frames[i].pixels) {
            *d += s as f32 / ids.len() as f32;
        }
    }
    let stability = ids
        .windows(2)
        .map(|p| {
            crate::frame_mean_abs_diff(&record.frames[p[0]].pixels, &record.frames[p[1]].pixels)
                .unwrap()
        })
        .sum::<f32>()
        / (ids.len() - 1).max(1) as f32;
    Some(FusedFrame {
        pixels,
        indices: ids,
        stability,
    })
}

/// Separable Gaussian with clamped edges. Panics on malformed dimensions,
/// nonfinite/nonpositive sigma. Used only before mask erosion.
pub fn gaussian(a: &[f32], w: usize, h: usize, sigma: f32) -> Vec<f32> {
    assert!(w > 0 && h > 0 && w.checked_mul(h) == Some(a.len()) && sigma.is_finite() && sigma > 0.);
    let r = (3. * sigma).ceil() as isize;
    let mut kernel: Vec<_> = (-r..=r)
        .map(|i| (-0.5 * (i as f32 / sigma).powi(2)).exp())
        .collect();
    let sum = kernel.iter().sum::<f32>();
    for k in &mut kernel {
        *k /= sum;
    }
    let mut tmp = vec![0.; a.len()];
    let mut out = tmp.clone();
    for y in 0..h {
        for x in 0..w {
            tmp[y * w + x] = kernel
                .iter()
                .enumerate()
                .map(|(j, &k)| {
                    k * a[y * w + (x as isize + j as isize - r).clamp(0, w as isize - 1) as usize]
                })
                .sum();
        }
    }
    for y in 0..h {
        for x in 0..w {
            out[y * w + x] = kernel
                .iter()
                .enumerate()
                .map(|(j, &k)| {
                    k * tmp[(y as isize + j as isize - r).clamp(0, h as isize - 1) as usize * w + x]
                })
                .sum();
        }
    }
    out
}
fn percentile(v: &[f32], q: usize) -> f32 {
    let mut a = v.to_vec();
    a.sort_by(f32::total_cmp);
    a[(a.len() - 1) * q / 100]
}

/// Codec-canonical geometry. Quantization is idempotent; original floating
/// point evidence is retained separately by the matcher.
pub(crate) fn canonical_ridges(pixels: &[f32]) -> Vec<f32> {
    pixels
        .iter()
        .map(|v| ((v / 3.).clamp(-1., 1.) * 127.).round() * (3. / 127.))
        .collect()
}

/// Doubled-angle structure tensor from a normalized field, excluding missing
/// contact gradients. Used identically for live and deserialized geometry.
pub(crate) fn normalized_orientation(
    pixels: &[f32],
    mask: &[bool],
    w: usize,
    h: usize,
) -> Vec<[f32; 2]> {
    let mut xx = vec![0.; pixels.len()];
    let mut yy = xx.clone();
    let mut xy = xx.clone();
    for y in 1..h - 1 {
        for x in 1..w - 1 {
            let i = y * w + x;
            if [i - 1, i + 1, i - w, i + w].iter().all(|&j| mask[j]) {
                let gx = (pixels[i + 1] - pixels[i - 1]) * 0.5;
                let gy = (pixels[i + w] - pixels[i - w]) * 0.5;
                xx[i] = gx * gx;
                yy[i] = gy * gy;
                xy[i] = gx * gy;
            }
        }
    }
    let xx = gaussian(&xx, w, h, 3.);
    let yy = gaussian(&yy, w, h, 3.);
    let xy = gaussian(&xy, w, h, 3.);
    (0..pixels.len())
        .map(|i| {
            if !mask[i] {
                return [0.; 2];
            }
            let a = xx[i] - yy[i];
            let b = 2. * xy[i];
            let n = a.hypot(b).max(1e-6);
            [a / n, b / n]
        })
        .collect()
}

pub fn extract(
    raw: &[f32],
    background: &[u16],
    w: usize,
    h: usize,
    stability: f32,
) -> Option<RidgeImage> {
    if w < 8
        || h < 8
        || w.checked_mul(h)? != raw.len()
        || raw
            .iter()
            .any(|v| !v.is_finite() || !(0.0..=16383.0).contains(v))
    {
        return None;
    }
    let mut signal = raw.to_vec();
    // A nonuniform/zero background may be clipped or contain residual contact.
    // Subtract only the small high-frequency calibration component of a flat,
    // nonclipped background. Never subtract its DC / large shading component.
    if background.len() == raw.len() {
        let b: Vec<_> = background.iter().map(|&x| x as f32).collect();
        let mean = b.iter().sum::<f32>() / b.len() as f32;
        let sd = (b.iter().map(|x| (x - mean).powi(2)).sum::<f32>() / b.len() as f32).sqrt();
        // Flatness is an AC spread bound, not a ratio to the DC operating point.
        if sd < 300. && background.iter().all(|&x| x > 0 && x < 16383) {
            let smooth = gaussian(&b, w, h, 2.);
            for ((s, b), low) in signal.iter_mut().zip(b).zip(smooth) {
                *s -= b - low;
            }
        }
    }
    let low = gaussian(&signal, w, h, 0.8);
    let high = gaussian(&signal, w, h, 3.0);
    let band: Vec<_> = low.iter().zip(high).map(|(&a, b)| a - b).collect();
    let square: Vec<_> = band.iter().map(|x| x * x).collect();
    let energy = gaussian(&square, w, h, 3.);
    let threshold = (percentile(&energy, 80) * 0.12).max(40f32.powi(2));
    // Exclude neighborhoods of clipped/constant regions and sensor borders.
    let valid: Vec<_> = raw
        .iter()
        .map(|&x| if x > 1. && x < 16382. { 1. } else { 0. })
        .collect();
    let support = gaussian(&valid, w, h, 1.5);
    let mean = gaussian(&band, w, h, 5.);
    let mut pixels = vec![0.; raw.len()];
    let mut mask = vec![false; raw.len()];
    for y in 3..h - 3 {
        for x in 3..w - 3 {
            let i = y * w + x;
            if energy[i] > threshold && support[i] > 0.995 {
                mask[i] = true;
                pixels[i] = ((band[i] - mean[i]) / energy[i].sqrt().max(40.)).clamp(-3., 3.);
            }
        }
    }
    let mut xx = vec![0.; raw.len()];
    let mut yy = xx.clone();
    let mut xy = xx.clone();
    for y in 1..h - 1 {
        for x in 1..w - 1 {
            let i = y * w + x;
            let gx = (band[i + 1] - band[i - 1]) * 0.5;
            let gy = (band[i + w] - band[i - w]) * 0.5;
            xx[i] = gx * gx;
            yy[i] = gy * gy;
            xy[i] = gx * gy;
        }
    }
    let xx = gaussian(&xx, w, h, 3.);
    let yy = gaussian(&yy, w, h, 3.);
    let xy = gaussian(&xy, w, h, 3.);
    let mut orientation = vec![[0.; 2]; raw.len()];
    let mut count = 0.;
    let mut contrast = 0.;
    let mut coherence = 0.;
    for i in 0..raw.len() {
        if mask[i] {
            let a = xx[i] - yy[i];
            let b = 2. * xy[i];
            let norm = (a * a + b * b).sqrt().max(1e-6);
            orientation[i] = [a / norm, b / norm];
            coherence += norm / (xx[i] + yy[i] + 1e-6);
            count += 1.;
            contrast += energy[i].sqrt();
        }
    }
    Some(RidgeImage {
        width: w,
        height: h,
        pixels,
        mask,
        orientation,
        quality: Quality {
            contact_fraction: count / raw.len() as f32,
            ridge_contrast: contrast / count.max(1.),
            coherence: coherence / count.max(1.),
            clarity: coherence / count.max(1.) * count / raw.len() as f32,
            stability,
        },
    })
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::dataset::{PressMetadata, TimedFrame};
    fn wave(dc: f32) -> Vec<f32> {
        (0..150 * 52)
            .map(|i| dc + 300. * (i as f32 % 150. * std::f32::consts::TAU / 8.).cos())
            .collect()
    }
    #[test]
    fn invalid_input_and_contact_edges() {
        assert!(extract(&[f32::NAN; 64], &[], 8, 8, 0.).is_none());
        assert!(extract(&[0.; 63], &[], 8, 8, 0.).is_none());
        let mut p = wave(3000.);
        for y in 0..52 {
            for x in 80..150 {
                p[y * 150 + x] = 0.;
            }
        }
        let a = extract(&p, &[], 150, 52, 0.).unwrap();
        assert!(a.quality.contact_fraction > 0.25 && a.quality.contact_fraction < 0.55);
        for y in 0..52 {
            assert!(!a.mask[y * 150]);
            for x in 90..150 {
                assert!(!a.mask[y * 150 + x]);
            }
        }
    }
    #[test]
    fn calibration_fpn_and_degenerate_background() {
        let clean = wave(4000.);
        let bg: Vec<u16> = (0..7800)
            .map(|i| 3000 + if (i / 150) % 2 == 0 { 70 } else { 0 })
            .collect();
        let striped: Vec<_> = clean
            .iter()
            .zip(&bg)
            .map(|(&p, &b)| p + b as f32 - 3035.)
            .collect();
        let a = extract(&clean, &[], 150, 52, 0.).unwrap();
        let b = extract(&striped, &bg, 150, 52, 0.).unwrap();
        let err = a
            .pixels
            .iter()
            .zip(&b.pixels)
            .map(|(a, b)| (a - b).powi(2))
            .sum::<f32>()
            / 7800.;
        assert!(err < 0.002, "{err}");
        let c = extract(&clean, &vec![0; 7800], 150, 52, 0.).unwrap();
        assert_eq!(a.pixels, c.pixels);
        let shifted_bg: Vec<_> = bg.iter().map(|&v| v + 2000).collect();
        let shifted_raw: Vec<_> = striped.iter().map(|&v| v + 2000.).collect();
        let shifted = extract(&shifted_raw, &shifted_bg, 150, 52, 0.).unwrap();
        assert!(
            b.pixels
                .iter()
                .zip(shifted.pixels)
                .all(|(a, b)| (a - b).abs() < 0.002)
        );
    }
    #[test]
    fn fusion_reduces_seeded_noise() {
        let clean = wave(4000.);
        let mut state = 42u32;
        let frames = (0..10)
            .map(|i| TimedFrame {
                timestamp_ms: 120 + i * 40,
                pixels: clean
                    .iter()
                    .map(|&p| {
                        state = state.wrapping_mul(1664525).wrapping_add(1013904223);
                        (p + ((state >> 16) as f32 / 65535. - 0.5) * 120.) as u16
                    })
                    .collect(),
            })
            .collect();
        let r = PressRecord {
            meta: PressMetadata {
                width: 150,
                height: 52,
                ..Default::default()
            },
            background: vec![0; 7800],
            frames,
        };
        let fused = fuse_steady(&r, 5).unwrap();
        let mse = |p: &[f32]| {
            p.iter()
                .zip(&clean)
                .map(|(a, b)| (a - b).powi(2))
                .sum::<f32>()
                / 7800.
        };
        let single = select_single_frame_at_ms(&r, 200).unwrap();
        assert!(mse(&fused.pixels) < mse(&single.pixels) * 0.4);
    }
    #[test]
    fn zero_background_and_dc_invariance() {
        let a = extract(&wave(3000.), &vec![0; 7800], 150, 52, 0.).unwrap();
        let b = extract(&wave(7000.), &vec![0; 7800], 150, 52, 0.).unwrap();
        assert!(a.quality.contact_fraction > 0.7);
        assert!(
            a.pixels
                .iter()
                .zip(b.pixels)
                .all(|(x, y)| (x - y).abs() < 0.001)
        );
        let empty = extract(&vec![0.; 7800], &vec![0; 7800], 150, 52, 0.).unwrap();
        assert_eq!(empty.quality.contact_fraction, 0.);
        assert!(extract(&[], &[], 0, 0, 0.).is_none());
    }
    #[test]
    fn selection_and_fallback() {
        let frames = (0..9)
            .map(|i| TimedFrame {
                timestamp_ms: i * 50,
                pixels: wave(if i < 3 {
                    3000. + i as f32 * 200.
                } else {
                    3600.
                })
                .iter()
                .map(|x| *x as u16)
                .collect(),
            })
            .collect();
        let mut r = PressRecord {
            meta: PressMetadata {
                width: 150,
                height: 52,
                ..Default::default()
            },
            background: vec![0; 7800],
            frames,
        };
        let f = fuse_steady(&r, 4).unwrap();
        assert_eq!(f.indices.len(), 4);
        assert!(f.indices[0] >= 3);
        assert_eq!(f.stability, 0.);
        assert_eq!(select_single_frame_at_ms(&r, 200).unwrap().indices, [4]);
        r.frames.truncate(1);
        assert_eq!(fuse_steady(&r, 5).unwrap().indices, [0]);
        r.frames.clear();
        assert!(fuse_steady(&r, 5).is_none());
    }
    #[test]
    fn raw_selector_ignores_dc_and_flat_frames_and_preserves_contiguity() {
        let clean = wave(4000.);
        let frames = (0..12)
            .map(|i| {
                let pixels = if !(3..=10).contains(&i) {
                    vec![3000; 7800]
                } else {
                    (0..7800)
                        .map(|j| clean[(j + if i < 6 { i * 7 } else { 0 }) % 7800] as u16)
                        .collect()
                };
                TimedFrame {
                    timestamp_ms: i as u32 * 40,
                    pixels,
                }
            })
            .collect();
        let mut r = PressRecord {
            meta: PressMetadata {
                width: 150,
                height: 52,
                ..Default::default()
            },
            background: vec![0; 7800],
            frames,
        };
        let f = fuse_steady(&r, 5).unwrap();
        assert_eq!(f.indices, [6, 7, 8, 9, 10]);
        for frame in &mut r.frames {
            for p in &mut frame.pixels {
                *p += 2000;
            }
        }
        let shifted = fuse_steady(&r, 5).unwrap();
        assert_eq!(shifted.indices, f.indices);
        assert!(
            f.pixels
                .iter()
                .zip(shifted.pixels)
                .all(|(a, b)| (b - a - 2000.).abs() < 0.002)
        );
        assert_eq!(fuse_steady(&r, 0).unwrap().indices.len(), 1);
        r.frames[0].pixels.pop();
        assert!(fuse_steady(&r, 5).is_none());
    }
}
