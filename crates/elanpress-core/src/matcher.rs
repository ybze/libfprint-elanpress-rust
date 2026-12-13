//! Small-sensor two-stage matcher. Scores are similarity measurements, NOT
//! calibrated probabilities or a production authentication decision.
use crate::fft::{Complex, Fft2D};
use crate::preprocess::{RidgeImage, canonical_ridges, normalized_orientation};

const FW: usize = 128;
const FH: usize = 64;
// At least ~28 ridge-scale (8x8) neighborhoods. A few parallel
// ridge cycles in a tiny overlap are not sufficient identity evidence.
const MIN_OVERLAP: usize = 1800;

pub type ComponentScores = [f32; 10];
pub const ABLATION_NAMES: [&str; 10] = [
    "tight",
    "+phase",
    "+unique",
    "+fine",
    "+area",
    "combined",
    "no-phase",
    "no-unique",
    "no-fine",
    "no-area",
];
#[derive(Clone, Copy, Debug, Default)]
pub struct MatchScore {
    pub score: f32,
    pub blpoc_peak: f32,
    pub psr: f32,
    pub overlap_px: usize,
    pub overlap_ratio: f32,
    pub global_ncc: f32,
    pub local_block_ncc: f32,
    pub strong_block_ratio: f32,
    pub orientation_consistency: f32,
    pub local_orientation_consistency: f32,
    pub shift_coherence: f32,
    /// Full-resolution aligned overlap phase/detail diagnostics (not coarse POC).
    pub aligned_peak: f32,
    pub aligned_psr: f32,
    pub fine_ncc: f32,
    pub tangent_ncc: f32,
    pub tangent_margin: f32,
    pub period_margin: f32,
    pub area_confidence: f32,
    /// Component additions and leave-one-component-out scores; ABLATION_NAMES.
    pub ablations: ComponentScores,
    pub blocks: usize,
    pub dx: f32,
    pub dy: f32,
    pub angle_deg: f32,
}
#[derive(Clone)]
pub struct PreparedFrame {
    image: RidgeImage,
    // Pose proposals/refinement use codec-canonical ridges, while verification
    // retains the original f32 image. This avoids lossy storage flipping discrete
    // search basins; it does not quantize or relax identity evidence.
    alignment: RidgeImage,
    spectrum: Vec<Complex>,
    contact: usize,
}
impl PreparedFrame {
    pub fn image(&self) -> &RidgeImage {
        &self.image
    }
}
pub struct PreparedProbe {
    frame: PreparedFrame,
    rotations: Vec<(f32, Vec<Complex>)>,
}
pub struct Matcher {
    fft: Fft2D,
    detail_fft: Fft2D,
}
#[derive(Clone, Copy, Default)]
struct Pose {
    dx: f32,
    dy: f32,
    angle: f32,
    peak: f32,
    psr: f32,
}

