//! Connected enrollment on a centered finger canvas. Geometry is diagnostic:
//! verification ALWAYS requires a single patch score strictly above 0.70.
use crate::dataset::PressRecord;
use crate::matcher::{MatchScore, Matcher, PreparedFrame};
use crate::preprocess::{RidgeImage, extract, fuse_steady};
use crate::template::{FingerTemplate, TemplateError, TemplatePatch, valid_image};

pub type ProcessedFrame = RidgeImage;
pub const VERIFY_THRESHOLD: f32 = 0.70;
pub const GRID_W: usize = 80;
pub const GRID_H: usize = 48;
pub const CELL_PX: f32 = 4.;

/// Centered pixel coordinates, x right, y down, angle clockwise in degrees.
/// Matcher pose maps probe -> reference: ref = R(angle)*probe + (dx,dy).
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct CanvasPose {
    pub x: f32,
    pub y: f32,
    pub angle_deg: f32,
}
impl CanvasPose {
    pub fn finite(self) -> bool {
        [self.x, self.y, self.angle_deg]
            .iter()
            .all(|v| v.is_finite())
    }
    pub fn compose(self, relative: Self) -> Self {
        let (s, c) = self.angle_deg.to_radians().sin_cos();
        Self {
            x: self.x + c * relative.x - s * relative.y,
            y: self.y + s * relative.x + c * relative.y,
            angle_deg: wrap_angle(self.angle_deg + relative.angle_deg),
        }
    }
}
fn wrap_angle(a: f32) -> f32 {
    (a + 180.).rem_euclid(360.) - 180.
}
fn relative(s: MatchScore) -> CanvasPose {
    CanvasPose {
        x: s.dx,
        y: s.dy,
        angle_deg: s.angle_deg,
    }
}

/// Target uncovered area on the finger map (x right, y down), NOT a physical
/// finger-slide command: sensor motion and map motion can be inverted.
#[repr(C)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum GuidanceDirection {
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
#[repr(C)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum EnrollOutcome {
    Accepted,
    Completed,
    RetryQuality,
    RetryNeedOverlap,
    RetryMoveFinger,
}
#[derive(Clone, Debug)]
pub struct EnrollmentConfig {
    pub target_patches: usize,
    pub max_patches: usize,
    pub min_contact_pixels: usize,
    pub min_contact_fraction: f32,
    pub min_coherence: f32,
    pub min_contrast: f32,
    pub connect_score_min: f32,
    pub min_novel_ratio: f32,
    /// Optional early reinforcement, still subject to quality and connectivity.
    pub reinforcement_patches: usize,
}
impl Default for EnrollmentConfig {
    fn default() -> Self {
        Self {
            target_patches: 12,
            max_patches: 20,
            min_contact_pixels: 2200,
            min_contact_fraction: 0.28,
            min_coherence: 0.55,
            min_contrast: 100.,
            connect_score_min: 0.70,
            min_novel_ratio: 0.06,
            reinforcement_patches: 3,
        }
    }
}
impl EnrollmentConfig {
    fn valid(&self) -> bool {
        self.target_patches > 0
            && self.target_patches <= self.max_patches
            && self.max_patches <= 32
            && self.min_contact_pixels >= 2200
            && self.min_contact_pixels <= 7800
            && (0.28..=1.).contains(&self.min_contact_fraction)
            && (0.55..=1.).contains(&self.min_coherence)
            && self.min_contrast.is_finite()
            && self.min_contrast >= 100.
            && (VERIFY_THRESHOLD..=1.).contains(&self.connect_score_min)
            && (0.05..=1.).contains(&self.min_novel_ratio)
            && self.reinforcement_patches <= 3
    }
}
#[derive(Clone, Debug)]
pub struct CoverageSnapshot {
    pub grid_w: usize,
    pub grid_h: usize,
    pub cells: Vec<u8>,
    pub sector_fill: [f32; 9],
    pub accepted_patches: usize,
    pub target_patches: usize,
    pub total_covered_cells: usize,
    pub progress: f32,
    pub last_pose: CanvasPose,
    pub next_guidance: GuidanceDirection,
}
#[derive(Clone, Debug)]
pub struct EnrollStepResult {
    pub outcome: EnrollOutcome,
    pub match_score: f32,
    pub novel_ratio: f32,
    pub contact_fraction: f32,
    pub quality_clarity: f32,
    pub pose: CanvasPose,
    pub coverage: CoverageSnapshot,
}

