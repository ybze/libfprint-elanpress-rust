//! Offline only: no USB, no image or template output, numerical summaries only.
use elanpress_core::dataset::{PressRecord, read_press_file};
use std::{error::Error, path::Path};
mod diagnostics;
mod eval;
mod mosaic_eval;

type Sessions = Vec<(String, Vec<PressRecord>)>;

// Both evaluators require the same exact session names and press counts.
const SESSION_A: &str = "A";
const SESSION_B: &str = "B";
const SESSION_C: &str = "C";
const EXPECTED_SESSIONS: [(&str, usize); 3] = [(SESSION_A, 15), (SESSION_B, 10), (SESSION_C, 10)];

fn load(root: &Path) -> Result<Sessions, Box<dyn Error>> {
    let mut dirs = std::fs::read_dir(root)?.collect::<Result<Vec<_>, _>>()?;
    dirs.sort_by_key(|d| d.file_name());
    let mut sessions = Vec::new();
    for dir in dirs {
        if !dir.file_type()?.is_dir() {
            continue;
        }
        let mut files = std::fs::read_dir(dir.path())?.collect::<Result<Vec<_>, _>>()?;
        files.sort_by_key(|d| d.file_name());
        let records = files
            .iter()
            .filter(|f| f.path().extension().is_some_and(|e| e == "eprec"))
            .map(|f| read_press_file(&f.path()))
            .collect::<Result<Vec<_>, _>>()?;
        if !records.is_empty() {
            sessions.push((dir.file_name().to_string_lossy().into_owned(), records));
        }
    }
    Ok(sessions)
}
fn quantiles(mut v: Vec<f32>) -> [f32; 7] {
    if v.is_empty() {
        return [0.; 7];
    }
    v.sort_by(f32::total_cmp);
    let mean64 = v.iter().map(|&x| x as f64).sum::<f64>() / v.len() as f64;
    let std = (v.iter().map(|&x| (x as f64 - mean64).powi(2)).sum::<f64>() / v.len() as f64).sqrt()
        as f32;
    let mean = mean64 as f32;
    [
        v[0],
        v[(v.len() - 1) * 5 / 100],
        v[(v.len() - 1) / 2],
        v[(v.len() - 1) * 95 / 100],
        v[v.len() - 1],
        mean,
        std,
    ]
}
fn stripe(v: &[f32], w: usize, h: usize) -> (f32, f32) {
    let row: Vec<_> = v
        .chunks(w)
        .map(|r| r.iter().sum::<f32>() / w as f32)
        .collect();
    let col: Vec<_> = (0..w)
        .map(|x| (0..h).map(|y| v[y * w + x]).sum::<f32>() / h as f32)
        .collect();
    // Adjacent line differences reduce contamination by slow contact shading.
    let rms = |v: &[f32]| {
        (v.windows(2).map(|p| (p[0] - p[1]).powi(2)).sum::<f32>() / (v.len() - 1) as f32 / 2.)
            .sqrt()
    };
    (rms(&row), rms(&col))
}
fn diagnose(sessions: &Sessions) {
    println!(
        "quantiles=[min,p5,p50,p95,max,mean,std]; touched=120..600ms frames with DC-invariant ridge contact>5% (all pixels, including noncontact); temporal pairs require both touched. Line FPN proxy=adjacent line-mean difference RMS/sqrt(2), also includes ridge energy"
    );
    for (name, records) in sessions {
        let mut bg = Vec::new();
        let mut touch = Vec::new();
        let mut noise = Vec::new();
        let mut lines = [0.; 4];
        let mut zeros = 0usize;
        let mut saturated = 0usize;
        let mut touched_frames = 0;
        for r in records {
            let (w, h) = (r.meta.width as usize, r.meta.height as usize);
            bg.extend(r.background.iter().map(|&x| x as f32));
            let has_touch: Vec<_> = r
                .frames
                .iter()
                .map(|f| {
                    let pixels: Vec<_> = f.pixels.iter().map(|&x| x as f32).collect();
                    elanpress_core::preprocess::extract(&pixels, &r.background, w, h, 0.)
                        .is_some_and(|i| i.quality.contact_fraction > 0.05)
                })
                .collect();
            for (j, f) in r.frames.iter().enumerate() {
                if (120..=600).contains(&f.timestamp_ms) && has_touch[j] {
                    touched_frames += 1;
                    touch.extend(f.pixels.iter().map(|&x| x as f32));
                    zeros += f.pixels.iter().filter(|&&x| x == 0).count();
                    saturated += f.pixels.iter().filter(|&&x| x == 16383).count();
                }
            }
            for (j, pair) in r.frames.windows(2).enumerate() {
                if pair[0].timestamp_ms >= 120
                    && pair[1].timestamp_ms <= 600
                    && has_touch[j]
                    && has_touch[j + 1]
                {
                    let d: Vec<_> = pair[0]
                        .pixels
                        .iter()
                        .zip(&pair[1].pixels)
                        .map(|(&a, &b)| a as f32 - b as f32)
                        .collect();
                    noise.push(quantiles(d)[6] / 2f32.sqrt());
                }
            }
            let f = r
                .frames
                .iter()
                .min_by_key(|f| f.timestamp_ms.abs_diff(200))
                .unwrap();
            let raw: Vec<_> = f.pixels.iter().map(|&x| x as f32).collect();
            let sub: Vec<_> = raw
                .iter()
                .zip(&r.background)
                .map(|(&x, &b)| x - b as f32)
                .collect();
            let a = stripe(&raw, w, h);
            let b = stripe(&sub, w, h);
            for (dst, v) in lines.iter_mut().zip([a.0, a.1, b.0, b.1]) {
                *dst += v / records.len() as f32;
            }
        }
        println!(
            "{name}: presses={} frames={} background={:?} touched={:?} zero={:.4}% saturated={:.4}%",
            records.len(),
            records.iter().map(|r| r.frames.len()).sum::<usize>(),
            quantiles(bg),
            quantiles(touch.clone()),
            100. * zeros as f32 / touch.len() as f32,
            100. * saturated as f32 / touch.len() as f32
        );
        println!(
            "  touched frame count={touched_frames}; background identical across presses={}",
            records
                .windows(2)
                .all(|r| r[0].background == r[1].background)
        );
        println!(
            "  temporal pair std/sqrt(2) [min,p5,median,p95,max,mean,std]={:?}; line [raw-row,raw-col,sub-row,sub-col]={lines:?}",
            quantiles(noise)
        );
    }
}
fn main() -> Result<(), Box<dyn Error>> {
    let args: Vec<_> = std::env::args().collect();
    if args.len() != 3 || !["diagnose", "eval", "mosaic-eval"].contains(&args[1].as_str()) {
        return Err("usage: elanpress-bench <diagnose|eval|mosaic-eval> DATASET".into());
    }
    let sessions = load(Path::new(&args[2]))?;
    if sessions.is_empty()
        || sessions
            .iter()
            .flat_map(|(_, r)| r)
            .any(|r| r.frames.is_empty() || r.meta.width != 150 || r.meta.height != 52)
    {
        return Err("benchmark requires nonempty 150x52 press records".into());
    }
    match args[1].as_str() {
        "diagnose" => {
            diagnose(&sessions);
            diagnostics::extra(&sessions);
        }
        "mosaic-eval" => mosaic_eval::run(&sessions)?,
        _ => eval::run(&sessions)?,
    }
    Ok(())
}
