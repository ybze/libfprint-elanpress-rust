//! Dependency-free radix-2 FFT. Forward is unscaled; inverse divides by N.
use std::ops::{Add, Mul, Sub};

#[derive(Clone, Copy, Debug, Default)]
pub struct Complex {
    pub re: f32,
    pub im: f32,
}
impl Complex {
    pub fn new(re: f32, im: f32) -> Self {
        Self { re, im }
    }
    pub fn conj(self) -> Self {
        Self::new(self.re, -self.im)
    }
    pub fn norm_sqr(self) -> f32 {
        self.re * self.re + self.im * self.im
    }
}
impl Add for Complex {
    type Output = Self;
    fn add(self, b: Self) -> Self {
        Self::new(self.re + b.re, self.im + b.im)
    }
}
impl Sub for Complex {
    type Output = Self;
    fn sub(self, b: Self) -> Self {
        Self::new(self.re - b.re, self.im - b.im)
    }
}
impl Mul for Complex {
    type Output = Self;
    fn mul(self, b: Self) -> Self {
        Self::new(
            self.re * b.re - self.im * b.im,
            self.re * b.im + self.im * b.re,
        )
    }
}

#[derive(Clone)]
pub struct FftPlan {
    n: usize,
    reverse: Vec<usize>,
    roots: Vec<Complex>,
}
impl FftPlan {
    pub fn new(n: usize) -> Self {
        assert!(n.is_power_of_two() && n >= 2);
        let reverse = (0..n)
            .map(|i| i.reverse_bits() >> (usize::BITS - n.trailing_zeros()))
            .collect();
        let roots = (0..n / 2)
            .map(|i| {
                let a = -2. * std::f32::consts::PI * i as f32 / n as f32;
                Complex::new(a.cos(), a.sin())
            })
            .collect();
        Self { n, reverse, roots }
    }
    pub fn transform(&self, a: &mut [Complex], inverse: bool) {
        assert_eq!(a.len(), self.n);
        for i in 0..self.n {
            let j = self.reverse[i];
            if i < j {
                a.swap(i, j);
            }
        }
        let mut size = 2;
        while size <= self.n {
            let half = size / 2;
            let stride = self.n / size;
            for chunk in a.chunks_exact_mut(size) {
                for j in 0..half {
                    let mut root = self.roots[j * stride];
                    if inverse {
                        root.im = -root.im;
                    }
                    let v = chunk[j + half] * root;
                    let u = chunk[j];
                    chunk[j] = u + v;
                    chunk[j + half] = u - v;
                }
            }
            size *= 2;
        }
        if inverse {
            for v in a {
                v.re /= self.n as f32;
                v.im /= self.n as f32;
            }
        }
    }
}
#[derive(Clone)]
pub struct Fft2D {
    pub width: usize,
    pub height: usize,
    row: FftPlan,
    col: FftPlan,
}
impl Fft2D {
    pub fn new(width: usize, height: usize) -> Self {
        Self {
            width,
            height,
            row: FftPlan::new(width),
            col: FftPlan::new(height),
        }
    }
    pub fn transform(&self, a: &mut [Complex], inverse: bool) {
        let mut scratch = vec![Complex::default(); self.height];
        self.transform_with_scratch(a, inverse, &mut scratch);
    }
    /// Caller-owned column workspace, reusable across repeated transforms.
    pub fn transform_with_scratch(&self, a: &mut [Complex], inverse: bool, col: &mut [Complex]) {
        assert_eq!(a.len(), self.width * self.height);
        assert_eq!(col.len(), self.height);
        for row in a.chunks_exact_mut(self.width) {
            self.row.transform(row, inverse);
        }
        for x in 0..self.width {
            for y in 0..self.height {
                col[y] = a[y * self.width + x];
            }
            self.col.transform(col, inverse);
            for y in 0..self.height {
                a[y * self.width + x] = col[y];
            }
        }
    }
}
#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn impulse_and_known_correlation_shift() {
        let fft = Fft2D::new(16, 8);
        let mut a = vec![Complex::default(); 128];
        let mut b = a.clone();
        a[2 * 16 + 3].re = 1.;
        b[5 * 16 + 7].re = 1.;
        fft.transform(&mut a, false);
        fft.transform(&mut b, false);
        assert!(a.iter().all(|v| (v.norm_sqr() - 1.).abs() < 1e-5));
        for (a, b) in a.iter_mut().zip(b) {
            *a = *a * b.conj();
        }
        fft.transform(&mut a, true);
        let peak = a
            .iter()
            .enumerate()
            .max_by(|a, b| a.1.re.total_cmp(&b.1.re))
            .unwrap();
        assert_eq!(peak.0, 5 * 16 + 12);
        assert!((peak.1.re - 1.).abs() < 1e-6);
    }
    #[test]
    fn agrees_with_direct_dft() {
        let p = FftPlan::new(16);
        let mut a: Vec<_> = (0..16)
            .map(|i| Complex::new((i % 7) as f32, (i % 3) as f32))
            .collect();
        let original = a.clone();
        p.transform(&mut a, false);
        for (k, &v) in a.iter().enumerate() {
            let mut direct = Complex::default();
            for (j, &x) in original.iter().enumerate() {
                let phi = -std::f32::consts::TAU * (k * j) as f32 / 16.;
                direct = direct + x * Complex::new(phi.cos(), phi.sin());
            }
            assert!(
                (v - direct).norm_sqr() < 1e-7,
                "k={k} fft={v:?} dft={direct:?}"
            );
        }
    }
    #[test]
    fn inverse_and_parseval() {
        for (w, h) in [(8, 4), (256, 128)] {
            let p = Fft2D::new(w, h);
            let a: Vec<_> = (0..w * h)
                .map(|i| Complex::new(((i * 17 % 113) as f32).sin(), 0.))
                .collect();
            let mut b = a.clone();
            p.transform(&mut b, false);
            let e = a.iter().map(|x| x.norm_sqr() as f64).sum::<f64>();
            let f = b.iter().map(|x| x.norm_sqr() as f64).sum::<f64>() / (w * h) as f64;
            assert!((e - f).abs() / e < 1e-5);
            p.transform(&mut b, true);
            assert!(
                a.iter()
                    .zip(b)
                    .all(|(x, y)| (x.re - y.re).abs() < 2e-5 && y.im.abs() < 2e-5)
            );
        }
    }
    #[test]
    fn packed_real_forward_and_two_inverse_surfaces() {
        let (w, h) = (32, 16);
        let fft = Fft2D::new(w, h);
        let a: Vec<_> = (0..w * h)
            .map(|i| Complex::new(((i * 17 % 97) as f32).sin(), 0.))
            .collect();
        let b: Vec<_> = (0..w * h)
            .map(|i| Complex::new(((i * 31 % 83) as f32).cos(), 0.))
            .collect();
        let mut sa = a.clone();
        let mut sb = b.clone();
        fft.transform(&mut sa, false);
        fft.transform(&mut sb, false);
        let mut packed: Vec<_> = a
            .iter()
            .zip(&b)
            .map(|(a, b)| Complex::new(a.re, b.re))
            .collect();
        let mut scratch = vec![Complex::default(); h];
        fft.transform_with_scratch(&mut packed, false, &mut scratch);
        for y in 0..h {
            for x in 0..w {
                let i = y * w + x;
                let z = packed[i];
                let zm = packed[(h - y) % h * w + (w - x) % w].conj();
                let recovered_a = Complex::new((z.re + zm.re) * 0.5, (z.im + zm.im) * 0.5);
                let recovered_b = Complex::new((z.im - zm.im) * 0.5, (zm.re - z.re) * 0.5);
                assert!((recovered_a - sa[i]).norm_sqr() < 1e-8);
                assert!((recovered_b - sb[i]).norm_sqr() < 1e-8);
            }
        }
        let mut combined: Vec<_> = sa
            .iter()
            .zip(sb)
            .map(|(a, b)| Complex::new(a.re - b.im, a.im + b.re))
            .collect();
        fft.transform_with_scratch(&mut combined, true, &mut scratch);
        assert!(
            combined
                .iter()
                .zip(a.iter().zip(b))
                .all(|(z, (a, b))| (z.re - a.re).abs() < 1e-5 && (z.im - b.re).abs() < 1e-5)
        );
    }
}
