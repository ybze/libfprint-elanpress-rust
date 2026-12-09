use super::{Sessions, quantiles, stripe};
use elanpress_core::{
    fft::{Complex, Fft2D},
    preprocess::{self, RidgeImage},
};
fn wavelength(i: &RidgeImage) -> f32 {
    let (w, h) = (256, 128);
    let fft = Fft2D::new(w, h);
    let mut a = vec![Complex::default(); w * h];
    for y in 0..i.height {
        for x in 0..i.width {
            let k = y * i.width + x;
            let wx = (std::f32::consts::PI * x as f32 / (i.width - 1) as f32)
                .sin()
                .powi(2);
            let wy = (std::f32::consts::PI * y as f32 / (i.height - 1) as f32)
                .sin()
                .powi(2);
            if i.mask[k] {
                a[y * w + x].re = i.pixels[k] * wx * wy;
            }
        }
    }
    fft.transform(&mut a, false);
    let mut power = [0f64; 64];
    let mut count = [0usize; 64];
    for y in 0..h {
        for x in 0..w {
            let fx = x.min(w - x) as f32 / w as f32;
            let fy = y.min(h - y) as f32 / h as f32;
            let f = (fx * fx + fy * fy).sqrt();
            let b = (f * 128.).round() as usize;
            if (6..=32).contains(&b) {
                power[b] += a[y * w + x].norm_sqr() as f64;
                count[b] += 1;
            }
        }
    }
    let best = (6..=32)
        .max_by(|&a, &b| {
            (power[a] / count[a].max(1) as f64).total_cmp(&(power[b] / count[b].max(1) as f64))
        })
        .unwrap();
    128. / best as f32
}
fn mean(v: &[f32]) -> f32 {
    v.iter().sum::<f32>() / v.len().max(1) as f32
}
fn band_noise(d: &[f32], i: &RidgeImage) -> f32 {
    let a = preprocess::gaussian(d, i.width, i.height, 0.8);
    let b = preprocess::gaussian(d, i.width, i.height, 3.);
    let v: Vec<_> = a
        .iter()
        .zip(b)
        .zip(&i.mask)
        .filter(|(_, m)| **m)
        .map(|((&a, b), _)| a - b)
        .collect();
    quantiles(v)[6]
}
pub fn extra(sessions: &Sessions) {
    println!(
        "Ridge wavelength = peak radial mean power of masked/local-normalized DoG signal (Hann aperture, FFT256x128; search4..21px). Fusion residual noise uses per-pixel temporal variance: includes motion, NOT independent-noise ground truth; predicted K reduction assumes iid noise."
    );
    for (name, records) in sessions {
        let mut waves = Vec::new();
        let mut contacts = Vec::new();
        let mut contrasts = Vec::new();
        let mut coherences = Vec::new();
        let mut ks = Vec::new();
        let mut residual = Vec::new();
        let mut snr_single = Vec::new();
        let mut snr_fused = Vec::new();
        let mut gains = Vec::new();
        let mut duplicates = 0;
        let mut intervals = 0;
        let mut bg_lines = [0.; 2];
        let mut code_counts = [0usize; 4];
        let mut total = 0;
        let mut observed_gain = Vec::new();
        let mut fixed_band_noise = Vec::new();
        let mut fused_band_noise = Vec::new();
        for r in records {
            let (w, h) = (r.meta.width as usize, r.meta.height as usize);
            let bg: Vec<_> = r.background.iter().map(|&x| x as f32).collect();
            let (row, col) = stripe(&bg, w, h);
            bg_lines[0] += row / records.len() as f32;
            bg_lines[1] += col / records.len() as f32;
            for p in r.frames.windows(2) {
                intervals += 1;
                if p[0].pixels == p[1].pixels {
                    duplicates += 1;
                }
            }
            for f in &r.frames {
                for &v in &f.pixels {
                    total += 1;
                    for (n, code) in code_counts.iter_mut().zip([0, 4096, 8192, 9216]) {
                        if v == code {
                            *n += 1;
                        }
                    }
                }
            }
            let f = preprocess::fuse_steady(r, 5).unwrap();
            let single = preprocess::select_single_frame_at_ms(r, 200).unwrap();
            let i = preprocess::extract(&f.pixels, &r.background, w, h, f.stability).unwrap();
            let si = preprocess::extract(&single.pixels, &r.background, w, h, 0.).unwrap();
            waves.push(wavelength(&i));
            contacts.push(i.quality.contact_fraction);
            contrasts.push(i.quality.ridge_contrast);
            coherences.push(i.quality.coherence);
            ks.push(f.indices.len() as f32);
            let mut var = 0.;
            let mut count = 0usize;
            if f.indices.len() > 1 {
                for (k, &valid) in i.mask.iter().enumerate() {
                    if valid {
                        for &t in &f.indices {
                            var += (r.frames[t].pixels[k] as f32 - f.pixels[k]).powi(2);
                        }
                        count += f.indices.len() - 1;
                    }
                }
            }
            let noise = (var / count.max(1) as f32).sqrt();
            residual.push(noise);
            if noise > 0. {
                let ss = 20. * (si.quality.ridge_contrast / noise).log10();
                let fs = 20.
                    * (i.quality.ridge_contrast / (noise / (f.indices.len() as f32).sqrt()))
                        .log10();
                snr_single.push(ss);
                snr_fused.push(fs);
                gains.push(fs - ss);
            }
            if f.indices.len() >= 2 && r.frames.len() >= 2 {
                let n0 = f.indices.len().div_ceil(2);
                let n1 = f.indices.len() / 2;
                let mut d = vec![0.; w * h];
                for (j, &t) in f.indices.iter().enumerate() {
                    for (v, &p) in d.iter_mut().zip(&r.frames[t].pixels) {
                        *v += if j % 2 == 0 {
                            p as f32 / n0 as f32
                        } else {
                            -(p as f32) / n1 as f32
                        };
                    }
                }
                let fn_ = band_noise(&d, &i) * ((n0 * n1) as f32).sqrt() / (n0 + n1) as f32;
                let t = single.indices[0];
                let next = if t + 1 < r.frames.len() { t + 1 } else { t - 1 };
                let d: Vec<_> = r.frames[t]
                    .pixels
                    .iter()
                    .zip(&r.frames[next].pixels)
                    .map(|(&a, &b)| a as f32 - b as f32)
                    .collect();
                let sn = band_noise(&d, &si) / 2f32.sqrt();
                if sn > 0. && fn_ > 0. {
                    fixed_band_noise.push(sn);
                    fused_band_noise.push(fn_);
                    observed_gain.push(
                        20. * ((i.quality.ridge_contrast / fn_) / (si.quality.ridge_contrast / sn))
                            .log10(),
                    );
                }
            }
        }
        println!(
            "{name}: bg line RMS [row,col]={bg_lines:?}; identical adjacent frames={duplicates}/{intervals}; exact code fractions [0,4096,8192,9216]={:?}",
            code_counts.map(|n| n as f32 / total as f32)
        );
        println!(
            "  wavelength [min,p5,median,p95,max,mean,std]={:?}",
            quantiles(waves)
        );
        println!(
            "  fused contact quantiles={:?}; contrast mean={:.3} coherence mean={:.6} K mean={:.3}",
            quantiles(contacts),
            mean(&contrasts),
            mean(&coherences),
            mean(&ks)
        );
        println!(
            "  selected-window residual std quantiles={:?}; predicted SNR(dB) mean fixed={:.3} fused={:.3} gain={:.3} (iid ASSUMPTION, includes selected-window motion)",
            quantiles(residual),
            mean(&snr_single),
            mean(&snr_fused),
            mean(&gains)
        );
        println!(
            "  empirical alternating-split ridge-band noise mean fixed200={:.3} fused={:.3} ADC; SNR-proxy gain mean={:.3}dB quantiles={:?} (different selected times; motion/correlated/duplicate frames bias this estimator; not true SNR)",
            mean(&fixed_band_noise),
            mean(&fused_band_noise),
            mean(&observed_gain),
            quantiles(observed_gain.clone())
        );
    }
}
