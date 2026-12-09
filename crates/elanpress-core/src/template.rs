//! EPTPL001: little-endian, bounded, compact ridge templates. CRC is integrity,
//! not authentication; callers must protect biometric blobs and their provenance.
use crate::matcher::{Matcher, PreparedFrame};
use crate::mosaic::{CanvasPose, VerifyResult, verify_gallery};
use crate::preprocess::{Quality, RidgeImage, normalized_orientation};

pub const MAX_TEMPLATE_BYTES: usize = 4 * 1024 * 1024;
const HEADER: usize = 18;
const PIXELS: usize = 150 * 52;
const MASK_BYTES: usize = PIXELS.div_ceil(8);
const PATCH_BYTES: usize = 28 + PIXELS + MASK_BYTES;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct TemplateError;
impl std::fmt::Display for TemplateError {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.write_str("invalid EPTPL001 template")
    }
}
impl std::error::Error for TemplateError {}

/// IEEE CRC32 (reflected polynomial 0xedb88320, init/final xor all ones).
pub fn crc32(bytes: &[u8]) -> u32 {
    let mut crc = !0u32;
    for &b in bytes {
        crc ^= b as u32;
        for _ in 0..8 {
            crc = (crc >> 1) ^ (0xedb88320 & 0u32.wrapping_sub(crc & 1));
        }
    }
    !crc
}

#[derive(Clone, Debug)]
pub struct TemplatePatch {
    pub canvas_x: f32,
    pub canvas_y: f32,
    pub canvas_angle_deg: f32,
    pub ridges: Vec<i8>,
    pub contact_mask: Vec<u8>,
    pub quality: Quality,
}

pub(crate) fn valid_image(image: &RidgeImage) -> bool {
    image.width == 150
        && image.height == 52
        && image.pixels.len() == PIXELS
        && image.mask.len() == PIXELS
        && image.orientation.len() == PIXELS
        && image.pixels.iter().all(|v| v.is_finite())
        && image.orientation.iter().flatten().all(|v| v.is_finite())
        && valid_quality(image.quality)
}
fn valid_quality(q: Quality) -> bool {
    [q.contact_fraction, q.coherence, q.clarity]
        .iter()
        .all(|v| v.is_finite() && (0.0..=1.0).contains(v))
        && q.ridge_contrast.is_finite()
        && q.ridge_contrast >= 0.
}
impl TemplatePatch {
    pub fn from_frame(image: &RidgeImage, pose: CanvasPose) -> Result<Self, TemplateError> {
        if !valid_image(image) {
            return Err(TemplateError);
        }
        let mut mask = vec![0; MASK_BYTES];
        for (i, &v) in image.mask.iter().enumerate() {
            if v {
                mask[i / 8] |= 1 << (i % 8);
            }
        }
        let patch = Self {
            canvas_x: pose.x,
            canvas_y: pose.y,
            canvas_angle_deg: pose.angle_deg,
            ridges: image
                .pixels
                .iter()
                .map(|v| ((v / 3.).clamp(-1., 1.) * 127.).round() as i8)
                .collect(),
            contact_mask: mask,
            quality: image.quality,
        };
        patch.validate()?;
        Ok(patch)
    }
    pub fn pose(&self) -> CanvasPose {
        CanvasPose {
            x: self.canvas_x,
            y: self.canvas_y,
            angle_deg: self.canvas_angle_deg,
        }
    }
    fn validate(&self) -> Result<(), TemplateError> {
        if self.ridges.len() != PIXELS
            || self.contact_mask.len() != MASK_BYTES
            || self.ridges.contains(&-128)
            || !self.pose().finite()
            || !valid_quality(self.quality)
        {
            return Err(TemplateError);
        }
        Ok(())
    }
    /// Reconstruct normalized ridges and doubled-angle structure tensor, then
    /// precompute half-resolution BLPOC. No raw intensities or external state needed.
    pub fn to_prepared_frame(&self) -> Result<PreparedFrame, TemplateError> {
        self.validate()?;
        let pixels: Vec<_> = self
            .ridges
            .iter()
            .map(|&v| v as f32 * (3. / 127.))
            .collect();
        let mask: Vec<_> = (0..PIXELS)
            .map(|i| self.contact_mask[i / 8] & (1 << (i % 8)) != 0)
            .collect();
        let orientation = normalized_orientation(&pixels, &mask, 150, 52);
        Ok(Matcher::new().prepare(RidgeImage {
            width: 150,
            height: 52,
            pixels,
            mask,
            orientation,
            quality: self.quality,
        }))
    }
}

