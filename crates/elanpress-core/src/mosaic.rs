//! Guided quality-gated enrollment. Disconnected canvas poses are nominal UI hints:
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

/// Shared with C/GUI via the generated header. Center also needs two core presses.
pub const CENTER_LIT_FILL: f32 = 0.70;
pub const OUTER_LIT_FILL: f32 = 0.35;
pub const COVERAGE_MIN_PATCHES: usize = 10;
pub const COVERAGE_MAX_PATCHES: usize = 24;

pub fn lit_zones(fill: &[f32; 9], accepted: usize) -> usize {
    usize::from(accepted >= 2 && fill[0] >= CENTER_LIT_FILL)
        + fill[1..].iter().filter(|&&f| f >= OUTER_LIT_FILL).count()
}

/// PercentComplete, not raw canvas occupancy; never 100 before completion.
pub fn coverage_percent(fill: &[f32; 9], accepted: usize, completed: bool) -> u32 {
    if completed {
        return 100;
    }
    let sum: f64 = fill
        .iter()
        .enumerate()
        .map(|(i, &f)| {
            let threshold = if i == 0 {
                CENTER_LIT_FILL
            } else {
                OUTER_LIT_FILL
            };
            (f as f64 / threshold as f64).clamp(0., 1.)
        })
        .sum();
    (85. * sum / 9. + 15. * (accepted as f64 / COVERAGE_MIN_PATCHES as f64).min(1.))
        .floor()
        .clamp(0., 99.) as u32
}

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
    pub coverage_driven: bool,
    pub min_patches: usize,
    pub target_patches: usize,
    pub max_patches: usize,
    pub min_contact_pixels: usize,
    pub min_contact_fraction: f32,
    pub min_coherence: f32,
    pub min_contrast: f32,
    /// Retained for source compatibility; stitching uses VERIFY_THRESHOLD.
    pub connect_score_min: f32,
    /// Retained for source compatibility; only the gentle exact-repeat gate applies.
    pub min_novel_ratio: f32,
    /// Legacy configuration field; guidance always reinforces the first three taps.
    pub reinforcement_patches: usize,
}
impl Default for EnrollmentConfig {
    fn default() -> Self {
        Self {
            coverage_driven: false,
            min_patches: COVERAGE_MIN_PATCHES,
            target_patches: 12,
            max_patches: 20,
            min_contact_pixels: 1800,
            min_contact_fraction: 0.23,
            min_coherence: 0.50,
            min_contrast: 80.,
            connect_score_min: 0.70,
            min_novel_ratio: 0.06,
            reinforcement_patches: 3,
        }
    }
}
impl EnrollmentConfig {
    /// Nine-zone completion, minimum ten accepted patches, safety ceiling 24.
    pub fn coverage_driven() -> Self {
        Self {
            coverage_driven: true,
            target_patches: 0,
            min_patches: COVERAGE_MIN_PATCHES,
            max_patches: COVERAGE_MAX_PATCHES,
            ..Default::default()
        }
    }