pub struct EnrollmentSession {
    config: EnrollmentConfig,
    patches: Vec<TemplatePatch>,
    prepared: Vec<PreparedFrame>,
    poses: Vec<CanvasPose>,
    cells: Vec<u8>,
    last_pose: CanvasPose,
    matcher: Matcher,
}
impl EnrollmentSession {
    pub fn new(config: EnrollmentConfig) -> Result<Self, TemplateError> {
        if !config.valid() {
            return Err(TemplateError);
        }
        Ok(Self {
            config,
            patches: Vec::new(),
            prepared: Vec::new(),
            poses: Vec::new(),
            cells: vec![0; GRID_W * GRID_H],
            last_pose: CanvasPose::default(),
            matcher: Matcher::new(),
        })
    }
    pub fn snapshot(&self) -> CoverageSnapshot {
        let mut counts = [0usize; 9];
        let mut covered = [0usize; 9];
        for (i, &value) in self.cells.iter().enumerate() {
            if guidance_region(i) {
                let z = sector(i);
                counts[z] += 1;
                if value > 0 {
                    covered[z] += 1;
                }
            }
        }
        let sector_fill = std::array::from_fn(|i| covered[i] as f32 / counts[i].max(1) as f32);
        let complete = self.patches.len() >= self.config.target_patches;
        CoverageSnapshot {
            grid_w: GRID_W,
            grid_h: GRID_H,
            cells: self.cells.clone(),
            sector_fill,
            accepted_patches: self.patches.len(),
            target_patches: self.config.target_patches,
            total_covered_cells: self.cells.iter().filter(|&&v| v > 0).count(),
            progress: self.cells.iter().filter(|&&v| v > 0).count() as f32
                / (GRID_W * GRID_H) as f32,
            last_pose: self.last_pose,
            next_guidance: if complete {
                GuidanceDirection::Complete
            } else if self.patches.len() < self.config.reinforcement_patches.max(1) {
                GuidanceDirection::Center
            } else {
                guidance(&self.cells, sector_fill)
            },
        }
    }
    pub fn template(&self) -> Result<FingerTemplate, TemplateError> {
        FingerTemplate::new(self.patches.clone())
    }
    pub fn feed_raw_sequence(&mut self, record: &PressRecord) -> Option<EnrollStepResult> {
        Some(self.feed_press(&process_record(record)?))
    }
    pub fn feed_press(&mut self, image: &ProcessedFrame) -> EnrollStepResult {
        let mut score = 0.;
        let mut novel = 0.;
        let pose;
        let outcome = if self.patches.len() >= self.config.target_patches {
            EnrollOutcome::Completed
        } else if !quality_ok(image, &self.config) {
            EnrollOutcome::RetryQuality
        } else {
            let frame = self.matcher.prepare(image.clone());
            let mut connected = true;
            if !self.prepared.is_empty() {
                let probe = self.matcher.prepare_probe(frame.clone());
                let scores = self
                    .matcher
                    .compare_gallery(&self.prepared, &probe, None, 1);
                let (idx, best) = best_score(&scores).expect("nonempty gallery");
                score = best.score;
                // Equality is rejected too: enrollment must not be weaker than verification.
                connected = score > self.config.connect_score_min;
                pose = self.poses[idx].compose(relative(best));
            } else {
                pose = CanvasPose::default();
            }
            if !connected {
                EnrollOutcome::RetryNeedOverlap
            } else {
                let projected = project(image, pose);
                let total = projected.iter().filter(|&&v| v).count();
                let fresh = projected
                    .iter()
                    .zip(&self.cells)
                    .filter(|(p, c)| **p && **c == 0)
                    .count();
                novel = fresh as f32 / total.max(1) as f32;
                let min_angle = self
                    .poses
                    .iter()
                    .map(|p| wrap_angle(pose.angle_deg - p.angle_deg).abs())
                    .fold(f32::INFINITY, f32::min);
                let near_identical = novel < 0.02
                    && self.poses.iter().any(|p| {
                        wrap_angle(pose.angle_deg - p.angle_deg).abs() < 3.
                            && (pose.x - p.x).hypot(pose.y - p.y) < 4.
                    });
                let reinforcing = self.patches.len() < self.config.reinforcement_patches;
                if total == 0
                    || (reinforcing && near_identical)
                    || (!reinforcing && novel < self.config.min_novel_ratio && min_angle < 10.)
                {
                    EnrollOutcome::RetryMoveFinger
                } else {
                    // Image and pose have already been validated; no mutation on any retry.
                    let patch = TemplatePatch::from_frame(image, pose).expect("validated patch");
                    self.patches.push(patch);
                    self.prepared.push(frame);
                    self.poses.push(pose);
                    for (c, p) in self.cells.iter_mut().zip(projected) {
                        if p {
                            *c = c.saturating_add(1);
                        }
                    }
                    self.last_pose = pose;
                    if self.patches.len() >= self.config.target_patches {
                        EnrollOutcome::Completed
                    } else {
                        EnrollOutcome::Accepted
                    }
                }
            }
        };
        let mut coverage = self.snapshot();
        // Immediate retry cue overrides the long-term outward coverage plan.
        if matches!(
            outcome,
            EnrollOutcome::RetryQuality | EnrollOutcome::RetryNeedOverlap
        ) {
            coverage.next_guidance = GuidanceDirection::Center;
        }
        EnrollStepResult {
            outcome,
            match_score: score,
            novel_ratio: novel,
            contact_fraction: image.quality.contact_fraction,
            quality_clarity: image.quality.clarity,
            // Failed matches are diagnostic only, never a displayed/accepted pose.
            pose: self.last_pose,
            coverage,
        }
    }
}
fn quality_ok(i: &RidgeImage, c: &EnrollmentConfig) -> bool {
    valid_image(i)
        && i.mask.iter().filter(|&&m| m).count() >= c.min_contact_pixels
        && i.quality.contact_fraction >= c.min_contact_fraction
        && i.quality.coherence >= c.min_coherence
        && i.quality.ridge_contrast >= c.min_contrast
}
pub fn process_record(record: &PressRecord) -> Option<ProcessedFrame> {
    if record.meta.width != 150 || record.meta.height != 52 {
        return None;
    }
    let fused = fuse_steady(record, 5)?;
    extract(&fused.pixels, &record.background, 150, 52, fused.stability)
}
fn project(image: &RidgeImage, pose: CanvasPose) -> Vec<bool> {
    let mut out = vec![false; GRID_W * GRID_H];
    let (s, c) = pose.angle_deg.to_radians().sin_cos();
    for (i, &m) in image.mask.iter().enumerate() {
        if !m {
            continue;
        }
        let x = (i % 150) as f32 - 74.5;
        let y = (i / 150) as f32 - 25.5;
        let gx = ((pose.x + c * x - s * y) / CELL_PX + GRID_W as f32 / 2.).floor();
        let gy = ((pose.y + s * x + c * y) / CELL_PX + GRID_H as f32 / 2.).floor();
        if gx >= 0. && gy >= 0. && gx < GRID_W as f32 && gy < GRID_H as f32 {
            out[gy as usize * GRID_W + gx as usize] = true;
        }
    }
    out
}
fn sector(i: usize) -> usize {
    let x = ((i % GRID_W) as f32 + 0.5) * CELL_PX - 160.;
    let y = ((i / GRID_W) as f32 + 0.5) * CELL_PX - 96.;
    if x.abs() < 40. && y.abs() < 20. {
        return 0;
    }
    // 1=N, 2=NE, ... 8=NW.
    (((x.atan2(-y).to_degrees() + 22.5).rem_euclid(360.) / 45.).floor() as usize) % 8 + 1
}
// Exclude unreachable far-away corners from guidance denominators/adjacency.
fn guidance_region(i: usize) -> bool {
    let x = ((i % GRID_W) as f32 + 0.5) * CELL_PX - 160.;
    let y = ((i / GRID_W) as f32 + 0.5) * CELL_PX - 96.;
    (x / 120.).powi(2) + (y / 72.).powi(2) <= 1.
}
fn guidance(cells: &[u8], fill: [f32; 9]) -> GuidanceDirection {
    let mut adjacent = [false; 9];
    // Only sectors touching covered territory are eligible, not distant empty islands.
    for (i, &v) in cells.iter().enumerate() {
        if v > 0 || !guidance_region(i) {
            continue;
        }
        let x = i % GRID_W;
        let y = i / GRID_W;
        for (dx, dy) in [(0isize, -1), (1, 0), (0, 1), (-1, 0)] {
            let nx = x as isize + dx;
            let ny = y as isize + dy;
            if nx >= 0
                && ny >= 0
                && nx < GRID_W as isize
                && ny < GRID_H as isize
                && cells[ny as usize * GRID_W + nx as usize] > 0
            {
                adjacent[sector(i)] = true;
            }
        }
    }
    // A modest N/S penalty breaks near-ties toward a wide connected base.
    let priority = |z| fill[z] + if z == 1 || z == 5 { 0.10 } else { 0. };
    let z = [3, 7, 2, 8, 4, 6, 1, 5]
        .into_iter()
        .filter(|&z| adjacent[z])
        .min_by(|&a, &b| priority(a).total_cmp(&priority(b)))
        .unwrap_or(0);
    [
        GuidanceDirection::Center,
        GuidanceDirection::Up,
        GuidanceDirection::UpRight,
        GuidanceDirection::Right,
        GuidanceDirection::DownRight,
        GuidanceDirection::Down,
        GuidanceDirection::DownLeft,
        GuidanceDirection::Left,
        GuidanceDirection::UpLeft,
    ][z]
}