pub struct FingerTemplate {
    patches: Vec<TemplatePatch>,
    prepared: Vec<PreparedFrame>,
}
impl FingerTemplate {
    pub fn new(patches: Vec<TemplatePatch>) -> Result<Self, TemplateError> {
        if patches.is_empty() || patches.len() > 32 || patches[0].pose() != CanvasPose::default() {
            return Err(TemplateError);
        }
        let prepared = patches
            .iter()
            .map(TemplatePatch::to_prepared_frame)
            .collect::<Result<_, _>>()?;
        Ok(Self { patches, prepared })
    }
    pub fn patches(&self) -> &[TemplatePatch] {
        &self.patches
    }
    pub fn verify(&self, probe: &RidgeImage, workers: usize) -> VerifyResult {
        verify_gallery(
            &self.prepared,
            &self
                .patches
                .iter()
                .map(TemplatePatch::pose)
                .collect::<Vec<_>>(),
            probe,
            workers,
        )
    }
    pub fn to_bytes(&self) -> Vec<u8> {
        let mut out = Vec::with_capacity(HEADER + PATCH_BYTES * self.patches.len() + 4);
        out.extend_from_slice(b"EPTPL001");
        for v in [1u16, 0, 150, 52, self.patches.len() as u16] {
            out.extend_from_slice(&v.to_le_bytes());
        }
        for p in &self.patches {
            for v in [
                p.canvas_x,
                p.canvas_y,
                p.canvas_angle_deg,
                p.quality.contact_fraction,
                p.quality.ridge_contrast,
                p.quality.coherence,
                p.quality.clarity,
            ] {
                out.extend_from_slice(&v.to_le_bytes());
            }
            out.extend(p.ridges.iter().map(|&v| v as u8));
            out.extend_from_slice(&p.contact_mask);
        }
        out.extend_from_slice(&crc32(&out).to_le_bytes());
        out
    }
    pub fn from_bytes(data: &[u8]) -> Result<Self, TemplateError> {
        if data.len() < HEADER + 4 || data.len() > MAX_TEMPLATE_BYTES || &data[..8] != b"EPTPL001" {
            return Err(TemplateError);
        }
        let u16_at = |i| u16::from_le_bytes([data[i], data[i + 1]]);
        let count = u16_at(16) as usize;
        if u16_at(8) != 1
            || u16_at(10) != 0
            || u16_at(12) != 150
            || u16_at(14) != 52
            || !(1..=32).contains(&count)
            || data.len() != HEADER + count * PATCH_BYTES + 4
        {
            return Err(TemplateError);
        }
        let end = data.len() - 4;
        if crc32(&data[..end])
            != u32::from_le_bytes(data[end..].try_into().map_err(|_| TemplateError)?)
        {
            return Err(TemplateError);
        }
        let mut patches = Vec::with_capacity(count);
        for bytes in data[HEADER..end].as_chunks::<PATCH_BYTES>().0 {
            let mut v = [0.; 7];
            for (out, b) in v.iter_mut().zip(bytes[..28].as_chunks::<4>().0) {
                *out = f32::from_le_bytes(*b);
            }
            patches.push(TemplatePatch {
                canvas_x: v[0],
                canvas_y: v[1],
                canvas_angle_deg: v[2],
                ridges: bytes[28..28 + PIXELS].iter().map(|&b| b as i8).collect(),
                contact_mask: bytes[28 + PIXELS..].to_vec(),
                quality: Quality {
                    contact_fraction: v[3],
                    ridge_contrast: v[4],
                    coherence: v[5],
                    clarity: v[6],
                    stability: 0.,
                },
            });
        }
        Self::new(patches)
    }
}