fn sample(a: &RidgeImage, x: f32, y: f32) -> Option<(f32, [f32; 2])> {
    if x < 0. || y < 0. || x >= a.width as f32 - 1. || y >= a.height as f32 - 1. {
        return None;
    }
    let ix = x as usize;
    let iy = y as usize;
    let i = iy * a.width + ix;
    if ![i, i + 1, i + a.width, i + a.width + 1]
        .iter()
        .all(|&i| a.mask[i])
    {
        return None;
    }
    let fx = x - ix as f32;
    let fy = y - iy as f32;
    let v = (1. - fy) * ((1. - fx) * a.pixels[i] + fx * a.pixels[i + 1])
        + fy * ((1. - fx) * a.pixels[i + a.width] + fx * a.pixels[i + a.width + 1]);
    Some((v, a.orientation[i]))
}
fn spectrum(fft: &Fft2D, a: &RidgeImage, angle: f32) -> Vec<Complex> {
    let mut out = vec![Complex::default(); FW * FH];
    let (s, c) = angle.to_radians().sin_cos();
    for y in 0..FH {
        for x in 0..FW {
            let px = (x as f32 - FW as f32 / 2.) * 2.;
            let py = (y as f32 - FH as f32 / 2.) * 2.;
            let sx = c * px + s * py + (a.width as f32 - 1.) / 2.;
            let sy = -s * px + c * py + (a.height as f32 - 1.) / 2.;
            if let Some((v, _)) = sample(a, sx, sy) {
                out[y * FW + x].re = v;
            }
        }
    }
    fft.transform(&mut out, false);
    // Band-limited phase-only correlation. Suppress shading and near-Nyquist
    // interpolation artifacts; wavelength 5..25 original pixels retained.
    for y in 0..FH {
        for x in 0..FW {
            let i = y * FW + x;
            let fx = x.min(FW - x) as f32 / FW as f32;
            let fy = y.min(FH - y) as f32 / FH as f32;
            let f = (fx * fx + fy * fy).sqrt();
            let norm = out[i].norm_sqr().sqrt();
            if !(0.08..=0.40).contains(&f) || norm < 1e-6 {
                out[i] = Complex::default();
            } else {
                out[i].re /= norm;
                out[i].im /= norm;
            }
        }
    }
    out
}
impl Default for Matcher {
    fn default() -> Self {
        Self::new()
    }
}
impl Matcher {
    pub fn new() -> Self {
        Self {
            fft: Fft2D::new(FW, FH),
            // Aligned verification evaluates only the refined zero-lag pose.
            // Interior taper support is <=44px tall. Uniqueness shifts are
            // measured without circular wraparound in the spatial domain.
            detail_fft: Fft2D::new(256, 64),
        }
    }
    /// Prepare an immutable 150x52 patch. Panics for unsupported dimensions or
    /// malformed buffers; `preprocess::extract` supplies validated images.
    pub fn prepare(&self, image: RidgeImage) -> PreparedFrame {
        assert!(
            image.width == 150
                && image.height == 52
                && image.pixels.len() == 7800
                && image.mask.len() == 7800
                && image.orientation.len() == 7800
                && image.pixels.iter().all(|x| x.is_finite()),
            "matcher requires a finite 150x52 ridge image"
        );
        let mut alignment = image.clone();
        alignment.pixels = canonical_ridges(&image.pixels);
        alignment.orientation = normalized_orientation(&alignment.pixels, &alignment.mask, 150, 52);
        let spectrum = spectrum(&self.fft, &alignment, 0.);
        let contact = image.mask.iter().filter(|&&x| x).count();
        PreparedFrame {
            image,
            alignment,
            spectrum,
            contact,
        }
    }
    /// Rotation spectra are shared across ALL gallery patches for a probe.
    pub fn prepare_probe(&self, frame: PreparedFrame) -> PreparedProbe {
        let rotations = (-14..=14)
            .map(|i| {
                let a = i as f32 * 4.;
                (a, spectrum(&self.fft, &frame.alignment, a))
            })
            .collect();
        PreparedProbe { frame, rotations }
    }
    /// Match a probe against an ordered immutable gallery. Worker count is
    /// explicit; no global thread pool or persistent background service. `skip`
    /// supports leave-one-out without accidentally comparing a patch to itself.
    pub fn compare_gallery(
        &self,
        gallery: &[PreparedFrame],
        probe: &PreparedProbe,
        skip: Option<usize>,
        workers: usize,
    ) -> Vec<MatchScore> {
        if gallery.is_empty() {
            return Vec::new();
        }
        let workers = workers.max(1).min(gallery.len());
        if workers == 1 {
            return gallery
                .iter()
                .enumerate()
                .map(|(i, t)| {
                    if Some(i) == skip {
                        MatchScore::default()
                    } else {
                        self.compare(t, probe)
                    }
                })
                .collect();
        }
        let chunk = gallery.len().div_ceil(workers);
        std::thread::scope(|scope| {
            let handles: Vec<_> = gallery
                .chunks(chunk)
                .enumerate()
                .map(|(c, part)| {
                    scope.spawn(move || {
                        part.iter()
                            .enumerate()
                            .map(|(i, t)| {
                                if Some(c * chunk + i) == skip {
                                    MatchScore::default()
                                } else {
                                    self.compare(t, probe)
                                }
                            })
                            .collect::<Vec<_>>()
                    })
                })
                .collect();
            handles
                .into_iter()
                .flat_map(|h| h.join().expect("gallery matcher worker panicked"))
                .collect()
        })
    }
    /// Audit an externally supplied rigid pose without candidate search. Uses
    /// exactly the same verification path; does not authorize authentication.
    pub fn compare_at_pose(
        &self,
        template: &PreparedFrame,
        probe: &PreparedFrame,
        dx: f32,
        dy: f32,
        angle_deg: f32,
    ) -> MatchScore {
        if !dx.is_finite()
            || !dy.is_finite()
            || !angle_deg.is_finite()
            || dx.abs() > 150.
            || dy.abs() > 52.
            || angle_deg.abs() > 180.
        {
            return MatchScore::default();
        }
        verify(
            template,
            probe,
            Pose {
                dx,
                dy,
                angle: angle_deg,
                ..Pose::default()
            },
            &self.detail_fft,
        )
    }