#[derive(Clone, Copy, Debug, Default)]
pub struct VerifyResult {
    pub matched: bool,
    pub quality_ok: bool,
    pub score: f32,
    pub best_patch_index: Option<usize>,
    /// Includes the winning patch if it passes secondary 0.55; not an acceptance bonus.
    pub consistent_neighbors: usize,
    pub pose_residual_px: f32,
    pub overlap_pixels: usize,
    pub contact_fraction: f32,
    pub pose: CanvasPose,
}
fn best_score(scores: &[MatchScore]) -> Option<(usize, MatchScore)> {
    scores
        .iter()
        .copied()
        .enumerate()
        .max_by(|a, b| a.1.score.total_cmp(&b.1.score).then_with(|| b.0.cmp(&a.0)))
}
pub(crate) fn verify_gallery(
    gallery: &[PreparedFrame],
    poses: &[CanvasPose],
    image: &RidgeImage,
    workers: usize,
) -> VerifyResult {
    let mut result = VerifyResult {
        contact_fraction: image.quality.contact_fraction,
        ..VerifyResult::default()
    };
    if !valid_image(image) || gallery.is_empty() || poses.len() != gallery.len() {
        return result;
    }
    result.quality_ok = image.mask.iter().filter(|&&v| v).count() >= 1800;
    let matcher = Matcher::new();
    let probe = matcher.prepare_probe(matcher.prepare(image.clone()));
    let scores = matcher.compare_gallery(gallery, &probe, None, workers);
    let (idx, best) = best_score(&scores).expect("nonempty gallery");
    result.score = best.score;
    result.best_patch_index = Some(idx);
    result.overlap_pixels = best.overlap_px;
    result.pose = poses[idx].compose(relative(best));
    let mut residual = 0.;
    for (&s, &p) in scores.iter().zip(poses) {
        let implied = p.compose(relative(s));
        let d = (implied.x - result.pose.x).hypot(implied.y - result.pose.y);
        if s.score >= 0.55
            && d <= 12.
            && wrap_angle(implied.angle_deg - result.pose.angle_deg).abs() <= 8.
        {
            result.consistent_neighbors += 1;
            residual += d * d;
        }
    }
    result.pose_residual_px = (residual / result.consistent_neighbors.max(1) as f32).sqrt();
    result.matched = best.score > VERIFY_THRESHOLD;
    result
}

