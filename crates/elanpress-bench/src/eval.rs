use super::{Sessions, quantiles};
use elanpress_core::{
    matcher::{ABLATION_NAMES, ComponentScores, MatchScore, Matcher, PreparedFrame},
    preprocess::{self, RidgeImage},
};
use std::{error::Error, time::Instant};

const THRESHOLD: f32 = 0.70;
fn distribution(label: &str, s: &[f32]) {
    let mut s = s.to_vec();
    s.sort_by(f32::total_cmp);
    println!(
        "{label}: n={} min={:.9} median={:.9} p90={:.9} max={:.9}",
        s.len(),
        s[0],
        s[(s.len() - 1) / 2],
        s[(s.len() - 1) * 90 / 100],
        s[s.len() - 1]
    );
}
fn metrics(label: &str, g: &[f32], i: &[f32]) {
    let max_i = i.iter().copied().fold(0., f32::max);
    let min_g = g.iter().copied().fold(1., f32::min);
    let auc = g
        .iter()
        .flat_map(|g| {
            i.iter().map(move |i| {
                if g > i {
                    1.
                } else if g == i {
                    0.5
                } else {
                    0.
                }
            })
        })
        .sum::<f32>()
        / (g.len() * i.len()) as f32;
    let tar = g.iter().filter(|&&g| g > max_i).count();
    let min_accepted = g
        .iter()
        .copied()
        .filter(|&g| g > max_i)
        .min_by(f32::total_cmp);
    let mut thresholds: Vec<_> = g.iter().chain(i).copied().collect();
    thresholds.sort_by(f32::total_cmp);
    thresholds.dedup();
    let mut prev = (1f32, 0f32);
    let mut eer = 1.;
    for t in thresholds {
        let far = i.iter().filter(|&&s| s > t).count() as f32 / i.len() as f32;
        let frr = g.iter().filter(|&&s| s <= t).count() as f32 / g.len() as f32;
        if far <= frr {
            let d0 = prev.0 - prev.1;
            let d1 = far - frr;
            let a = d0 / (d0 - d1).max(1e-9);
            eer = prev.0 + a * (far - prev.0);
            break;
        }
        prev = (far, frr);
    }
    println!(
        "{label}: AUC={auc:.6} EER(interpolated)={eer:.6} TAR@empirical0FAR={tar}/{} ({:.3}%) min_genuine_template_score={min_g:.9} max_impostor_template_score={max_i:.9} gap={:.9} min_accepted_genuine={min_accepted:?}",
        g.len(),
        100. * tar as f32 / g.len() as f32,
        min_g - max_i
    );
    println!(
        "  fixed threshold score>{THRESHOLD:.2}: TAR={}/{} FAR={}/{} (threshold not fitted to these scores)",
        g.iter().filter(|&&s| s > THRESHOLD).count(),
        g.len(),
        i.iter().filter(|&&s| s > THRESHOLD).count(),
        i.len()
    );
}
fn top(label: &str, ids: &[usize], gallery: &[usize], scores: &[Vec<MatchScore>]) -> Vec<f32> {
    let mut out = Vec::new();
    for &q in ids {
        let (t, s) = gallery
            .iter()
            .filter(|&&t| t != q)
            .map(|&t| (t, scores[q][t]))
            .max_by(|a, b| a.1.score.total_cmp(&b.1.score))
            .unwrap();
        println!(
            "{label} probe={} top={:.9} template={} ncc={:.6} local={:.6} strong={:.6} overlap={} ratio={:.6} psr={:.3} peak={:.6} pose=({:.1},{:.1},{:.1})",
            q + 1,
            s.score,
            t + 1,
            s.global_ncc,
            s.local_block_ncc,
            s.strong_block_ratio,
            s.overlap_px,
            s.overlap_ratio,
            s.psr,
            s.blpoc_peak,
            s.dx,
            s.dy,
            s.angle_deg
        );
        detail_line(label, q + 1, &s);
        out.push(s.score);
    }
    out
}
fn image(
    r: &elanpress_core::dataset::PressRecord,
    fusion: bool,
    timings: &mut [f64; 2],
    selected: &mut [usize; 9],
) -> Result<RidgeImage, Box<dyn Error>> {
    let start = Instant::now();
    let f = if fusion {
        preprocess::fuse_steady(r, 5)
    } else {
        preprocess::select_single_frame_at_ms(r, 200)
    }
    .ok_or("empty/invalid press")?;
    timings[0] += start.elapsed().as_secs_f64() * 1000.;
    selected[f.indices.len()] += 1;
    let start = Instant::now();
    let image = preprocess::extract(
        &f.pixels,
        &r.background,
        r.meta.width as usize,
        r.meta.height as usize,
        f.stability,
    )
    .ok_or("invalid image")?;
    timings[1] += start.elapsed().as_secs_f64() * 1000.;
    Ok(image)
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
            .any(|((name, r), (want, n))| name != want || r.len() != n)
    {
        return Err("benchmark requires the three named sessions and 15/10/10 records; refuses silently relabeling data".into());
    }
    println!(
        "Protocol: A=main-cal[1..15], B=main-nocal[16..25], C=ring[26..35]; asymmetric pair scores use gallery A/B as reference; no self matches. Empirical0FAR threshold is max observed negative, strictly greater accepts; NOT deployment calibration. All three sessions are development data after iteration."
    );
    let m = Matcher::new();
    let workers = std::thread::available_parallelism()
        .map_or(1, usize::from)
        .min(4);
    println!(
        "Gallery matching workers={workers}; also measuring sequential baseline. Both include shared probe rotation preparation; no early acceptance."
    );
    let a: Vec<_> = (0..15).collect();
    let b: Vec<_> = (15..25).collect();
    let c: Vec<_> = (25..35).collect();
    for fusion in [false, true] {
        println!(
            "\nABLATION {}",
            if fusion {
                "steady-5 fusion"
            } else {
                "fixed nearest-200ms"
            }
        );
        let mut timings = [0f64; 2];
        let mut selected = [0usize; 9];
        let prep = Instant::now();
        let frames: Vec<PreparedFrame> = sessions
            .iter()
            .flat_map(|(_, r)| r)
            .map(|r| image(r, fusion, &mut timings, &mut selected).map(|i| m.prepare(i)))
            .collect::<Result<_, _>>()?;
        println!(
            "image preprocessing+gallery FFT {:.3} ms/press",
            prep.elapsed().as_secs_f64() * 1000. / 35.
        );
        println!(
            "preprocessing only {:.3} ms/press: raw selection+fusion {:.3}, ridge extraction {:.3}; selected K histogram={selected:?}",
            (timings[0] + timings[1]) / 35.,
            timings[0] / 35.,
            timings[1] / 35.
        );
        // Frozen M2-A adversarial pose: audit the verifier even if the new
        // candidate search would not propose it. Never alters matching scores.
        let audit = m.compare_at_pose(&frames[16], &frames[30], -48.5, 26.5, -34.5);
        detail_line("AUDIT M2-A C31/B17 frozen pose", 31, &audit);
        println!(
            "AUDIT frozen pose ncc={:.6} local={:.6} overlap={} score={:.9}",
            audit.global_ncc, audit.local_block_ncc, audit.overlap_px, audit.score
        );
        let mut scores = vec![vec![MatchScore::default(); 35]; 35];
        let mut latency = Vec::new();
        let mut serial_latency = Vec::new();
        for q in 0..35 {
            let start = Instant::now();
            let p = m.prepare_probe(frames[q].clone());
            let prepared_ms = start.elapsed().as_secs_f32() * 1000.;
            let skip = if q < 15 { Some(q) } else { None };
            let serial_start = Instant::now();
            let serial = m.compare_gallery(&frames[..15], &p, skip, 1);
            serial_latency.push(prepared_ms + serial_start.elapsed().as_secs_f32() * 1000.);
            let parallel_start = Instant::now();
            let results = m.compare_gallery(&frames[..15], &p, skip, workers);
            latency.push(prepared_ms + parallel_start.elapsed().as_secs_f32() * 1000.);
            assert!(
                serial
                    .iter()
                    .zip(&results)
                    .all(|(a, b)| a.score.to_bits() == b.score.to_bits()
                        && a.ablations.map(f32::to_bits) == b.ablations.map(f32::to_bits))
            );
            scores[q][..15].copy_from_slice(&results);
            for t in 15..25 {
                if q != t {
                    scores[q][t] = m.compare(&frames[t], &p);
                }
            }
            if q >= 25 {
                for t in 25..35 {
                    if q != t {
                        scores[q][t] = m.compare(&frames[t], &p);
                    }
                }
            }
        }
        let s = &scores;
        let within: Vec<_> = a
            .iter()
            .flat_map(|&q| {
                a.iter()
                    .filter(move |&&t| t < q)
                    .map(move |&t| s[q][t].score)
            })
            .collect();
        let cross: Vec<_> = b
            .iter()
            .flat_map(|&q| a.iter().map(move |&t| s[q][t].score))
            .collect();
        let ac: Vec<_> = c
            .iter()
            .flat_map(|&q| a.iter().map(move |&t| s[q][t].score))
            .collect();
        let bc: Vec<_> = c
            .iter()
            .flat_map(|&q| b.iter().map(move |&t| s[q][t].score))
            .collect();
        for (label, s) in [
            ("pair AA", &within),
            ("pair AB", &cross),
            ("pair AC", &ac),
            ("pair BC", &bc),
        ] {
            distribution(label, s);
        }
        let negatives: Vec<_> = ac.iter().chain(&bc).copied().collect();
        metrics("pair AA vs AC", &within, &ac);
        metrics("pair AB vs AC", &cross, &ac);
        metrics("pair AB vs BC", &cross, &bc);
        metrics(
            "pair pooled",
            &within.iter().chain(&cross).copied().collect::<Vec<_>>(),
            &negatives,
        );
        let ta = top("A LOO", &a, &a, &scores);
        let tb = top("B holdout", &b, &a, &scores);
        let tc = top("C impostor", &c, &a, &scores);
        metrics("template A LOO", &ta, &tc);
        metrics("template B holdout", &tb, &tc);
        metrics(
            "template pooled",
            &ta.iter().chain(&tb).copied().collect::<Vec<_>>(),
            &tc,
        );
        let swapped = top("swapped B gallery A genuine", &a, &b, &scores);
        let swapped_c = top("swapped B gallery C impostor", &c, &b, &scores);
        metrics("swapped gallery", &swapped, &swapped_c);
        let ring = top("ring LOO genuine", &c, &c, &scores);
        distribution("ring LOO", &ring);
        for (label, range) in [
            ("A LOO", 0..15),
            ("B genuine", 15..25),
            ("C impostor", 25..35),
        ] {
            let values = &latency[range];
            println!(
                "latency {label}: mean={:.3} ms/probe",
                values.iter().sum::<f32>() / values.len() as f32
            );
        }
        println!(
            "sequential verification latency: mean={:.3} ms/probe A={:.3} B={:.3} C={:.3}",
            serial_latency.iter().sum::<f32>() / 35.,
            serial_latency[..15].iter().sum::<f32>() / 15.,
            serial_latency[15..25].iter().sum::<f32>() / 10.,
            serial_latency[25..].iter().sum::<f32>() / 10.
        );
        println!(
            "quality-gated contact<1800 pixels A/B/C: {:?}",
            [0..15, 15..25, 25..35].map(|range| range
                .filter(|&q| frames[q].image().mask.iter().filter(|&&v| v).count() < 1800)
                .count())
        );
        println!(
            "verification latency ({workers} workers; rotation preparation + 14/15 gallery comparisons; image preprocessing separately reported): mean={:.3} ms/probe quantiles={:?}",
            latency.iter().sum::<f32>() / latency.len() as f32,
            quantiles(latency)
        );
        println!(
            "sequential/4-worker scores and all component ablations: bit-identical for all 35 probes"
        );
        for (label, queries, gallery) in [
            ("A LOO", &a, &a),
            ("B genuine", &b, &a),
            ("swapped", &a, &b),
        ] {
            let positives = component_tops(&scores, queries, gallery);
            let negatives = component_tops(&scores, &c, gallery);
            ablation_report(label, &positives, &negatives);
        }
        stress(&m, &frames, &tb, &component_tops(&scores, &b, &a));
    }
    Ok(())
}
fn stress(
    m: &Matcher,
    frames: &[PreparedFrame],
    full_genuine: &[f32],
    full_components: &[ComponentScores],
) {
    // Equalize gallery area rather than letting low ring coverage make this easy.
    let cropped: Vec<_> = frames[..15]
        .iter()
        .map(|f| {
            let mut i = f.image().clone();
            for y in 0..i.height {
                for x in 0..i.width {
                    let k = y * i.width + x;
                    if !(30..120).contains(&x) || !(12..40).contains(&y) {
                        i.mask[k] = false;
                        i.pixels[k] = 0.;
                    }
                }
            }
            m.prepare(i)
        })
        .collect();
    let mut imp = Vec::new();
    let mut genuine = Vec::new();
    let mut synthetic = [Vec::new(), Vec::new(), Vec::new()];
    let mut crop_components = [Vec::new(), Vec::new()];
    for (q, f) in frames.iter().enumerate().skip(15) {
        let p = m.prepare_probe(f.clone());
        let results = m.compare_gallery(&cropped, &p, None, 4);
        let top_match = best_components(&results);
        println!(
            "STRESS crop probe={} score={:.9} ncc={:.6} local={:.6} strong={:.6} overlap={} orientation={:.6} shift_coherence={:.6}",
            q + 1,
            top_match.score,
            top_match.global_ncc,
            top_match.local_block_ncc,
            top_match.strong_block_ratio,
            top_match.overlap_px,
            top_match.orientation_consistency,
            top_match.shift_coherence
        );
        detail_line("STRESS crop", q + 1, &top_match);
        crop_components[usize::from(q >= 25)].push(top_match.ablations);
        let top = top_match.score;
        if q < 25 {
            genuine.push(top);
        } else {
            imp.push(top);
        }
        if q < 25 {
            for (kind, output) in synthetic.iter_mut().enumerate() {
                let mut i = f.image().clone();
                for y in 0..i.height {
                    for x in 0..i.width {
                        let dst = y * i.width + x;
                        let xx = if kind != 1 { i.width - 1 - x } else { x };
                        let yy = if kind != 0 { i.height - 1 - y } else { y };
                        let src = yy * i.width + xx;
                        i.pixels[dst] = f.image().pixels[src];
                        i.mask[dst] = f.image().mask[src];
                        let o = f.image().orientation[src];
                        i.orientation[dst] = [o[0], if kind == 2 { o[1] } else { -o[1] }];
                    }
                }
                let p = m.prepare_probe(m.prepare(i));
                let best = best_components(&m.compare_gallery(&frames[..15], &p, None, 4));
                detail_line(
                    ["STRESS mirror", "STRESS vertical", "STRESS rotate180"][kind],
                    q + 1,
                    &best,
                );
                output.push(best);
            }
        }
    }
    distribution("STRESS cropped-gallery genuine B", &genuine);
    distribution("STRESS cropped-gallery real impostor C", &imp);
    metrics("STRESS equal-area", &genuine, &imp);
    ablation_report("crop", &crop_components[0], &crop_components[1]);
    for (label, scores) in ["mirror", "vertical", "rotate180"]
        .into_iter()
        .zip(synthetic)
    {
        let values: Vec<_> = scores.iter().map(|s| s.score).collect();
        distribution(
            &format!("STRESS {label} B vs full A (synthetic negative, NOT independent fingers)"),
            &values,
        );
        metrics(
            &format!("STRESS {label} vs full genuine (diagnostic only)"),
            full_genuine,
            &values,
        );
        ablation_report(
            label,
            full_components,
            &scores.iter().map(|s| s.ablations).collect::<Vec<_>>(),
        );
    }
}
fn detail_line(label: &str, probe: usize, s: &MatchScore) {
    println!(
        "DETAIL {label} probe={probe} score={:.9} full_peak={:.6} full_psr={:.3} fine={:.6} tangent_margin={:.6} period_margin={:.6} area={:.6} local_inflation={:.6}",
        s.score,
        s.aligned_peak,
        s.aligned_psr,
        s.fine_ncc,
        s.tangent_margin,
        s.period_margin,
        s.area_confidence,
        s.local_block_ncc - s.global_ncc
    );
    println!("TANGENT {label} probe={probe} ncc={:.6}", s.tangent_ncc);
}
fn best_components(scores: &[MatchScore]) -> MatchScore {
    let mut best = *scores
        .iter()
        .max_by(|a, b| a.score.total_cmp(&b.score))
        .unwrap();
    for k in 0..ABLATION_NAMES.len() {
        best.ablations[k] = scores.iter().map(|s| s.ablations[k]).fold(0., f32::max);
    }
    best
}
fn component_tops(
    scores: &[Vec<MatchScore>],
    queries: &[usize],
    gallery: &[usize],
) -> Vec<ComponentScores> {
    queries
        .iter()
        .map(|&q| {
            best_components(
                &gallery
                    .iter()
                    .filter(|&&t| t != q)
                    .map(|&t| scores[q][t])
                    .collect::<Vec<_>>(),
            )
            .ablations
        })
        .collect()
}
fn ablation_report(label: &str, g: &[ComponentScores], i: &[ComponentScores]) {
    for (k, name) in ABLATION_NAMES.iter().enumerate() {
        let gs: Vec<_> = g.iter().map(|s| s[k]).collect();
        let is: Vec<_> = i.iter().map(|s| s[k]).collect();
        metrics(&format!("COMPONENT {label} {name}"), &gs, &is);
    }
}

#[cfg(test)]
mod tests {
    #[test]
    fn quantile_order() {
        assert_eq!(super::quantiles(vec![3., 1., 2.])[2], 2.);
    }
}