    fn valid(&self) -> bool {
        (if self.coverage_driven {
            self.target_patches == 0
                && self.min_patches == COVERAGE_MIN_PATCHES
                && self.max_patches == COVERAGE_MAX_PATCHES
        } else {
            self.target_patches > 0
                && self.target_patches <= self.max_patches
                && self.max_patches <= 32
        }) && self.min_contact_pixels >= 1800
            && self.min_contact_pixels <= 7800
            && (0.23..=1.).contains(&self.min_contact_fraction)
            && (0.50..=1.).contains(&self.min_coherence)
            && self.min_contrast.is_finite()
            && self.min_contrast >= 80.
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
        let accepted = self.patches.len();
        let lit = lit_zones(&sector_fill, accepted);
        let complete = if self.config.coverage_driven {
            accepted >= self.config.max_patches || (accepted >= self.config.min_patches && lit == 9)
        } else {
            accepted >= self.config.target_patches
        };
        CoverageSnapshot {
            grid_w: GRID_W,
            grid_h: GRID_H,
            cells: self.cells.clone(),
            sector_fill,
            accepted_patches: self.patches.len(),
            target_patches: if self.config.coverage_driven {
                0
            } else {
                self.config.target_patches
            },
            total_covered_cells: self.cells.iter().filter(|&&v| v > 0).count(),
            progress: self.cells.iter().filter(|&&v| v > 0).count() as f32
                / (GRID_W * GRID_H) as f32,
            last_pose: self.last_pose,
            next_guidance: if complete {
                GuidanceDirection::Complete
            } else if self.config.coverage_driven {
                if accepted < 2 || sector_fill[0] < CENTER_LIT_FILL {
                    GuidanceDirection::Center
                } else {
                    coverage_guidance(sector_fill)
                }
            } else if self.patches.len() < 3 {
                GuidanceDirection::Center
            } else {
                guidance(sector_fill)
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
        let outcome = if self.snapshot().next_guidance == GuidanceDirection::Complete {
            EnrollOutcome::Completed
        } else if !quality_ok(image, &self.config) {
            EnrollOutcome::RetryQuality
        } else {
            let frame = self.matcher.prepare(image.clone());
            let mut connected = false;
            if !self.prepared.is_empty() {
                let probe = self.matcher.prepare_probe(frame.clone());
                let scores = self
                    .matcher
                    .compare_gallery(&self.prepared, &probe, None, 1);
                let (idx, best) = best_score(&scores).expect("nonempty gallery");
                score = best.score;
                connected = score > VERIFY_THRESHOLD;
                pose = if connected {
                    self.poses[idx].compose(relative(best))
                } else {
                    // Visual placement only, not evidence of biometric connectivity.
                    zone_pose(self.snapshot().next_guidance)
                };
            } else {
                pose = CanvasPose::default();
            }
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
            let min_distance = self
                .poses
                .iter()
                .map(|p| (pose.x - p.x).hypot(pose.y - p.y))
                .fold(f32::INFINITY, f32::min);
            if self.patches.len() >= 2
                && connected
                && score > 0.86
                && novel < 0.04
                && min_angle < 8.
                && min_distance < 8.
            {
                EnrollOutcome::RetryMoveFinger
            } else {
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
                if self.snapshot().next_guidance == GuidanceDirection::Complete {
                    EnrollOutcome::Completed
                } else {
                    EnrollOutcome::Accepted
                }
            }
        };
        let mut coverage = self.snapshot();
        // Immediate retry cue overrides the long-term outward coverage plan.
        if !self.config.coverage_driven
            && matches!(
                outcome,
                EnrollOutcome::RetryQuality | EnrollOutcome::RetryNeedOverlap
            )
        {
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
fn guidance(fill: [f32; 9]) -> GuidanceDirection {
    let z = (1..9)
        .min_by(|&a, &b| fill[a].total_cmp(&fill[b]))
        .expect("eight outer zones");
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

/// Stable side-first tie order, ignoring lit zones until all edges are lit.
fn coverage_guidance(fill: [f32; 9]) -> GuidanceDirection {
    let order = [3, 7, 2, 8, 4, 6, 1, 5];
    let unlit = order.iter().any(|&i| fill[i] < OUTER_LIT_FILL);
    let z = order
        .into_iter()
        .filter(|&i| !unlit || fill[i] < OUTER_LIT_FILL)
        .min_by(|&a, &b| fill[a].total_cmp(&fill[b]))
        .expect("eight outer zones");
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

fn zone_pose(zone: GuidanceDirection) -> CanvasPose {
    let (x, y) = match zone {
        GuidanceDirection::Up => (0., -42.),
        GuidanceDirection::UpRight => (55., -34.),
        GuidanceDirection::Right => (75., 0.),
        GuidanceDirection::DownRight => (55., 34.),
        GuidanceDirection::Down => (0., 42.),
        GuidanceDirection::DownLeft => (-55., 34.),
        GuidanceDirection::Left => (-75., 0.),
        GuidanceDirection::UpLeft => (-55., -34.),
        GuidanceDirection::Center | GuidanceDirection::Complete => (0., 0.),
    };
    CanvasPose {
        x,
        y,
        angle_deg: 0.,
    }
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
        let mut fill = [0.9; 9];
        fill[1] = 0.01;
        assert_eq!(guidance(fill), GuidanceDirection::Up);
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
    fn enrollment_quality_floors_match_sensor_support() {
        let c = EnrollmentConfig::default();
        assert_eq!(c.min_contact_pixels, 1800);
        assert_eq!(c.min_contact_fraction, 0.23);
        assert_eq!(c.min_coherence, 0.50);
        assert_eq!(c.min_contrast, 80.);
        for bad in [
            EnrollmentConfig {
                min_contact_pixels: 1799,
                ..c.clone()
            },
            EnrollmentConfig {
                min_contact_fraction: 0.229,
                ..c.clone()
            },
            EnrollmentConfig {
                min_coherence: 0.499,
                ..c.clone()
            },
            EnrollmentConfig {
                min_contrast: 79.9,
                ..c.clone()
            },
        ] {
            assert!(EnrollmentSession::new(bad).is_err());
        }
        let mut edge = tests::image(0., 0., 0., false);
        edge.mask = (0..7800).map(|i| i < 1800).collect();
        edge.quality.contact_fraction = 0.23;
        edge.quality.coherence = 0.50;
        edge.quality.ridge_contrast = 80.;
        assert!(quality_ok(&edge, &c));
        edge.mask[1799] = false;
        assert!(!quality_ok(&edge, &c));
        edge.mask[1799] = true;
        edge.quality.contact_fraction = 0.229;
        assert!(!quality_ok(&edge, &c));
        edge.quality.contact_fraction = 0.23;
        edge.quality.coherence = 0.499;
        assert!(!quality_ok(&edge, &c));
        edge.quality.coherence = 0.50;
        edge.quality.ridge_contrast = 79.9;
        assert!(!quality_ok(&edge, &c));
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

    #[test]
    fn every_outer_zone_lights_with_one_normal_contact() {
        // Centered ellipse of 1,812 sensor pixels: barely above the quality floor.
        // Projection rounds onto 4px cells; sector denominators exclude far corners.
        let mut contact = image(0., 0., 0., false);
        contact.mask = (0..7800)
            .map(|i| {
                let x = (i % 150) as f32 - 74.5;
                let y = (i / 150) as f32 - 25.5;
                (x / 36.).powi(2) + (y / 16.).powi(2) <= 1.
            })
            .collect();
        assert_eq!(contact.mask.iter().filter(|&&m| m).count(), 1812);
        for zone in [
            GuidanceDirection::Up,
            GuidanceDirection::UpRight,
            GuidanceDirection::Right,
            GuidanceDirection::DownRight,
            GuidanceDirection::Down,
            GuidanceDirection::DownLeft,
            GuidanceDirection::Left,
            GuidanceDirection::UpLeft,
        ] {
            let mut s = EnrollmentSession::new(EnrollmentConfig::coverage_driven()).unwrap();
            s.cells = project(&contact, zone_pose(zone))
                .into_iter()
                .map(u8::from)
                .collect();
            let fill = s.snapshot().sector_fill[zone as usize];
            assert!(fill >= OUTER_LIT_FILL, "{zone:?}: {fill}");
        }
    }

    #[test]
    fn coverage_completion_minimum_dark_zones_and_safety_cap() {
        let anchor = image(0., 0., 0., false);
        let patch = TemplatePatch::from_frame(&anchor, CanvasPose::default()).unwrap();
        let mut s = EnrollmentSession::new(EnrollmentConfig::coverage_driven()).unwrap();
        assert_eq!(s.snapshot().next_guidance, GuidanceDirection::Center);
        s.cells.fill(1);
        s.patches = vec![patch.clone(); 1];
        assert_eq!(s.snapshot().next_guidance, GuidanceDirection::Center);
        s.patches = vec![patch.clone(); 9];
        assert_ne!(s.snapshot().next_guidance, GuidanceDirection::Complete);
        assert_eq!(coverage_percent(&s.snapshot().sector_fill, 9, false), 98);
        // Fresh prepared gallery means the next valid press is accepted at origin.
        assert_eq!(s.feed_press(&anchor).outcome, EnrollOutcome::Completed);
        assert_eq!(lit_zones(&s.snapshot().sector_fill, 10), 9);
        assert_eq!(s.snapshot().accepted_patches, 10);
        let before = s.snapshot();
        assert_eq!(s.feed_press(&anchor).outcome, EnrollOutcome::Completed);
        assert_eq!(s.snapshot().cells, before.cells);
        assert_eq!(s.snapshot().accepted_patches, 10);

        let mut s = EnrollmentSession::new(EnrollmentConfig::coverage_driven()).unwrap();
        s.cells = project(&anchor, CanvasPose::default())
            .into_iter()
            .map(u8::from)
            .collect();
        for count in 10..24 {
            s.patches = vec![patch.clone(); count];
            let snap = s.snapshot();
            assert!(lit_zones(&snap.sector_fill, count) < 9);
            assert_ne!(snap.next_guidance, GuidanceDirection::Complete);
            assert!(coverage_percent(&snap.sector_fill, count, false) < 100);
        }
        assert_eq!(s.feed_press(&anchor).outcome, EnrollOutcome::Completed);
        assert_eq!(s.snapshot().accepted_patches, 24);
        assert_eq!(s.snapshot().target_patches, 0);
        let blob = s.template().unwrap().to_bytes();
        assert_eq!(
            FingerTemplate::from_bytes(&blob).unwrap().patches().len(),
            24
        );
        assert_eq!(s.feed_press(&anchor).outcome, EnrollOutcome::Completed);
        assert_eq!(s.snapshot().accepted_patches, 24);
    }

    #[test]
    fn coverage_guidance_and_percentage_boundaries() {
        assert_eq!(coverage_guidance([0.; 9]), GuidanceDirection::Right);
        let mut fill = [OUTER_LIT_FILL; 9];
        fill[0] = CENTER_LIT_FILL;
        assert_eq!(lit_zones(&fill, 1), 8);
        assert_eq!(lit_zones(&fill, 2), 9);
        assert_eq!(coverage_percent(&[0.; 9], 0, false), 0);
        assert_eq!(coverage_percent(&fill, 10, false), 99);
        assert_eq!(coverage_percent(&fill, 10, true), 100);
        fill[7] = 0.1;
        fill[1] = 0.1;
        assert_eq!(coverage_guidance(fill), GuidanceDirection::Left);
        fill[7] = 0.5;
        assert_eq!(coverage_guidance(fill), GuidanceDirection::Up);
        fill[1] = OUTER_LIT_FILL;
        fill[3] = 0.36;
        assert_eq!(coverage_guidance(fill), GuidanceDirection::UpRight);
    }

    #[test]
    fn coverage_public_feeds_repeat_full_completion_and_hard_edge_cap() {
        let reference = image(0., 0., 0., false);
        let mut repeat = EnrollmentSession::new(EnrollmentConfig::coverage_driven()).unwrap();
        repeat.feed_press(&reference);
        repeat.feed_press(&reference);
        let before = repeat.snapshot();
        for _ in 0..3 {
            let step = repeat.feed_press(&reference);
            assert_eq!(step.outcome, EnrollOutcome::RetryMoveFinger);
            assert_eq!(step.coverage.cells, before.cells);
            assert_eq!(step.coverage.accepted_patches, 2);
        }
        for narrow in [false, true] {
            let mut session = EnrollmentSession::new(EnrollmentConfig::coverage_driven()).unwrap();
            let mut rng = 0x1357_9bdfu32;
            let mut previous = 0;
            for press in 1..=24 {
                let mut contact = reference.clone();
                contact.mask = (0..7800)
                    .map(|i| {
                        let x = (i % 150) as f32 - 74.5;
                        let y = (i / 150) as f32 - 25.5;
                        let (rx, ry) = if narrow { (36., 16.) } else { (65., 24.) };
                        (x / rx).powi(2) + (y / ry).powi(2) <= 1.
                    })
                    .collect();
                contact.quality.contact_fraction =
                    contact.mask.iter().filter(|&&m| m).count() as f32 / 7800.;
                for p in &mut contact.pixels {
                    rng ^= rng << 13;
                    rng ^= rng >> 17;
                    rng ^= rng << 5;
                    *p = (rng as f64 / u32::MAX as f64 * 4. - 2.) as f32;
                }
                let step = session.feed_press(&contact);
                assert_eq!(step.coverage.accepted_patches, press);
                let complete = step.outcome == EnrollOutcome::Completed;
                let lit = lit_zones(&step.coverage.sector_fill, press);
                let pct = coverage_percent(&step.coverage.sector_fill, press, complete);
                assert!(pct >= previous);
                previous = pct;
                if narrow {
                    assert!(lit < 9);
                    assert_eq!(complete, press == 24);
                } else {
                    assert_eq!(complete, press >= 10 && lit == 9);
                }
                if complete {
                    assert_eq!(pct, 100);
                    assert_eq!(press, if narrow { 24 } else { 10 });
                    let blob = session.template().unwrap().to_bytes();
                    assert_eq!(
                        FingerTemplate::from_bytes(&blob).unwrap().patches().len(),
                        press
                    );
                    let frozen = session.feed_press(&contact);
                    assert_eq!(frozen.coverage.accepted_patches, press);
                    break;
                }
                assert!(pct < 100);
            }
            assert_eq!(
                session.snapshot().next_guidance,
                GuidanceDirection::Complete
            );
        }
    }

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
    fn guided_acceptance_quality_and_duplicate_gates() {
        let mut s = EnrollmentSession::new(EnrollmentConfig::default()).unwrap();
        let anchor = image(0., 0., 0., false);
        for _ in 0..2 {
            assert_eq!(s.feed_press(&anchor).outcome, EnrollOutcome::Accepted);
            assert_eq!(s.snapshot().next_guidance, GuidanceDirection::Center);
        }
        let before = s.snapshot();
        assert_eq!(
            s.feed_press(&anchor).outcome,
            EnrollOutcome::RetryMoveFinger
        );
        assert_eq!(s.snapshot().cells, before.cells);
        let rotated = s.feed_press(&image(14., 0., 0., false));
        assert_eq!(rotated.outcome, EnrollOutcome::Accepted);
        assert!(rotated.match_score > VERIFY_THRESHOLD);
        assert_ne!(rotated.coverage.next_guidance, GuidanceDirection::Center);
        let before = s.snapshot();
        let zone = before.next_guidance as usize;
        let step = s.feed_press(&image(0., 0., 0., true));
        assert_eq!(step.outcome, EnrollOutcome::Accepted);
        assert!(step.match_score <= VERIFY_THRESHOLD);
        assert_eq!(step.pose, zone_pose(before.next_guidance));
        assert!(step.coverage.sector_fill[zone] > before.sector_fill[zone]);
        // The disconnected patch is now a real gallery parent, so its next
        // overlapping press composes onto that region rather than another zone.
        let neighbor = s.feed_press(&image(0., 12., 0., true));
        assert_eq!(neighbor.outcome, EnrollOutcome::Accepted, "{neighbor:?}");
        assert!(neighbor.match_score > VERIFY_THRESHOLD);
        assert!((neighbor.pose.x - step.pose.x + 12.).abs() < 2.);
        assert!((neighbor.pose.y - step.pose.y).abs() < 2.);
        let before = s.snapshot();
        let mut weak = anchor.clone();
        weak.quality.coherence = 0.49;
        assert_eq!(s.feed_press(&weak).outcome, EnrollOutcome::RetryQuality);
        assert_eq!(s.snapshot().cells, before.cells);
        assert_eq!(s.snapshot().last_pose, before.last_pose);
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
        assert_eq!(guidance([0.; 9]), GuidanceDirection::Up);
        for z in 1..9 {
            let mut fill = [1.; 9];
            fill[z] = 0.;
            assert_eq!(guidance(fill) as usize, z);
            let mask = project(&image(0., 0., 0., false), zone_pose(guidance(fill)));
            assert!(mask.iter().enumerate().any(|(i, &m)| m && sector(i) == z));
        }
        assert_eq!(sector(40), 1);
        assert_eq!(sector(24 * GRID_W + 79), 3);
        assert_eq!(sector(47 * GRID_W + 40), 5);
        assert_eq!(sector(24 * GRID_W), 7);
    }
}