#[cfg(test)]
mod canvas_regressions {
    use super::*;
    #[test]
    fn translated_coverage_and_least_adjacent_sector() {
        let a = tests::image(0., 0., 0., false);
        let first = project(&a, CanvasPose::default());
        let shifted = project(
            &a,
            CanvasPose {
                x: 8.,
                y: 12.,
                angle_deg: 0.,
            },
        );
        assert_eq!(
            first.iter().filter(|&&v| v).count(),
            shifted.iter().filter(|&&v| v).count()
        );
        for (i, &v) in first.iter().enumerate() {
            if v {
                assert!(shifted[i + 3 * GRID_W + 2]);
            }
        }
        let cells: Vec<_> = first.iter().map(|&b| u8::from(b)).collect();
        let mut fill = [0.9; 9];
        fill[1] = 0.01;
        assert_eq!(guidance(&cells, fill), GuidanceDirection::Up);
        let p = CanvasPose {
            x: 11.,
            y: -8.,
            angle_deg: 37.,
        };
        let q = CanvasPose {
            x: -7.,
            y: 4.,
            angle_deg: -19.,
        };
        let r = CanvasPose {
            x: 2.,
            y: 9.,
            angle_deg: 26.,
        };
        let left = p.compose(q).compose(r);
        let right = p.compose(q.compose(r));
        assert!(
            (left.x - right.x).abs() < 1e-5
                && (left.y - right.y).abs() < 1e-5
                && left.angle_deg == right.angle_deg
        );
    }
    #[test]
    fn invalid_quality_config_and_completion_are_nonmutating() {
        let mut s = EnrollmentSession::new(EnrollmentConfig {
            target_patches: 1,
            ..Default::default()
        })
        .unwrap();
        let mut bad = tests::image(0., 0., 0., false);
        bad.pixels.pop();
        assert_eq!(s.feed_press(&bad).outcome, EnrollOutcome::RetryQuality);
        assert_eq!(s.snapshot().accepted_patches, 0);
        assert!(s.template().is_err());
        let a = tests::image(0., 0., 0., false);
        assert_eq!(s.feed_press(&a).outcome, EnrollOutcome::Completed);
        let before = s.snapshot();
        assert_eq!(s.feed_press(&a).outcome, EnrollOutcome::Completed);
        assert_eq!(s.snapshot().cells, before.cells);
        assert_eq!(s.snapshot().accepted_patches, 1);
        for config in [
            EnrollmentConfig {
                min_coherence: f32::NAN,
                ..Default::default()
            },
            EnrollmentConfig {
                target_patches: 33,
                max_patches: 33,
                ..Default::default()
            },
            EnrollmentConfig {
                min_novel_ratio: 0.,
                ..Default::default()
            },
        ] {
            assert!(EnrollmentSession::new(config).is_err());
        }
    }
}