    pub fn compare(&self, template: &PreparedFrame, probe: &PreparedProbe) -> MatchScore {
        if template.contact < MIN_OVERLAP || probe.frame.contact < MIN_OVERLAP {
            return MatchScore::default();
        }
        let mut poses = Vec::new();
        let mut corr = vec![Complex::default(); FW * FH];
        let mut scratch = [Complex::default(); FH];
        let mut scan = |indices: &[usize]| {
            let mut poses = Vec::new();
            for pair in indices.chunks(2) {
                let first = &probe.rotations[pair[0]];
                let second = pair.get(1).map(|&i| &probe.rotations[i]);
                // Two Hermitian correlation spectra -> two real surfaces in
                // the real/imaginary parts of a single inverse complex FFT.
                for (i, d) in corr.iter_mut().enumerate() {
                    let a = template.spectrum[i] * first.1[i].conj();
                    let b =
                        second.map_or(Complex::default(), |s| template.spectrum[i] * s.1[i].conj());
                    *d = Complex::new(a.re - b.im, a.im + b.re);
                }
                self.fft
                    .transform_with_scratch(&mut corr, true, &mut scratch);
                poses.extend(coarse_peaks(&corr, first.0, false));
                if let Some(second) = second {
                    poses.extend(coarse_peaks(&corr, second.0, true));
                }
            }
            poses
        };
        // 8-degree coarse sweep; evaluate adjacent 4-degree rotations only for
        // the four strongest coarse angles. Keep the same translation basins.
        poses.extend(scan(
            &(0..probe.rotations.len()).step_by(2).collect::<Vec<_>>(),
        ));
        poses.sort_by(|a, b| b.psr.total_cmp(&a.psr));
        let mut angles = Vec::new();
        for p in &poses {
            let index = ((p.angle + 56.) / 4.).round() as usize;
            if !angles.contains(&index) {
                angles.push(index);
            }
            if angles.len() == 4 {
                break;
            }
        }
        let mut extra = Vec::new();
        for index in angles {
            for neighbor in [
                index.checked_sub(1),
                (index + 1 < probe.rotations.len()).then_some(index + 1),
            ]
            .into_iter()
            .flatten()
            {
                if !extra.contains(&neighbor) {
                    extra.push(neighbor);
                }
            }
        }
        poses.extend(scan(&extra));
        poses.sort_by(|a, b| b.psr.total_cmp(&a.psr));
        // Keep distinct translation/angle basins, not 10 copies of one peak.
        let mut candidates: Vec<Pose> = Vec::new();
        for p in poses {
            if candidates.iter().all(|q| {
                (p.dx - q.dx).abs() > 5.
                    || (p.dy - q.dy).abs() > 5.
                    || (p.angle - q.angle).abs() > 5.
            }) {
                candidates.push(p);
            }
            if candidates.len() == 4 {
                break;
            }
        }
        let mut refined = Vec::new();
        for p in candidates {
            let mut best = p;
            let mut value = -1.;
            // Hierarchical refinement to 0.5px/0.5deg, avoiding a wasteful
            // exhaustive fine Cartesian search.
            for (translation, angle_step) in [(2., 2.), (1., 1.), (0.5, 0.5)] {
                let center = best;
                value = -1.;
                for ai in -1..=1 {
                    for dx in -1..=1 {
                        for dy in -1..=1 {
                            let q = Pose {
                                dx: center.dx + dx as f32 * translation,
                                dy: center.dy + dy as f32 * translation,
                                angle: center.angle + ai as f32 * angle_step,
                                ..p
                            };
                            let stride = if translation > 0.5 { 4 } else { 3 };
                            let (ncc, n, _, _) =
                                global(&template.alignment, &probe.frame.alignment, q, stride);
                            let ratio = n as f32 * (stride * stride) as f32
                                / template.contact.min(probe.frame.contact) as f32;
                            if n * stride * stride >= MIN_OVERLAP && ratio >= 0.35 && ncc > value {
                                value = ncc;
                                best = q;
                            }
                        }
                    }
                }
            }
            if value > 0. {
                refined.push((value, best));
            }
        }
        refined.sort_by(|a, b| b.0.total_cmp(&a.0));
        let mut best = MatchScore::default();
        let mut previous: Option<Pose> = None;
        for (_, p) in refined.into_iter().take(2) {
            if previous.is_some_and(|q| p.dx == q.dx && p.dy == q.dy && p.angle == q.angle) {
                continue;
            }
            previous = Some(p);
            let mut score = verify(template, &probe.frame, p, &self.detail_fft);
            for (s, b) in score.ablations.iter_mut().zip(best.ablations) {
                *s = s.max(b);
            }
            if score.score > best.score {
                best = score;
            } else {
                best.ablations = score.ablations;
            }
        }
        best
    }
}
fn coarse_peaks(corr: &[Complex], angle: f32, imaginary: bool) -> Vec<Pose> {
    let at = |i: usize| if imaginary { corr[i].im } else { corr[i].re };
    let total = (0..corr.len()).map(at).sum::<f32>();
    let total_sq = (0..corr.len()).map(|i| at(i) * at(i)).sum::<f32>();
    let mut peaks = Vec::new();
    for y in 0..FH {
        for x in 0..FW {
            let dx = if x > FW / 2 {
                x as i32 - FW as i32
            } else {
                x as i32
            };
            let dy = if y > FH / 2 {
                y as i32 - FH as i32
            } else {
                y as i32
            };
            if dx.abs() > 56 || dy.abs() > 24 {
                continue;
            }
            let i = y * FW + x;
            let v = at(i);
            if v < at(y * FW + (x + 1) % FW)
                || v < at(y * FW + (x + FW - 1) % FW)
                || v < at(((y + 1) % FH) * FW + x)
                || v < at(((y + FH - 1) % FH) * FW + x)
            {
                continue;
            }
            peaks.push((v, i));
        }
    }
    peaks.sort_by(|a, b| b.0.total_cmp(&a.0));
    peaks
        .iter()
        .take(3)
        .map(|&(peak, i)| {
            let x = i % FW;
            let y = i / FW;
            let dx = if x > FW / 2 {
                x as f32 - FW as f32
            } else {
                x as f32
            } * 2.;
            let dy = if y > FH / 2 {
                y as f32 - FH as f32
            } else {
                y as f32
            } * 2.;
            let mut sum = total;
            let mut sq = total_sq;
            for oy in -2isize..=2 {
                for ox in -2isize..=2 {
                    let xx = (x as isize + ox).rem_euclid(FW as isize) as usize;
                    let yy = (y as isize + oy).rem_euclid(FH as isize) as usize;
                    let v = at(yy * FW + xx);
                    sum -= v;
                    sq -= v * v;
                }
            }
            let n = (FW * FH - 25) as f32;
            let mean = sum / n;
            let sd = (sq / n - mean * mean).max(1e-12).sqrt();
            Pose {
                dx,
                dy,
                angle,
                peak,
                psr: (peak - mean) / sd,
            }
        })
        .collect()
}

