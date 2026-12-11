//! Numerical-only M3 diagnostics. Does not save ridge images or template blobs.
use crate::Sessions;
use elanpress_core::dataset::write_private_file;
use elanpress_core::matcher::Matcher;
use elanpress_core::mosaic::{
    CanvasPose, EnrollOutcome, EnrollmentConfig, EnrollmentSession, process_record,
};
use elanpress_core::preprocess::RidgeImage;
use elanpress_core::template::{FingerTemplate, TemplatePatch};
use std::{error::Error, fmt::Write, path::Path, time::Instant};

fn transform(a: &RidgeImage, horizontal: bool, vertical: bool) -> RidgeImage {
    let mut b = a.clone();
    for y in 0..52 {
        for x in 0..150 {
            let i = y * 150 + x;
            let j = if vertical { 51 - y } else { y } * 150 + if horizontal { 149 - x } else { x };
            b.pixels[i] = a.pixels[j];
            b.mask[i] = a.mask[j];
            b.orientation[i] = [
                a.orientation[j][0],
                a.orientation[j][1] * if horizontal ^ vertical { -1. } else { 1. },
            ];
        }
    }
    b
}
pub fn run(sessions: &Sessions) -> Result<(), Box<dyn Error>> {
    let expected = [
        ("20261209-035709-right-middle", 15),
        ("20261209-035755-right-middle", 10),
        ("20261209-035904-right-ring", 10),
    ];
    if sessions.len() != 3
        || sessions
            .iter()
            .zip(expected)
            .any(|((n, r), (want, count))| n != want || r.len() != count)
    {
        return Err("mosaic-eval requires the named A/B/C 15/10/10 development sessions".into());
    }
    let images = sessions
        .iter()
        .flat_map(|(_, rs)| rs)
        .map(|r| process_record(r).ok_or("invalid press"))
        .collect::<Result<Vec<_>, _>>()?;
    let mut report = String::from(
        "M3-1 steady-5 fusion; threshold strictly >0.70. A/B/C are inspected development data, NOT population FAR or independent validation. No geometric score bonus. Quantization compares the original f32+orientation gallery against decoded normalized-field reconstruction.\n",
    );
    let matcher = Matcher::new();
    let gallery: Vec<_> = images[..15]
        .iter()
        .cloned()
        .map(|i| matcher.prepare(i))
        .collect();
    // Fidelity gallery is not a claimed stitched mosaic; zero poses are irrelevant
    // to score-only measurement. The guided simulation below measures stored poses.
    let patches = images[..15]
        .iter()
        .map(|i| TemplatePatch::from_frame(i, CanvasPose::default()))
        .collect::<Result<Vec<_>, _>>()?;
    let start = Instant::now();
    let template = FingerTemplate::new(patches)?;
    let blob = template.to_bytes();
    let encode_ms = start.elapsed().as_secs_f64() * 1000.;
    let start = Instant::now();
    let decoded = FingerTemplate::from_bytes(&blob)?;
    let decode_ms = start.elapsed().as_secs_f64() * 1000.;
    writeln!(
        report,
        "FIDELITY patches=15 bytes={} construct+encode_ms={encode_ms:.3} decode_precompute_ms={decode_ms:.3}",
        blob.len()
    )?;
    let groups: Vec<(&str, Vec<RidgeImage>)> = vec![
        ("B", images[15..25].to_vec()),
        ("C", images[25..35].to_vec()),
        (
            "MirrorB",
            images[15..25]
                .iter()
                .map(|i| transform(i, true, false))
                .collect(),
        ),
        (
            "VFlipB",
            images[15..25]
                .iter()
                .map(|i| transform(i, false, true))
                .collect(),
        ),
        (
            "Rot180B",
            images[15..25]
                .iter()
                .map(|i| transform(i, true, true))
                .collect(),
        ),
    ];
    let mut max_delta = 0f32;
    let mut decisions_identical = true;
    let mut fidelity_fa = 0;
    for (name, probes) in &groups {
        let mut original_accept = 0;
        let mut decoded_accept = 0;
        let mut group_delta = 0f32;
        for (i, image) in probes.iter().enumerate() {
            let p = matcher.prepare_probe(matcher.prepare(image.clone()));
            let scores = matcher.compare_gallery(&gallery, &p, None, 4);
            let old = scores
                .iter()
                .map(|s| s.score)
                .max_by(f32::total_cmp)
                .unwrap_or(0.);
            let new = decoded.verify(image, 4);
            let delta = (old - new.score).abs();
            max_delta = max_delta.max(delta);
            group_delta = group_delta.max(delta);
            original_accept += usize::from(old > 0.70);
            decoded_accept += usize::from(new.matched);
            decisions_identical &= (old > 0.70) == new.matched;
            writeln!(
                report,
                "FIDELITY {name} probe={} original={old:.9} decoded={:.9} abs_delta={delta:.9}",
                i + 1,
                new.score
            )?;
        }
        if *name != "B" {
            fidelity_fa += decoded_accept;
        }
        writeln!(
            report,
            "FIDELITY {name} original_accept={original_accept}/10 decoded_accept={decoded_accept}/10 max_abs_delta={group_delta:.9}"
        )?;
    }
    writeln!(
        report,
        "FIDELITY max_abs_score_delta={max_delta:.9} identical_decisions={decisions_identical} false_accepts={fidelity_fa}/40 fidelity_under_0.005={}",
        max_delta < 0.005
    )?;
    let config = EnrollmentConfig::default();
    let target = config.target_patches;
    let mut session = EnrollmentSession::new(config)?;
    let mut retries = [0usize; 3];
    let mut completed_at = None;
    let enroll_start = Instant::now();
    for (i, image) in images[..15].iter().enumerate() {
        let step = session.feed_press(image);
        if step.outcome == EnrollOutcome::Completed && completed_at.is_none() {
            completed_at = Some(i + 1);
        }
        match step.outcome {
            EnrollOutcome::RetryQuality => retries[0] += 1,
            EnrollOutcome::RetryNeedOverlap => retries[1] += 1,
            EnrollOutcome::RetryMoveFinger => retries[2] += 1,
            _ => {}
        }
        writeln!(
            report,
            "ENROLL A{} {:?} accepted={} score={:.9} novelty={:.6} pose=({:.3},{:.3},{:.3}) coverage_cells={} progress={:.6} sectors={:?} guidance={:?}",
            i + 1,
            step.outcome,
            step.coverage.accepted_patches,
            step.match_score,
            step.novel_ratio,
            step.pose.x,
            step.pose.y,
            step.pose.angle_deg,
            step.coverage.total_covered_cells,
            step.coverage.progress,
            step.coverage.sector_fill,
            step.coverage.next_guidance
        )?;
    }
    writeln!(
        report,
        "ENROLL total_ms={:.3}",
        enroll_start.elapsed().as_secs_f64() * 1000.
    )?;
    let start = Instant::now();
    let stitched = session.template()?;
    let bytes = stitched.to_bytes();
    let encode_ms = start.elapsed().as_secs_f64() * 1000.;
    let start = Instant::now();
    let stitched = FingerTemplate::from_bytes(&bytes)?;
    let decode_ms = start.elapsed().as_secs_f64() * 1000.;
    writeln!(
        report,
        "MOSAIC accepted={}/{target} from_A=15 first_complete_at_A={} retries_quality={} retries_overlap={} retries_duplicate={} completed={} bytes={} construct_serialize_ms={encode_ms:.3} deserialize_precompute_ms={decode_ms:.3}",
        stitched.patches().len(),
        completed_at.unwrap_or(0),
        retries[0],
        retries[1],
        retries[2],
        stitched.patches().len() >= target,
        bytes.len()
    )?;
    let mut mosaic_fa = 0;
    let mut tar = 0;
    let mut min_genuine = 1f32;
    let mut max_impostor = 0f32;
    for (name, probes) in &groups {
        let mut accepted = 0;
        let mut neighbors = Vec::new();
        let mut latencies = Vec::new();
        let mut min = 1f32;
        let mut max = 0f32;
        for (i, image) in probes.iter().enumerate() {
            let start = Instant::now();
            let r = stitched.verify(image, 4);
            let ms = start.elapsed().as_secs_f64() * 1000.;
            accepted += usize::from(r.matched);
            neighbors.push(r.consistent_neighbors);
            latencies.push(ms);
            min = min.min(r.score);
            max = max.max(r.score);
            writeln!(
                report,
                "VERIFY {name} probe={} matched={} score={:.9} neighbors={} residual_px={:.3} overlap={} pose=({:.3},{:.3},{:.3}) verify_ms={ms:.3}",
                i + 1,
                r.matched,
                r.score,
                r.consistent_neighbors,
                r.pose_residual_px,
                r.overlap_pixels,
                r.pose.x,
                r.pose.y,
                r.pose.angle_deg
            )?;
        }
        if *name == "B" {
            tar = accepted;
            min_genuine = min;
        } else {
            mosaic_fa += accepted;
            max_impostor = max_impostor.max(max);
        }
        neighbors.sort();
        latencies.sort_by(f64::total_cmp);
        writeln!(
            report,
            "MOSAIC {name} accepts={accepted}/10 score_range=[{min:.9},{max:.9}] neighbors_sorted={neighbors:?} verify_ms_mean={:.3} median={:.3} max={:.3}",
            latencies.iter().sum::<f64>() / 10.,
            latencies[4],
            latencies[9]
        )?;
    }
    // Include raw steady selection/extraction in an end-to-end latency separately.
    let start = Instant::now();
    for r in &sessions[1].1 {
        stitched.verify(&process_record(r).ok_or("invalid press")?, 4);
    }
    writeln!(
        report,
        "SUMMARY TAR={tar}/10 real_C_FAR and synthetic FAR see groups; combined_negative_accepts={mosaic_fa}/40 min_genuine={min_genuine:.9} max_impostor={max_impostor:.9} score_gap={:.9} e2e_B_preprocess_verify_ms_mean={:.3}",
        min_genuine - max_impostor,
        start.elapsed().as_secs_f64() * 100.
    )?;
    let passed = max_delta < 0.005
        && decisions_identical
        && fidelity_fa == 0
        && mosaic_fa == 0
        && stitched.patches().len() == target
        && tar == 10;
    writeln!(
        report,
        "Required codec/security/completion/TAR checks pass={passed}; verification threshold and matcher unchanged. Enrollment trusts quality, not identity: never inject other fingers during enrollment."
    )?;
    write_private_file(Path::new("private/m3-mosaic-eval.txt"), report.as_bytes())?;
    println!("{report}");
    if !passed {
        return Err("M3 fidelity/security check failed; see private/m3-mosaic-eval.txt".into());
    }
    Ok(())
}