#[cfg(test)]
pub(crate) mod tests {
    use super::*;
    pub fn image(angle: f32, dx: f32, dy: f32, other: bool) -> RidgeImage {
        let (s, c) = angle.to_radians().sin_cos();
        let raw: Vec<_> = (0..7800)
            .map(|i| {
                let xx = (i % 150) as f32 - 74.5 - dx;
                let yy = (i / 150) as f32 - 25.5 - dy;
                let u = c * xx + s * yy;
                let v = -s * xx + c * yy;
                let bump = 0.6 * (-((u + 27.).powi(2) + (v - 6.).powi(2)) / 150.).exp()
                    - 0.4 * (-((u - 38.).powi(2) + (v + 8.).powi(2)) / 100.).exp();
                let phase = if other {
                    v / 7. + 0.003 * u * u
                } else {
                    u / 9. + 0.0017 * v * v + 0.0008 * u * v + bump
                };
                4000.
                    + 500. * (std::f32::consts::TAU * phase).sin()
                    + 110. * (u * 1.4 + v * 0.7).sin() * (u * 0.04 + v * 0.12).cos()
            })
            .collect();
        extract(&raw, &[], 150, 52, 0.).unwrap()
    }
    #[test]
    fn pose_math_and_matcher_sign() {
        let p = CanvasPose {
            x: 10.,
            y: 20.,
            angle_deg: 90.,
        }
        .compose(CanvasPose {
            x: 6.,
            y: 2.,
            angle_deg: 8.,
        });
        assert!((p.x - 8.).abs() < 1e-5 && (p.y - 26.).abs() < 1e-5 && p.angle_deg == 98.);
        let m = Matcher::new();
        let a = m.prepare(image(0., 0., 0., false));
        let b = m.prepare_probe(m.prepare(image(8., 6., 2., false)));
        let score = m.compare(&a, &b);
        // Synthetic probe is R(+8)*reference + (6,2); inverse maps probe to anchor.
        let expected = CanvasPose {
            x: 0.,
            y: 0.,
            angle_deg: -8.,
        }
        .compose(CanvasPose {
            x: -6.,
            y: -2.,
            angle_deg: 0.,
        });
        assert!(
            score.score > 0.70
                && (score.dx - expected.x).abs() < 2.
                && (score.dy - expected.y).abs() < 2.
                && (score.angle_deg + 8.).abs() < 2.,
            "{score:?} {expected:?}"
        );
    }
    #[test]
    fn reinforcement_and_angular_expansion_preserve_gates_and_pose() {
        let defaults = EnrollmentConfig::default();
        assert_eq!(defaults.target_patches, 12);
        assert_eq!(defaults.reinforcement_patches, 3);
        assert_eq!(defaults.min_novel_ratio, 0.06);
        // A deliberately high expansion novelty requirement isolates the angular
        // path. Reinforcement still permits small connected spatial changes.
        let mut s = EnrollmentSession::new(EnrollmentConfig {
            min_novel_ratio: 1.,
            ..defaults
        })
        .unwrap();
        for dx in [0., 5., -5.] {
            let step = s.feed_press(&image(0., dx, 0., false));
            assert_eq!(step.outcome, EnrollOutcome::Accepted, "{step:?}");
            if step.coverage.accepted_patches < 3 {
                assert_eq!(step.coverage.next_guidance, GuidanceDirection::Center);
            }
        }
        let rotated = image(14., 0., 0., false);
        let step = s.feed_press(&rotated);
        assert_eq!(step.outcome, EnrollOutcome::Accepted, "{step:?}");
        assert!(step.match_score > 0.70 && step.novel_ratio < 1.);
        let before = s.snapshot();
        assert_eq!(
            s.feed_press(&rotated).outcome,
            EnrollOutcome::RetryMoveFinger
        );
        for candidate in [image(0., 0., 0., true), {
            let mut weak = rotated.clone();
            weak.quality.coherence = 0.54;
            weak
        }] {
            let step = s.feed_press(&candidate);
            assert!(matches!(
                step.outcome,
                EnrollOutcome::RetryNeedOverlap | EnrollOutcome::RetryQuality
            ));
            assert_eq!(step.pose, before.last_pose);
            assert_eq!(step.coverage.last_pose, before.last_pose);
            assert_eq!(step.coverage.cells, before.cells);
            assert_eq!(step.coverage.accepted_patches, before.accepted_patches);
        }
    }