#[derive(Default)]
struct Stats {
    n: usize,
    a: f32,
    b: f32,
    aa: f32,
    bb: f32,
    ab: f32,
}
impl Stats {
    fn add(&mut self, a: f32, b: f32) {
        self.n += 1;
        self.a += a;
        self.b += b;
        self.aa += a * a;
        self.bb += b * b;
        self.ab += a * b;
    }
    fn ncc(&self) -> f32 {
        let n = self.n.max(1) as f32;
        ((self.ab - self.a * self.b / n)
            / ((self.aa - self.a * self.a / n).max(0.) * (self.bb - self.b * self.b / n).max(0.))
                .sqrt()
                .max(1e-6))
        .clamp(-1., 1.)
    }
}
fn global(a: &RidgeImage, b: &RidgeImage, p: Pose, stride: usize) -> (f32, usize, f32, f32) {
    let mut st = Stats::default();
    let mut orient = 0.;
    let (s2, c2) = (2. * p.angle.to_radians()).sin_cos();
    let (s, c) = p.angle.to_radians().sin_cos();
    for y in (0..a.height).step_by(stride) {
        for x in (0..a.width).step_by(stride) {
            let i = y * a.width + x;
            if !a.mask[i] {
                continue;
            }
            let tx = x as f32 - (a.width as f32 - 1.) / 2. - p.dx;
            let ty = y as f32 - (a.height as f32 - 1.) / 2. - p.dy;
            let sx = c * tx + s * ty + (b.width as f32 - 1.) / 2.;
            let sy = -s * tx + c * ty + (b.height as f32 - 1.) / 2.;
            if let Some((v, o)) = sample(b, sx, sy) {
                st.add(a.pixels[i], v);
                if stride == 1 {
                    let t = a.orientation[i];
                    orient += t[0] * (c2 * o[0] - s2 * o[1]) + t[1] * (s2 * o[0] + c2 * o[1]);
                }
            }
        }
    }
    (st.ncc(), st.n, orient / st.n.max(1) as f32, 0.)
}
fn verify(a: &PreparedFrame, b: &PreparedFrame, p: Pose, fft: &Fft2D) -> MatchScore {
    let w = a.image.width;
    let h = a.image.height;
    // Warp once; local micro-shifts operate in the reference coordinate system.
    let mut warped = vec![0.; w * h];
    let mut warped_alignment = vec![0.; w * h];
    let mut valid = vec![false; w * h];
    let mut warped_orientation = vec![[0.; 2]; w * h];
    let (s2, c2) = (2. * p.angle.to_radians()).sin_cos();
    let (s, c) = p.angle.to_radians().sin_cos();
    let mut st = Stats::default();
    let mut orient = 0f32;
    for y in 0..h {
        for x in 0..w {
            let tx = x as f32 - (w as f32 - 1.) / 2. - p.dx;
            let ty = y as f32 - (h as f32 - 1.) / 2. - p.dy;
            let sx = c * tx + s * ty + (b.image.width as f32 - 1.) / 2.;
            let sy = -s * tx + c * ty + (b.image.height as f32 - 1.) / 2.;
            if let Some((v, o)) = sample(&b.image, sx, sy) {
                warped_orientation[y * w + x] = [c2 * o[0] - s2 * o[1], s2 * o[0] + c2 * o[1]];
                warped[y * w + x] = v;
                // Estimate the ONE shared displacement field on canonical
                // ridges, but evaluate every evidence channel on original data.
                warped_alignment[y * w + x] = sample(&b.alignment, sx, sy).expect("same mask").0;
                valid[y * w + x] = true;
                let i = y * w + x;
                if a.image.mask[i] {
                    st.add(a.image.pixels[i], v);
                    let t = a.image.orientation[i];
                    let o = warped_orientation[i];
                    orient += t[0] * o[0] + t[1] * o[1];
                }
            }
        }
    }
    let n = st.n;
    let ncc = st.ncc();
    let orient = orient / n.max(1) as f32;
    let ratio = n as f32 / a.contact.min(b.contact).max(1) as f32;
    if n < MIN_OVERLAP || ratio < 0.35 {
        return MatchScore::default();
    }
    let mut blocks = Vec::new();
    let mut sum = 0.;
    let mut strong = 0.;
    let mut local_orientation = 0.;
    let min_x = a
        .image
        .mask
        .iter()
        .enumerate()
        .filter(|(_, v)| **v)
        .map(|(i, _)| i % w)
        .min()
        .unwrap_or(2)
        .clamp(2, w - 18);
    let min_y = a
        .image
        .mask
        .iter()
        .enumerate()
        .filter(|(_, v)| **v)
        .map(|(i, _)| i / w)
        .min()
        .unwrap_or(2)
        .clamp(2, h - 18);
    for by in (min_y..h - 17).step_by(16) {
        for bx in (min_x..w - 17).step_by(16) {
            let mut best = (-1f32, 0i32, 0i32, 0usize);
            for dy in -1i32..=1 {
                for dx in -1i32..=1 {
                    let mut st = Stats::default();
                    for y in by..by + 16 {
                        for x in bx..bx + 16 {
                            let i = y * w + x;
                            let j = (y as i32 + dy) as usize * w + (x as i32 + dx) as usize;
                            if a.image.mask[i] && valid[j] {
                                st.add(a.alignment.pixels[i], warped_alignment[j]);
                            }
                        }
                    }
                    if st.n >= 112 {
                        let v = st.ncc() - 0.01 * (dx * dx + dy * dy) as f32;
                        if v > best.0 {
                            best = (v, dx, dy, st.n);
                        }
                    }
                }
            }
            if best.3 > 0 {
                let mut block_stats = Stats::default();
                let mut block_orientation = 0.;
                let mut count = 0usize;
                for y in by..by + 16 {
                    for x in bx..bx + 16 {
                        let i = y * w + x;
                        let j = (y as i32 + best.2) as usize * w + (x as i32 + best.1) as usize;
                        if a.image.mask[i] && valid[j] {
                            block_stats.add(a.image.pixels[i], warped[j]);
                            let t = a.image.orientation[i];
                            let o = warped_orientation[j];
                            block_orientation += t[0] * o[0] + t[1] * o[1];
                            count += 1;
                        }
                    }
                }
                local_orientation += block_orientation / count.max(1) as f32;
                let block_ncc =
                    block_stats.ncc() - 0.01 * (best.1 * best.1 + best.2 * best.2) as f32;
                sum += block_ncc;
                if block_ncc >= 0.65 {
                    strong += 1.;
                }
                blocks.push((bx, by, best.1, best.2));
            }
        }
    }
    if blocks.len() < 6 {
        return MatchScore::default();
    }
    let local = sum / blocks.len() as f32;
    let strong = strong / blocks.len() as f32;
    let mut variation = 0f32;
    let mut edges = 0f32;
    for (i, a) in blocks.iter().enumerate() {
        for b in &blocks[i + 1..] {
            if a.0.abs_diff(b.0) + a.1.abs_diff(b.1) == 16 {
                variation += ((a.2 - b.2).pow(2) + (a.3 - b.3).pow(2)) as f32;
                edges += 1.;
            }
        }
    }
    let coherence = if edges > 0. {
        (-variation / edges / 8.).exp()
    } else {
        0.
    };
    // One shared +/-1px field for every channel; no independent detail search.
    // Bilinear interpolation avoids artificial high-frequency tile seams.
    let corrected = elastic_warp(&warped, &valid, w, h, min_x, min_y, &blocks);
    let detail = detail_evidence(
        &a.image,
        &a.alignment.orientation,
        &warped,
        &corrected,
        &valid,
        fft,
    );
    let base = (0.50 * ncc.max(0.) + 0.35 * local.max(0.) + 0.15 * strong)
        * (0.8 + 0.2 * orient.max(0.))
        * (0.85 + 0.15 * coherence);
    // Half the ideal band-limited impulse means half the retained Fourier
    // phases lock. PSR>=8 additionally requires contrast against the 2D surface.
    let ideal_peak = std::f32::consts::PI * (0.33f32.powi(2) - 0.08f32.powi(2));
    let phase = (detail.0 / (0.5 * ideal_peak))
        .clamp(0., 1.)
        .min((detail.1 / 8.).clamp(0., 1.));
    // A 0.1 NCC drop at both tangent and one-period displacements is the
    // engineering evidence scale, not a population-calibrated probability.
    let unique = (detail.3.min(detail.4) / 0.1).clamp(0., 1.);
    let fine = (detail.2.max(0.) * detail.5.max(0.)).sqrt();
    let area = (n as f32 / (n as f32 + 512.)).sqrt();
    let ablations = component_scores(base, phase, unique, fine, area);
    let score = ablations[5];
    MatchScore {
        score,
        blpoc_peak: p.peak,
        psr: p.psr,
        overlap_px: n,
        overlap_ratio: ratio,
        global_ncc: ncc,
        local_block_ncc: local,
        strong_block_ratio: strong,
        orientation_consistency: orient,
        local_orientation_consistency: local_orientation / blocks.len() as f32,
        shift_coherence: coherence,
        aligned_peak: detail.0,
        aligned_psr: detail.1,
        fine_ncc: detail.2,
        tangent_ncc: detail.5,
        tangent_margin: detail.3,
        period_margin: detail.4,
        area_confidence: area,
        ablations,
        blocks: blocks.len(),
        dx: p.dx,
        dy: p.dy,
        angle_deg: p.angle,
    }
}