#[cfg(test)]
mod decoder_regressions {
    use super::*;
    fn reseal(bytes: &mut [u8]) {
        let n = bytes.len() - 4;
        let crc = crc32(&bytes[..n]);
        bytes[n..].copy_from_slice(&crc.to_le_bytes());
    }
    #[test]
    fn valid_crc_does_not_bypass_semantic_bounds() {
        let image = crate::mosaic::tests::image(0., 0., 0., false);
        let patch = TemplatePatch::from_frame(&image, CanvasPose::default()).unwrap();
        assert!(FingerTemplate::new(Vec::new()).is_err());
        assert!(FingerTemplate::new(vec![patch.clone(); 33]).is_err());
        let bytes = FingerTemplate::new(vec![patch; 32]).unwrap().to_bytes();
        assert_eq!(
            FingerTemplate::from_bytes(&bytes).unwrap().patches().len(),
            32
        );
        for (offset, value) in [(8, 2u16), (10, 1), (12, 149), (14, 53), (16, 0), (16, 33)] {
            let mut bad = bytes.clone();
            bad[offset..offset + 2].copy_from_slice(&value.to_le_bytes());
            reseal(&mut bad);
            assert!(FingerTemplate::from_bytes(&bad).is_err());
        }
        for offset in [18, 22, 26, 30, 34, 38, 42] {
            let mut bad = bytes.clone();
            bad[offset..offset + 4].copy_from_slice(&f32::NEG_INFINITY.to_le_bytes());
            reseal(&mut bad);
            assert!(FingerTemplate::from_bytes(&bad).is_err());
        }
        let mut bad = bytes.clone();
        bad[18..22].copy_from_slice(&1f32.to_le_bytes());
        reseal(&mut bad);
        assert!(FingerTemplate::from_bytes(&bad).is_err());
        let mut bad = bytes;
        bad[HEADER + 28] = 128;
        reseal(&mut bad);
        assert!(FingerTemplate::from_bytes(&bad).is_err());
    }
    #[test]
    fn crc_valid_random_payloads_never_panic_and_quantizer_is_idempotent() {
        let image = crate::mosaic::tests::image(0., 0., 0., false);
        let patch = TemplatePatch::from_frame(&image, CanvasPose::default()).unwrap();
        let bytes = FingerTemplate::new(vec![patch]).unwrap().to_bytes();
        let mut seed = 71u32;
        for _ in 0..32 {
            let mut bad = bytes.clone();
            for byte in &mut bad[HEADER..HEADER + PATCH_BYTES] {
                seed = seed.wrapping_mul(1664525).wrapping_add(1013904223);
                *byte = (seed >> 24) as u8;
            }
            reseal(&mut bad);
            let _ = FingerTemplate::from_bytes(&bad);
        }
        let values: Vec<_> = (-127..=127).map(|i| i as f32 * (3. / 127.)).collect();
        assert_eq!(crate::preprocess::canonical_ridges(&values), values);
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn crc_vectors() {
        assert_eq!(crc32(b""), 0);
        assert_eq!(crc32(b"123456789"), 0xcbf43926);
    }
    #[test]
    fn roundtrip_and_hostile_bytes() {
        let image = crate::mosaic::tests::image(0., 0., 0., false);
        let p = TemplatePatch::from_frame(&image, CanvasPose::default()).unwrap();
        for (&a, &b) in image.pixels.iter().zip(&p.ridges) {
            assert!((a - b as f32 * 3. / 127.).abs() <= 3. / 254. + 1e-6);
        }
        let t = FingerTemplate::new(vec![p.clone(); 15]).unwrap();
        let bytes = t.to_bytes();
        assert_eq!(bytes.len(), 132067);
        assert_eq!(
            FingerTemplate::from_bytes(&bytes).unwrap().to_bytes(),
            bytes
        );
        for n in 0..bytes.len() {
            assert!(FingerTemplate::from_bytes(&bytes[..n]).is_err());
        }
        for i in [0, 8, 10, 12, 14, 16, 18, 22, 26, 30, bytes.len() - 1] {
            let mut bad = bytes.clone();
            bad[i] ^= 255;
            assert!(FingerTemplate::from_bytes(&bad).is_err());
        }
        for (offset, value) in [
            (8, 2u32),
            (12, 0),
            (16, 33),
            (18, f32::NAN.to_bits()),
            (22, f32::INFINITY.to_bits()),
            (30, f32::NAN.to_bits()),
        ] {
            let mut bad = bytes.clone();
            bad[offset..offset + 4].copy_from_slice(&value.to_le_bytes());
            let n = bad.len() - 4;
            let crc = crc32(&bad[..n]);
            bad[n..].copy_from_slice(&crc.to_le_bytes());
            assert!(FingerTemplate::from_bytes(&bad).is_err());
        }
        let mut bad = bytes.clone();
        bad.push(0);
        assert!(FingerTemplate::from_bytes(&bad).is_err());
        assert!(FingerTemplate::from_bytes(&vec![0; MAX_TEMPLATE_BYTES + 1]).is_err());
        let mut seed = 42u32;
        for n in 0..2048 {
            let data: Vec<_> = (0..n)
                .map(|_| {
                    seed = seed.wrapping_mul(1664525).wrapping_add(1013904223);
                    (seed >> 24) as u8
                })
                .collect();
            assert!(FingerTemplate::from_bytes(&data).is_err());
        }
    }
}