    #[test]
    fn enrollment_and_consistency() {
        let mut s = EnrollmentSession::new(EnrollmentConfig {
            target_patches: 2,
            ..Default::default()
        })
        .unwrap();
        let anchor = image(0., 0., 0., false);
        assert_eq!(s.feed_press(&anchor).outcome, EnrollOutcome::Accepted);
        let before = s.snapshot();
        assert!(
            before.total_covered_cells > 300 && before.next_guidance == GuidanceDirection::Center
        );
        assert_eq!(
            s.feed_press(&anchor).outcome,
            EnrollOutcome::RetryMoveFinger
        );
        let disconnected = s.feed_press(&image(0., 0., 0., true));
        assert_eq!(disconnected.outcome, EnrollOutcome::RetryNeedOverlap);
        assert_eq!(disconnected.pose, before.last_pose);
        assert_eq!(disconnected.coverage.last_pose, before.last_pose);
        let mut weak = anchor.clone();
        weak.quality.coherence = 0.1;
        assert_eq!(s.feed_press(&weak).outcome, EnrollOutcome::RetryQuality);
        assert_eq!(s.snapshot().cells, before.cells);
        let neighbor = image(3., 2., 9., false);
        let step = s.feed_press(&neighbor);
        assert_eq!(step.outcome, EnrollOutcome::Completed, "{step:?}");
        assert!(step.coverage.total_covered_cells > before.total_covered_cells);
        assert_eq!(step.coverage.next_guidance, GuidanceDirection::Complete);
        let t = s.template().unwrap();
        let t = FingerTemplate::from_bytes(&t.to_bytes()).unwrap();
        let r = t.verify(&anchor, 2);
        assert!(r.matched && r.consistent_neighbors >= 1, "{r:?}");
        assert!(!t.verify(&image(0., 0., 0., true), 1).matched);
        // Identical matching patches with contradictory stored poses must not count.
        let m = Matcher::new();
        let a = m.prepare(anchor.clone());
        let r = verify_gallery(
            &[a.clone(), a],
            &[
                CanvasPose::default(),
                CanvasPose {
                    x: 80.,
                    ..Default::default()
                },
            ],
            &anchor,
            1,
        );
        assert_eq!(r.consistent_neighbors, 1);
        assert!(
            EnrollmentSession::new(EnrollmentConfig {
                connect_score_min: 0.69,
                ..Default::default()
            })
            .is_err()
        );
    }
    #[test]
    fn coverage_sectors_and_guidance() {
        let mut cells = vec![0; GRID_W * GRID_H];
        cells[GRID_W * 24 + 40] = 1;
        assert_eq!(guidance(&cells, [0.; 9]), GuidanceDirection::Center);
        let mask = project(&image(0., 0., 0., false), CanvasPose::default());
        for (c, m) in cells.iter_mut().zip(mask) {
            *c = u8::from(m);
        }
        let g = guidance(&cells, [0.; 9]);
        assert!(!matches!(
            g,
            GuidanceDirection::Center | GuidanceDirection::Up | GuidanceDirection::Down
        ));
        assert_eq!(sector(40), 1);
        assert_eq!(sector(24 * GRID_W + 79), 3);
        assert_eq!(sector(47 * GRID_W + 40), 5);
        assert_eq!(sector(24 * GRID_W), 7);
    }
}