fn component_scores(base: f32, phase: f32, unique: f32, fine: f32, area: f32) -> ComponentScores {
    let combine = |p: f32, u: f32, f: f32, a: f32| (base * p * u * f).sqrt().sqrt() * a;
    // A real two-dimensional detail lock can disambiguate a secondary ridge
    // period even when its fundamental NCC is large. A pure stripe has neither
    // along-ridge detail nor a two-axis uniqueness margin.
    let supported_unique = unique.max(fine);
    [
        base,
        (base * phase).sqrt(),
        (base * unique).sqrt(),
        (base * fine).sqrt(),
        base * area,
        combine(phase, supported_unique, fine, area),
        combine(1., supported_unique, fine, area),
        combine(phase, 1., fine, area),
        combine(phase, unique, 1., area),
        combine(phase, supported_unique, fine, 1.),
    ]
}

fn elastic_warp(
    warped: &[f32],
    valid: &[bool],
    w: usize,
    h: usize,
    min_x: usize,
    min_y: usize,
    blocks: &[(usize, usize, i32, i32)],
) -> Vec<f32> {
    let nx = (w - 17 - min_x).div_ceil(16);
    let ny = (h - 17 - min_y).div_ceil(16);
    let mut shifts = vec![[0f32; 2]; nx * ny];
    for &(bx, by, dx, dy) in blocks {
        shifts[(by - min_y) / 16 * nx + (bx - min_x) / 16] = [dx as f32, dy as f32];
    }
    let mut out = warped.to_vec();
    for y in 0..h {
        for x in 0..w {
            let px = ((x as f32 - min_x as f32 - 7.5) / 16.).clamp(0., (nx - 1) as f32);
            let py = ((y as f32 - min_y as f32 - 7.5) / 16.).clamp(0., (ny - 1) as f32);
            let ix = px as usize;
            let iy = py as usize;
            let jx = (ix + 1).min(nx - 1);
            let jy = (iy + 1).min(ny - 1);
            let fx = px - ix as f32;
            let fy = py - iy as f32;
            let mut d = [0f32; 2];
            for (xx, yy, weight) in [
                (ix, iy, (1. - fx) * (1. - fy)),
                (jx, iy, fx * (1. - fy)),
                (ix, jy, (1. - fx) * fy),
                (jx, jy, fx * fy),
            ] {
                for (v, s) in d.iter_mut().zip(shifts[yy * nx + xx]) {
                    *v += weight * s;
                }
            }
            let sx = x as f32 + d[0];
            let sy = y as f32 + d[1];
            if sx < 0. || sy < 0. || sx >= (w - 1) as f32 || sy >= (h - 1) as f32 {
                continue;
            }
            let j = sy as usize * w + sx as usize;
            if ![j, j + 1, j + w, j + w + 1].iter().all(|&j| valid[j]) {
                continue;
            }
            let fx = sx - sx.floor();
            let fy = sy - sy.floor();
            out[y * w + x] = (1. - fy) * ((1. - fx) * warped[j] + fx * warped[j + 1])
                + fy * ((1. - fx) * warped[j + w] + fx * warped[j + w + 1]);
        }
    }
    out
}

