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

/// Shared with C/GUI via the generated header. A lit zone is fully scanned.
pub const CENTER_LIT_FILL: f32 = 0.99;
pub const OUTER_LIT_FILL: f32 = 0.99;
pub const COVERAGE_MIN_PATCHES: usize = 17;
pub const COVERAGE_MAX_PATCHES: usize = 24;

/// ABI slots for the five Windows Hello regions (diagonals are derived only).
const REGIONS: [usize; 5] = [0, 1, 3, 5, 7];

pub fn lit_zones(fill: &[f32; 9], _accepted: usize) -> usize {
    REGIONS.iter().filter(|&&i| fill[i] >= 0.99).count()
}

/// Five core units and three units per real edge; diagonal slots carry no weight.
pub fn coverage_percent(fill: &[f32; 9], _accepted: usize, completed: bool) -> u32 {
    if completed {
        return 100;
    }
    let units: f64 = REGIONS
        .iter()
        .map(|&i| {
            let f = if fill[i].is_finite() {
                fill[i].clamp(0., 1.)
            } else {
                0.
            };
            f as f64 * if i == 0 { 5. } else { 3. }
        })
        .sum();
    (100. * units / 17.).round().clamp(0., 99.) as u32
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
    /// Legacy configuration field; fixed-target guidance reinforces the first four taps.
    pub reinforcement_patches: usize,
}
impl Default for EnrollmentConfig {
    fn default() -> Self {
        Self {
            coverage_driven: false,
            min_patches: COVERAGE_MIN_PATCHES,
            target_patches: 12,
            max_patches: 24,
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
    /// Five center presses, then three progressive scans per edge; safety ceiling 24.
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
    // Full projected support for novelty; disconnected UI stamps are compact.
    support: Vec<bool>,
    zone_units: [u8; 9],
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
            support: vec![false; GRID_W * GRID_H],
            zone_units: [0; 9],
            last_pose: CanvasPose::default(),
            matcher: Matcher::new(),
        })
    }
    pub fn snapshot(&self) -> CoverageSnapshot {
        let (center_goal, edge_goal) = if self.config.coverage_driven {
            (5., 3.)
        } else {
            (4., 2.)
        };
        let mut sector_fill = std::array::from_fn(|i| {
            self.zone_units[i] as f32 / if i == 0 { center_goal } else { edge_goal }
        });
        for (diagonal, a, b) in [(2, 1, 3), (4, 3, 5), (6, 5, 7), (8, 7, 1)] {
            sector_fill[diagonal] = sector_fill[a].min(sector_fill[b]);
        }
        let accepted = self.patches.len();
        let lit = lit_zones(&sector_fill, accepted);
        let complete = if self.config.coverage_driven {
            accepted >= self.config.max_patches || (accepted >= self.config.min_patches && lit == 5)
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
                coverage_guidance(sector_fill)
            } else if self.patches.len() < 4 {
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
            let target = self.snapshot().next_guidance;
            let target_zone = target as usize;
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
                    zone_pose_ring(target, self.zone_units[target_zone] > 0)
                };
            } else {
                pose = CanvasPose::default();
            }
            let mut projected = project(image, pose);
            let total = projected.iter().filter(|&&v| v).count();
            let fresh = projected
                .iter()
                .zip(&self.support)
                .filter(|(p, c)| **p && !**c)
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
            let duplicate = if self.config.coverage_driven && self.zone_units[0] == 5 {
                connected && score > 0.82 && min_distance < 18. && min_angle < 12.
            } else if self.config.coverage_driven {
                self.patches.len() >= 2
                    && connected
                    && score > 0.90
                    && novel < 0.03
                    && min_angle < 6.
                    && min_distance < 6.
            } else {
                self.patches.len() >= 2
                    && connected
                    && score > 0.86
                    && novel < 0.04
                    && min_angle < 8.
                    && min_distance < 8.
            };
            if duplicate {
                EnrollOutcome::RetryMoveFinger
            } else {
                // Exactly one real region per accepted press. Novelty is a retry
                // guard, never a second, invisible progress gate.
                let (center_goal, edge_goal) = if self.config.coverage_driven {
                    (5, 3)
                } else {
                    (4, 2)
                };
                let zone = if self.zone_units[0] < center_goal {
                    0
                } else if connected {
                    landed_cardinal(pose)
                        .filter(|&z| self.zone_units[z] < edge_goal)
                        .unwrap_or(target_zone)
                } else {
                    target_zone
                };
                self.zone_units[zone] = (self.zone_units[zone] + 1).min(if zone == 0 {
                    center_goal
                } else {
                    edge_goal
                });
                let patch = TemplatePatch::from_frame(image, pose).expect("validated patch");
                self.patches.push(patch);
                self.prepared.push(frame);
                self.poses.push(pose);
                for (c, &p) in self.support.iter_mut().zip(&projected) {
                    *c |= p;
                }
                if !connected && self.patches.len() > 1 {
                    // Compact nominal hint must not inflate zone progress or novelty.
                    for (i, cell) in projected.iter_mut().enumerate() {
                        let x = ((i % GRID_W) as f32 + 0.5) * CELL_PX - 160. - pose.x;
                        let y = ((i / GRID_W) as f32 + 0.5) * CELL_PX - 96. - pose.y;
                        *cell &= (x / 32.).powi(2) + (y / 16.).powi(2) <= 1.;
                    }
                }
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
#[cfg(test)]
fn sector(i: usize) -> usize {
    let x = ((i % GRID_W) as f32 + 0.5) * CELL_PX - 160.;
    let y = ((i / GRID_W) as f32 + 0.5) * CELL_PX - 96.;
    if x.abs() < 40. && y.abs() < 20. {
        return 0;
    }
    // 1=N, 2=NE, ... 8=NW.
    (((x.atan2(-y).to_degrees() + 22.5).rem_euclid(360.) / 45.).floor() as usize) % 8 + 1
}
/// Choose the dominant sensor-normalized cardinal, never an awkward corner.
fn landed_cardinal(pose: CanvasPose) -> Option<usize> {
    if pose.x.abs() < 18. && pose.y.abs() < 12. {
        None
    } else if pose.x.abs() / 18. >= pose.y.abs() / 12. {
        Some(if pose.x >= 0. { 3 } else { 7 })
    } else {
        Some(if pose.y >= 0. { 5 } else { 1 })
    }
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

/// Center, then three edge depths; stable Right/Left/Top/Bottom ties.
fn coverage_guidance(fill: [f32; 9]) -> GuidanceDirection {
    if fill[0] < CENTER_LIT_FILL {
        return GuidanceDirection::Center;
    }
    let z = [3, 7, 1, 5]
        .into_iter()
        .min_by(|&a, &b| fill[a].total_cmp(&fill[b]))
        .expect("four cardinal edges");
    match z {
        3 => GuidanceDirection::Right,
        7 => GuidanceDirection::Left,
        1 => GuidanceDirection::Up,
        _ => GuidanceDirection::Down,
    }
}

fn zone_pose_ring(zone: GuidanceDirection, outer: bool) -> CanvasPose {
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
        x: x * if outer { 1.4 } else { 1. },
        y: y * if outer { 1.4 } else { 1. },
        angle_deg: 0.,
    }
}

#[cfg(test)]
fn zone_pose(zone: GuidanceDirection) -> CanvasPose {
    zone_pose_ring(zone, false)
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
    fn connected_presses_credit_one_real_region_even_without_new_area() {
        let mut s = EnrollmentSession::new(EnrollmentConfig::coverage_driven()).unwrap();
        let anchor = image(0., 0., 0., false);
        s.feed_press(&anchor);
        s.feed_press(&anchor);
        let before = s.snapshot();
        assert_eq!(
            s.feed_press(&anchor).outcome,
            EnrollOutcome::RetryMoveFinger
        );
        assert_eq!(s.snapshot().sector_fill, before.sector_fill);
        // A novel angle at the center MUST advance the guided edge, not stall.
        s.zone_units[0] = 5;
        s.zone_units[3] = 3;
        let duplicate = s.feed_press(&anchor);
        assert_eq!(duplicate.outcome, EnrollOutcome::RetryMoveFinger);
        assert_eq!(duplicate.coverage.sector_fill[7], 0.);
        let step = s.feed_press(&image(14., 0., 0., false));
        assert!(step.match_score > VERIFY_THRESHOLD);
        assert_eq!(step.outcome, EnrollOutcome::Accepted);
        assert_eq!(step.coverage.sector_fill[7], 1. / 3.);
        assert_eq!(step.coverage.sector_fill[3], 1.);
        assert_eq!(step.coverage.sector_fill[1], 0.);
        assert_eq!(step.coverage.sector_fill[5], 0.);

        // Connected geometry takes precedence over guidance when it is unfilled.
        let mut s = EnrollmentSession::new(EnrollmentConfig::coverage_driven()).unwrap();
        s.feed_press(&anchor);
        s.zone_units[0] = 5;
        let step = s.feed_press(&image(0., 30., 0., false));
        assert!(step.match_score > VERIFY_THRESHOLD);
        assert_eq!(landed_cardinal(step.pose), Some(7));
        assert_eq!(step.coverage.sector_fill[7], 1. / 3.);
        assert_eq!(step.coverage.sector_fill[3], 0.);
        // Repeating a geometrically full edge with a fresh shift credits guidance.
        s.zone_units[7] = 3;
        s.support.fill(true); // Reproduce accepted novel<.05 connected stalls.
        let step = s.feed_press(&image(0., 52., 0., false));
        assert_eq!(step.outcome, EnrollOutcome::Accepted);
        assert_eq!(step.novel_ratio, 0.);
        assert!(step.match_score > VERIFY_THRESHOLD);
        assert_eq!(step.coverage.sector_fill[3], 1. / 3.);
        assert_eq!(step.coverage.sector_fill[7], 1.);
    }

    #[test]
    fn two_phase_public_feeds_progress_every_accept_and_three_edge_passes() {
        let reference = image(0., 0., 0., false);
        let mut session = EnrollmentSession::new(EnrollmentConfig::coverage_driven()).unwrap();
        let mut rng = 0x1357_9bdfu32;
        let mut previous = [0.; 9];
        let percentages = [
            6, 12, 18, 24, 29, 35, 41, 47, 53, 59, 65, 71, 76, 82, 88, 94, 100,
        ];
        let cues = [0, 0, 0, 0, 3, 7, 1, 5, 3, 7, 1, 5, 3, 7, 1, 5, 9];
        for press in 1..=17 {
            let mut contact = reference.clone();
            // Independent synthetic textures exercise disconnected guided placement.
            for p in &mut contact.pixels {
                rng ^= rng << 13;
                rng ^= rng >> 17;
                rng ^= rng << 5;
                *p = (rng as f64 / u32::MAX as f64 * 4. - 2.) as f32;
            }
            let step = session.feed_press(&contact);
            assert_eq!(step.coverage.accepted_patches, press);
            let fill = step.coverage.sector_fill;
            assert_eq!(
                REGIONS.iter().filter(|&&i| fill[i] != previous[i]).count(),
                1
            );
            assert_eq!(fill[2], fill[1].min(fill[3]));
            assert_eq!(fill[4], fill[3].min(fill[5]));
            assert_eq!(fill[6], fill[5].min(fill[7]));
            assert_eq!(fill[8], fill[7].min(fill[1]));
            previous = fill;
            assert_eq!(step.outcome == EnrollOutcome::Completed, press == 17);
            assert_eq!(step.coverage.next_guidance as usize, cues[press - 1]);
            assert_eq!(
                coverage_percent(&fill, press, press == 17),
                percentages[press - 1]
            );
            if press <= 5 {
                assert_eq!(fill[0], press as f32 / 5.);
                if press < 5 {
                    assert_eq!(step.coverage.next_guidance, GuidanceDirection::Center);
                }
                assert!(fill[1..].iter().all(|&f| f == 0.));
            } else if press == 9 || press == 13 {
                let depth = if press == 9 { 1. / 3. } else { 2. / 3. };
                assert!(fill[1..].iter().all(|&f| f == depth));
            }
            if press == 17 {
                assert_eq!(fill, [1.; 9]);
                assert_eq!(lit_zones(&fill, press), 5);
                let blob = session.template().unwrap().to_bytes();
                assert_eq!(
                    FingerTemplate::from_bytes(&blob).unwrap().patches().len(),
                    17
                );
                assert_eq!(session.feed_press(&contact).coverage.accepted_patches, 17);
            }
        }
    }

    #[test]
    fn coverage_floor_grid_spill_and_safety_cap() {
        let anchor = image(0., 0., 0., false);
        let patch = TemplatePatch::from_frame(&anchor, CanvasPose::default()).unwrap();
        let mut s = EnrollmentSession::new(EnrollmentConfig::coverage_driven()).unwrap();
        s.cells.fill(1);
        assert_eq!(s.snapshot().sector_fill, [0.; 9]);
        s.zone_units = [3; 9];
        s.zone_units[0] = 5;
        s.patches = vec![patch.clone(); 16];
        assert_ne!(s.snapshot().next_guidance, GuidanceDirection::Complete);
        s.patches.push(patch.clone());
        assert_eq!(s.snapshot().next_guidance, GuidanceDirection::Complete);
        s.zone_units = [0; 9];
        for count in 17..24 {
            s.patches = vec![patch.clone(); count];
            assert_ne!(s.snapshot().next_guidance, GuidanceDirection::Complete);
        }
        assert_eq!(s.feed_press(&anchor).outcome, EnrollOutcome::Completed);
        let snap = s.snapshot();
        assert_eq!(snap.accepted_patches, 24);
        assert!(lit_zones(&snap.sector_fill, 24) < 5);
        assert_eq!(coverage_percent(&snap.sector_fill, 24, true), 100);
        assert_eq!(
            FingerTemplate::from_bytes(&s.template().unwrap().to_bytes())
                .unwrap()
                .patches()
                .len(),
            24
        );
        assert_eq!(s.feed_press(&anchor).coverage.accepted_patches, 24);
    }

    #[test]
    fn coverage_guidance_and_percentage_boundaries() {
        assert_eq!(coverage_guidance([0.; 9]), GuidanceDirection::Center);
        let mut fill = [0.5; 9];
        fill[0] = 1.;
        assert_eq!(coverage_guidance(fill), GuidanceDirection::Right);
        assert_eq!(lit_zones(&fill, 8), 1);
        assert_eq!(coverage_percent(&fill, 8, false), 65);
        fill[7] = 0.;
        assert_eq!(coverage_guidance(fill), GuidanceDirection::Left);
        assert_eq!(coverage_percent(&[1.; 9], 12, false), 99);
        assert_eq!(coverage_percent(&[1.; 9], 12, true), 100);
        assert_eq!(coverage_percent(&[f32::NAN; 9], 0, false), 0);
        for (x, y, expected) in [
            (18., 0., 3),
            (-18., 0., 7),
            (0., -12., 1),
            (0., 12., 5),
            (18., -24., 1),
        ] {
            assert_eq!(
                landed_cardinal(CanvasPose {
                    x,
                    y,
                    angle_deg: 0.
                }),
                Some(expected)
            );
        }
        assert_eq!(
            landed_cardinal(CanvasPose {
                x: 17.9,
                y: 11.9,
                angle_deg: 0.
            }),
            None
        );
    }

    #[test]
    fn natural_center_transition_and_real_edge_duplicate_enforcement() {
        let mut s = EnrollmentSession::new(EnrollmentConfig::coverage_driven()).unwrap();
        for (i, angle) in [0., 0., 8., -8., 16.].into_iter().enumerate() {
            let step = s.feed_press(&image(angle, 0., 0., false));
            assert_eq!(step.outcome, EnrollOutcome::Accepted, "{step:?}");
            assert_eq!(step.coverage.sector_fill[0], (i + 1) as f32 / 5.);
            assert!(step.coverage.sector_fill[1..].iter().all(|&v| v == 0.));
            assert_eq!(
                step.coverage.next_guidance,
                if i < 4 {
                    GuidanceDirection::Center
                } else {
                    GuidanceDirection::Right
                }
            );
        }
        // A center repeat with fresh support still must not light an edge.
        s.support.fill(false);
        let before = s.snapshot();
        let repeat = s.feed_press(&image(0., 0., 0., false));
        assert_eq!(repeat.outcome, EnrollOutcome::RetryMoveFinger);
        assert!(repeat.match_score > 0.82 && repeat.novel_ratio > 0.03);
        assert_eq!(repeat.coverage.sector_fill, before.sector_fill);
        assert_eq!(repeat.coverage.cells, before.cells);
        assert_eq!(repeat.coverage.accepted_patches, 5);
        // Overlap/novelty is NEVER required for real shifts or new tilt angles.
        s.support.fill(true);
        let shifted = s.feed_press(&image(0., 24., 0., false));
        assert_eq!(shifted.outcome, EnrollOutcome::Accepted, "{shifted:?}");
        assert_eq!(shifted.novel_ratio, 0.);
        let tilted = s.feed_press(&image(-32., 0., 0., false));
        assert_eq!(tilted.outcome, EnrollOutcome::Accepted, "{tilted:?}");
        assert_eq!(tilted.coverage.accepted_patches, 7);
        let disconnected = s.feed_press(&image(0., 0., 0., true));
        assert!(disconnected.match_score <= VERIFY_THRESHOLD);
        assert_eq!(disconnected.outcome, EnrollOutcome::Accepted);
        assert_eq!(disconnected.coverage.accepted_patches, 8);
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
        assert_eq!(rotated.coverage.next_guidance, GuidanceDirection::Center);
        let fourth = s.feed_press(&image(-14., 0., 0., false));
        assert_eq!(fourth.outcome, EnrollOutcome::Accepted);
        assert_ne!(fourth.coverage.next_guidance, GuidanceDirection::Center);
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