/// Full resolution, common *interior* support with a 4px cosine edge taper.
/// Tapering avoids treating shared hard mask boundaries as biometric detail.
fn detail_evidence(
    a: &RidgeImage,
    orientation: &[[f32; 2]],
    warped: &[f32],
    corrected: &[f32],
    valid: &[bool],
    fft: &Fft2D,
) -> (f32, f32, f32, f32, f32, f32) {
    let w = a.width;
    let h = a.height;
    let mut aa = vec![Complex::default(); fft.width * fft.height];
    let mut bb = aa.clone();
    let mut direction = [0f32; 2];
    for (i, &ok) in valid.iter().enumerate() {
        if ok && a.mask[i] {
            direction[0] += orientation[i][0];
            direction[1] += orientation[i][1];
        }
    }
    let normal = 0.5 * direction[1].atan2(direction[0]);
    let (s, c) = normal.sin_cos();
    let mut tangent = Stats::default();
    for y in 4..h - 4 {
        for x in 4..w - 4 {
            let i = y * w + x;
            if !a.mask[i] || !valid[i] {
                continue;
            }
            if [i - 1, i + 1, i - w, i + w]
                .iter()
                .all(|&j| a.mask[j] && valid[j])
            {
                let ta = -s * (a.pixels[i + 1] - a.pixels[i - 1])
                    + c * (a.pixels[i + w] - a.pixels[i - w]);
                let tb = -s * (corrected[i + 1] - corrected[i - 1])
                    + c * (corrected[i + w] - corrected[i - w]);
                tangent.add(ta, tb);
            }
            let mut distance = 4usize;
            for d in 1..=4 {
                if [-1isize, 1].iter().any(|&s| {
                    let ix = (i as isize + s * d as isize) as usize;
                    let iy = (i as isize + s * (d * w) as isize) as usize;
                    !a.mask[ix] || !valid[ix] || !a.mask[iy] || !valid[iy]
                }) {
                    distance = d - 1;
                    break;
                }
            }
            let taper = (std::f32::consts::FRAC_PI_2 * distance as f32 / 4.)
                .sin()
                .powi(2);
            aa[y * fft.width + x].re = a.pixels[i] * taper;
            aa[y * fft.width + x].im = corrected[i] * taper;
        }
    }
    // Pack two real images into one complex forward FFT. Hermitian symmetry
    // recovers their separate spectra; Parseval avoids the inverse transform.
    let mut scratch = vec![Complex::default(); fft.height];
    fft.transform_with_scratch(&mut aa, false, &mut scratch);
    let mut fine_ab = 0f32;
    let mut fine_aa = 0f32;
    let mut fine_bb = 0f32;
    for y in 0..fft.height {
        for x in 0..fft.width {
            let i = y * fft.width + x;
            let fx = x.min(fft.width - x) as f32 / fft.width as f32;
            let fy = y.min(fft.height - y) as f32 / fft.height as f32;
            let f2 = fx * fx + fy * fy;
            if !(0.08f32.powi(2)..=0.33f32.powi(2)).contains(&f2) {
                continue;
            }
            let mirror = (fft.height - y) % fft.height * fft.width + (fft.width - x) % fft.width;
            let z = aa[i];
            let zm = aa[mirror].conj();
            let sa = Complex::new((z.re + zm.re) * 0.5, (z.im + zm.im) * 0.5);
            let sb = Complex::new((z.im - zm.im) * 0.5, (zm.re - z.re) * 0.5);
            let cross = sa * sb.conj();
            if f2 >= 0.18f32.powi(2) {
                fine_ab += cross.re;
                fine_aa += sa.norm_sqr();
                fine_bb += sb.norm_sqr();
            }
            let norm = cross.norm_sqr().sqrt();
            bb[i] = if norm > 1e-6 {
                Complex::new(cross.re / norm, cross.im / norm)
            } else {
                Complex::default()
            };
        }
    }
    let fine = (fine_ab / (fine_aa * fine_bb).sqrt().max(1e-6)).clamp(-1., 1.);
    // At the already-refined pose, evaluate the exact full-res POC origin.
    // Parseval gives the entire sidelobe energy without an inverse FFT or
    // searching for a different (possibly periodic) peak. Exclude origin only.
    let (peak, psr) = phase_at_origin(&bb);
    let margin = |tangent: bool| {
        let mut margin = 1f32;
        let distances: &[f32] = if tangent {
            &[6., 10., 14.]
        } else {
            &[8., 9., 10.]
        };
        for &d in distances {
            for sign in [-1., 1.] {
                let (dx, dy) = if tangent {
                    (-s * d * sign, c * d * sign)
                } else {
                    (c * d * sign, s * d * sign)
                };
                let dx = dx.round() as isize;
                let dy = dy.round() as isize;
                let mut center = Stats::default();
                let mut off = Stats::default();
                for y in (0..h).step_by(2) {
                    for x in (0..w).step_by(2) {
                        let xx = x as isize + dx;
                        let yy = y as isize + dy;
                        if xx < 0 || yy < 0 || xx >= w as isize || yy >= h as isize {
                            continue;
                        }
                        let i = y * w + x;
                        let j = yy as usize * w + xx as usize;
                        if a.mask[i] && valid[i] && valid[j] {
                            center.add(a.pixels[i], warped[i]);
                            off.add(a.pixels[i], warped[j]);
                        }
                    }
                }
                if center.n * 4 >= MIN_OVERLAP / 2 {
                    margin = margin.min(center.ncc() - off.ncc());
                } else {
                    margin = margin.min(0.);
                }
            }
        }
        margin
    };
    (peak, psr, fine, margin(true), margin(false), tangent.ncc())
}
fn phase_at_origin(spectrum: &[Complex]) -> (f32, f32) {
    let n = spectrum.len() as f32;
    let peak = spectrum.iter().map(|z| z.re).sum::<f32>() / n;
    let total_power = spectrum.iter().map(|z| z.norm_sqr()).sum::<f32>() / n;
    let mean = (spectrum[0].re - peak) / (n - 1.);
    let variance = ((total_power - peak * peak) / (n - 1.) - mean * mean).max(1e-12);
    (peak, (peak - mean) / variance.sqrt())
}

#[cfg(test)]
mod codec_geometry_tests {
    use super::*;
    use crate::{
        mosaic::{CanvasPose, tests::image},
        template::TemplatePatch,
    };

    #[test]
    fn codec_canonical_geometry_retains_float_evidence() {
        let m = Matcher::new();
        let original = image(0., 0., 0., false);
        let decoded = TemplatePatch::from_frame(&original, CanvasPose::default())
            .unwrap()
            .to_prepared_frame()
            .unwrap();
        let live = m.prepare(original);
        assert_eq!(live.alignment.pixels, decoded.alignment.pixels);
        assert_eq!(live.alignment.orientation, decoded.alignment.orientation);
        assert!(
            live.spectrum
                .iter()
                .zip(&decoded.spectrum)
                .all(|(a, b)| a.re == b.re && a.im == b.im)
        );
        assert_ne!(live.image.pixels, decoded.image.pixels);
        for (angle, dx, dy) in [(0., 0., 0.), (8., 6., 2.), (-12., -5., 4.)] {
            let p = m.prepare_probe(m.prepare(image(angle, dx, dy, false)));
            let a = m.compare(&live, &p);
            let b = m.compare(&decoded, &p);
            assert_eq!((a.dx, a.dy, a.angle_deg), (b.dx, b.dy, b.angle_deg));
            assert!((a.score - b.score).abs() < 0.005, "{a:?} {b:?}");
            assert!(a.score > 0.70 && b.score > 0.70);
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    fn synthetic(angle: f32, dx: f32, dy: f32, other: bool) -> RidgeImage {
        let (s, c) = angle.to_radians().sin_cos();
        let mut raw = Vec::new();
        for y in 0..52 {
            for x in 0..150 {
                let x = x as f32 - 74.5 - dx;
                let y = y as f32 - 25.5 - dy;
                let u = c * x + s * y;
                let v = -s * x + c * y;
                let phase = if other {
                    u / 5.2 + 0.010 * v * v + 0.04 * u * v
                } else {
                    u / 8. + 0.0016 * v * v + 0.0009 * u * v
                };
                raw.push(
                    4000.
                        + 500. * (std::f32::consts::TAU * phase).sin()
                        + 70. * (u * 0.3 + v * 0.5).cos(),
                );
            }
        }
        crate::preprocess::extract(&raw, &[], 150, 52, 0.).unwrap()
    }
    #[test]
    fn shifted_rotated_and_mismatch() {
        let m = Matcher::new();
        let a = m.prepare(synthetic(0., 0., 0., false));
        let b = m.prepare_probe(m.prepare(synthetic(12., 8., -3., false)));
        let hit = m.compare(&a, &b);
        let miss = m.compare(&a, &m.prepare_probe(m.prepare(synthetic(0., 0., 0., true))));
        assert!(hit.score > 0.7, "{hit:?}");
        assert!(hit.score > miss.score + 0.15, "hit={hit:?} miss={miss:?}");
        assert!((hit.angle_deg + 12.).abs() < 4., "{hit:?}");
    }
    #[test]
    fn multiple_poses_and_insufficient_overlap() {
        let m = Matcher::new();
        let a = m.prepare(synthetic(0., 0., 0., false));
        for (angle, dx, dy) in [(-20., -12., 2.), (0., 4., 6.), (24., 12., -4.)] {
            let p = m.prepare_probe(m.prepare(synthetic(angle, dx, dy, false)));
            let s = m.compare(&a, &p);
            assert!(s.score > 0.65 && s.overlap_px >= 1800, "{s:?}");
            assert!((s.angle_deg + angle).abs() < 4., "{s:?}");
            assert_eq!(s.score.to_bits(), m.compare(&a, &p).score.to_bits());
            let gallery = [a.clone(), a.clone()];
            let serial = m.compare_gallery(&gallery, &p, Some(1), 1);
            let parallel = m.compare_gallery(&gallery, &p, Some(1), 4);
            assert_eq!(serial[0].score.to_bits(), parallel[0].score.to_bits());
            assert_eq!(
                serial[0].ablations.map(f32::to_bits),
                parallel[0].ablations.map(f32::to_bits)
            );
            assert_eq!(parallel[1].score, 0.);
        }
        let mut small = synthetic(0., 0., 0., false);
        for y in 0..52 {
            for x in 0..150 {
                let i = y * 150 + x;
                if x >= 20 {
                    small.mask[i] = false;
                    small.pixels[i] = 0.;
                }
            }
        }
        assert_eq!(m.compare(&a, &m.prepare_probe(m.prepare(small))).score, 0.);
    }
    #[test]
    fn phase_origin_and_psr_equal_explicit_inverse() {
        let fft = Fft2D::new(32, 16);
        let mut spectrum: Vec<_> = (0..512)
            .map(|i| Complex::new(((i * 37 % 101) as f32).sin(), 0.))
            .collect();
        fft.transform(&mut spectrum, false);
        let (peak, psr) = phase_at_origin(&spectrum);
        fft.transform(&mut spectrum, true);
        let side = &spectrum[1..];
        let mean = side.iter().map(|v| v.re).sum::<f32>() / side.len() as f32;
        let sd =
            (side.iter().map(|v| (v.re - mean).powi(2)).sum::<f32>() / side.len() as f32).sqrt();
        assert!((peak - spectrum[0].re).abs() < 1e-5);
        assert!((psr - (peak - mean) / sd).abs() < 1e-4);
    }
    fn distinctive(angle: f32, dx: f32, dy: f32) -> RidgeImage {
        let (s, c) = angle.to_radians().sin_cos();
        let mut raw = vec![0.; 7800];
        for y in 0..52 {
            for x in 0..150 {
                let xx = x as f32 - 74.5 - dx;
                let yy = y as f32 - 25.5 - dy;
                let u = c * xx + s * yy;
                let v = -s * xx + c * yy;
                let bump = 0.6 * (-((u + 27.).powi(2) + (v - 6.).powi(2)) / 150.).exp()
                    - 0.4 * (-((u - 38.).powi(2) + (v + 8.).powi(2)) / 100.).exp();
                let phase = u / 9. + 0.0017 * v * v + 0.0008 * u * v + bump;
                raw[y * 150 + x] = 4000.
                    + 500. * (std::f32::consts::TAU * phase).sin()
                    + 110. * (u * 1.4 + v * 0.7).sin() * (u * 0.04 + v * 0.12).cos();
            }
        }
        crate::preprocess::extract(&raw, &[], 150, 52, 0.).unwrap()
    }
    #[test]
    fn wide_angle_genuine_and_negatives() {
        let m = Matcher::new();
        let a = m.prepare(distinctive(0., 0., 0.));
        for angle in [-50., 50.] {
            let b = m.prepare_probe(m.prepare(distinctive(angle, 0., 0.)));
            let hit = m.compare(&a, &b);
            assert!(hit.score > 0.70, "angle={angle} {hit:?}");
            assert!((hit.angle_deg + angle).abs() < 3., "{hit:?}");
        }
        let miss = m.compare(
            &a,
            &m.prepare_probe(m.prepare(synthetic(50., 0., 0., true))),
        );
        assert!(miss.score < 0.55, "{miss:?}");
        let mut mirror = distinctive(0., 0., 0.);
        for row in mirror.pixels.chunks_mut(150) {
            row.reverse();
        }
        for row in mirror.mask.chunks_mut(150) {
            row.reverse();
        }
        mirror.orientation = normalized_orientation(&mirror.pixels, &mirror.mask, 150, 52);
        let miss = m.compare(&a, &m.prepare_probe(m.prepare(mirror)));
        assert!(miss.score < 0.55, "{miss:?}");
    }

    #[test]
    fn two_dimensional_detail_rejects_stripes_and_mirror() {
        let m = Matcher::new();
        let a = m.prepare(distinctive(0., 0., 0.));
        let shifted = m.prepare_probe(m.prepare(distinctive(8., 6., 2.)));
        let genuine = m.compare(&a, &shifted);
        assert!(genuine.score > 0.70, "{genuine:?}");
        let mut mirrored = a.image.clone();
        for y in 0..52 {
            for x in 0..150 {
                let i = y * 150 + x;
                let j = y * 150 + 149 - x;
                mirrored.pixels[i] = a.image.pixels[j];
                mirrored.mask[i] = a.image.mask[j];
                mirrored.orientation[i] = [a.image.orientation[j][0], -a.image.orientation[j][1]];
            }
        }
        let negative = m.compare(&a, &m.prepare_probe(m.prepare(mirrored)));
        assert!(
            negative.score < 0.70 && genuine.score > negative.score + 0.15,
            "genuine={genuine:?} mirror={negative:?}"
        );
        let raw: Vec<_> = (0..7800)
            .map(|i| 4000. + 500. * (std::f32::consts::TAU * (i % 150) as f32 / 9.).sin())
            .collect();
        let stripes = m.prepare(crate::preprocess::extract(&raw, &[], 150, 52, 0.).unwrap());
        let stripe_match = verify(&stripes, &stripes, Pose::default(), &m.detail_fft);
        assert!(
            stripe_match.global_ncc > 0.99 && stripe_match.score < 0.70,
            "{stripe_match:?}"
        );
        assert!(stripe_match.tangent_margin < 0.02, "{stripe_match:?}");
        assert_eq!(m.compare_at_pose(&a, &a, f32::NAN, 0., 0.).score, 0.);
        assert_eq!(m.compare_at_pose(&a, &a, 0., 0., 181.).score, 0.);
    }
    #[test]
    fn overlap_confidence_is_smooth_and_monotone() {
        let scores: Vec<_> = [1800., 2500., 4000., 6000.]
            .into_iter()
            .map(|n| component_scores(0.95, 0.95, 0.95, 0.95, (n / (n + 512f32)).sqrt())[5])
            .collect();
        assert!(scores.windows(2).all(|s| s[1] > s[0] && s[1] - s[0] < 0.1));
    }

    #[test]
    // Empty and undersized contact patches take the same reject path in the
    // parallel API; output order and self-exclusion must stay deterministic.
    fn empty_rejected() {
        let m = Matcher::new();
        let e = crate::preprocess::extract(&vec![0.; 7800], &[], 150, 52, 0.).unwrap();
        let a = m.prepare(e);
        assert_eq!(m.compare(&a, &m.prepare_probe(a.clone())).score, 0.);
        let p = m.prepare_probe(a.clone());
        assert!(m.compare_gallery(&[], &p, None, 4).is_empty());
        assert_eq!(m.compare_gallery(&[a], &p, None, 0)[0].score, 0.);
    }
}
