//! Versioned, bounded raw press records. No USB or C ABI dependencies.
//!
//! EPREC001 v1: 8-byte magic, u16 version, metadata in declaration order
//! (bools are u8; strings are u32 byte length + UTF-8), u32 background pixel
//! count + LE u16 pixels, u32 frame count, then (u32 time, u32 pixel count,
//! LE u16 pixels) per frame. All integers are little-endian; no trailing bytes.

use std::fs::{self, OpenOptions};
use std::io::{Read, Write};
use std::path::Path;
use std::sync::atomic::{AtomicU64, Ordering};

use crate::{TouchStats, frame_mean_abs_diff, measure_touch};

const MAGIC: &[u8; 8] = b"EPREC001";
const VERSION: u16 = 1;
const MAX_BYTES: usize = 256 * 1024 * 1024;
const MAX_PIXELS: usize = 1024 * 1024;
const MAX_TEXT: usize = 64 * 1024;
const STEADY_DIFF: f32 = 120.0;

#[derive(Debug)]
pub enum DatasetError {
    Invalid(&'static str),
    Io(std::io::Error),
}

impl std::fmt::Display for DatasetError {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            Self::Invalid(reason) => write!(f, "invalid press dataset: {reason}"),
            Self::Io(e) => e.fmt(f),
        }
    }
}
impl std::error::Error for DatasetError {}
impl From<std::io::Error> for DatasetError {
    fn from(e: std::io::Error) -> Self {
        Self::Io(e)
    }
}

type Result<T> = std::result::Result<T, DatasetError>;

#[derive(Debug, Clone, PartialEq, Eq, Default)]
pub struct PressMetadata {
    pub width: u16,
    pub height: u16,
    pub fw_version: u16,
    pub calibrate_requested: bool,
    pub did_calibrate: bool,
    pub calib_mean_before: u16,
    pub bg_mean_before: u16,
    pub calib_mean_after: u16,
    pub bg_mean_after: u16,
    pub calib_attempts: u16,
    pub calib_elapsed_ms: u32,
    pub press_index: u32,
    pub unix_timestamp_secs: u64,
    pub finger_label: String,
    pub note: String,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct TimedFrame {
    pub timestamp_ms: u32,
    pub pixels: Vec<u16>,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct PressRecord {
    pub meta: PressMetadata,
    pub background: Vec<u16>,
    pub frames: Vec<TimedFrame>,
}

impl PressRecord {
    fn validate(&self) -> Result<()> {
        let n = usize::from(self.meta.width) * usize::from(self.meta.height);
        if n == 0 || n > MAX_PIXELS {
            return Err(DatasetError::Invalid("dimensions"));
        }
        for text in [&self.meta.finger_label, &self.meta.note] {
            if text.len() > MAX_TEXT {
                return Err(DatasetError::Invalid("text too long"));
            }
        }
        let frame_bytes = n * 2 + 8;
        if self.frames.len() > (MAX_BYTES - 2 * MAX_TEXT - 128) / frame_bytes {
            return Err(DatasetError::Invalid("too many frames"));
        }
        let check = |px: &[u16]| {
            if px.len() != n || px.iter().any(|&v| v > 0x3fff) {
                Err(DatasetError::Invalid("pixel count or non-14-bit pixel"))
            } else {
                Ok(())
            }
        };
        check(&self.background)?;
        let mut previous = 0;
        for frame in &self.frames {
            if frame.timestamp_ms < previous {
                return Err(DatasetError::Invalid("timestamps out of order"));
            }
            previous = frame.timestamp_ms;
            check(&frame.pixels)?;
        }
        Ok(())
    }

    pub fn encode(&self) -> Result<Vec<u8>> {
        self.validate()?;
        let mut out = Vec::new();
        out.extend_from_slice(MAGIC);
        out.extend_from_slice(&VERSION.to_le_bytes());
        let m = &self.meta;
        for v in [m.width, m.height, m.fw_version] {
            out.extend_from_slice(&v.to_le_bytes());
        }
        out.extend_from_slice(&[u8::from(m.calibrate_requested), u8::from(m.did_calibrate)]);
        for v in [
            m.calib_mean_before,
            m.bg_mean_before,
            m.calib_mean_after,
            m.bg_mean_after,
            m.calib_attempts,
        ] {
            out.extend_from_slice(&v.to_le_bytes());
        }
        out.extend_from_slice(&m.calib_elapsed_ms.to_le_bytes());
        out.extend_from_slice(&m.press_index.to_le_bytes());
        out.extend_from_slice(&m.unix_timestamp_secs.to_le_bytes());
        for text in [&m.finger_label, &m.note] {
            out.extend_from_slice(&(text.len() as u32).to_le_bytes());
            out.extend_from_slice(text.as_bytes());
        }
        put_pixels(&mut out, &self.background);
        out.extend_from_slice(&(self.frames.len() as u32).to_le_bytes());
        for frame in &self.frames {
            out.extend_from_slice(&frame.timestamp_ms.to_le_bytes());
            put_pixels(&mut out, &frame.pixels);
        }
        if out.len() > MAX_BYTES {
            return Err(DatasetError::Invalid("file too large"));
        }
        Ok(out)
    }

    pub fn decode(bytes: &[u8]) -> Result<Self> {
        if bytes.len() > MAX_BYTES {
            return Err(DatasetError::Invalid("file too large"));
        }
        let mut r = Reader(bytes);
        if r.take(8)? != MAGIC || r.u16()? != VERSION {
            return Err(DatasetError::Invalid("magic or version"));
        }
        let meta = PressMetadata {
            width: r.u16()?,
            height: r.u16()?,
            fw_version: r.u16()?,
            calibrate_requested: r.boolean()?,
            did_calibrate: r.boolean()?,
            calib_mean_before: r.u16()?,
            bg_mean_before: r.u16()?,
            calib_mean_after: r.u16()?,
            bg_mean_after: r.u16()?,
            calib_attempts: r.u16()?,
            calib_elapsed_ms: r.u32()?,
            press_index: r.u32()?,
            unix_timestamp_secs: u64::from_le_bytes(r.take(8)?.try_into().unwrap()),
            finger_label: r.text()?,
            note: r.text()?,
        };
        let n = usize::from(meta.width) * usize::from(meta.height);
        if n == 0 || n > MAX_PIXELS {
            return Err(DatasetError::Invalid("dimensions"));
        }
        let background = r.pixels(n)?;
        let count = r.u32()? as usize;
        if count > r.0.len() / (8 + n * 2) {
            return Err(DatasetError::Invalid("frame count exceeds input"));
        }
        let mut frames = Vec::with_capacity(count);
        for _ in 0..count {
            frames.push(TimedFrame {
                timestamp_ms: r.u32()?,
                pixels: r.pixels(n)?,
            });
        }
        if !r.0.is_empty() {
            return Err(DatasetError::Invalid("trailing bytes"));
        }
        let record = Self {
            meta,
            background,
            frames,
        };
        record.validate()?;
        Ok(record)
    }
}

fn put_pixels(out: &mut Vec<u8>, pixels: &[u16]) {
    out.extend_from_slice(&(pixels.len() as u32).to_le_bytes());
    for pixel in pixels {
        out.extend_from_slice(&pixel.to_le_bytes());
    }
}

struct Reader<'a>(&'a [u8]);
impl<'a> Reader<'a> {
    fn take(&mut self, n: usize) -> Result<&'a [u8]> {
        if n > self.0.len() {
            return Err(DatasetError::Invalid("truncated input"));
        }
        let (head, tail) = self.0.split_at(n);
        self.0 = tail;
        Ok(head)
    }
    fn u16(&mut self) -> Result<u16> {
        Ok(u16::from_le_bytes(self.take(2)?.try_into().unwrap()))
    }
    fn u32(&mut self) -> Result<u32> {
        Ok(u32::from_le_bytes(self.take(4)?.try_into().unwrap()))
    }
    fn boolean(&mut self) -> Result<bool> {
        match self.take(1)?[0] {
            0 => Ok(false),
            1 => Ok(true),
            _ => Err(DatasetError::Invalid("boolean")),
        }
    }
    fn text(&mut self) -> Result<String> {
        let n = self.u32()? as usize;
        if n > MAX_TEXT {
            return Err(DatasetError::Invalid("text too long"));
        }
        String::from_utf8(self.take(n)?.to_vec()).map_err(|_| DatasetError::Invalid("UTF-8"))
    }
    fn pixels(&mut self, expected: usize) -> Result<Vec<u16>> {
        if self.u32()? as usize != expected {
            return Err(DatasetError::Invalid("pixel count"));
        }
        Ok(self
            .take(expected * 2)?
            .as_chunks::<2>()
            .0
            .iter()
            .map(|p| u16::from_le_bytes(*p))
            .collect())
    }
}

/// Create missing directories privately; reject symlinks and an unsafe existing leaf.
/// Existing ancestors (e.g. /tmp) are not chmod'ed.
pub fn ensure_private_dir(path: &Path) -> Result<()> {
    use std::os::unix::fs::{DirBuilderExt, PermissionsExt};
    if path.as_os_str().is_empty() {
        return Ok(());
    }
    match fs::symlink_metadata(path) {
        Ok(meta) => {
            if !meta.is_dir() || meta.permissions().mode() & 0o777 != 0o700 {
                return Err(DatasetError::Invalid(
                    "output directory must be a real directory with mode 0700",
                ));
            }
        }
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => {
            if let Some(parent) = path.parent().filter(|p| !p.as_os_str().is_empty())
                && !parent.exists()
            {
                ensure_private_dir(parent)?;
            }
            match fs::DirBuilder::new().mode(0o700).create(path) {
                Ok(()) => (),
                Err(e) if e.kind() == std::io::ErrorKind::AlreadyExists => {
                    return ensure_private_dir(path);
                }
                Err(e) => return Err(e.into()),
            }
            // mode() is filtered by umask: enforce the exact promised mode.
            fs::set_permissions(path, fs::Permissions::from_mode(0o700))?;
        }
        Err(e) => return Err(e.into()),
    }
    Ok(())
}

/// Atomic same-directory replacement, never following an existing destination symlink.
/// New temporary files are create_new + 0600, and removed on failure.
pub fn write_private_file(path: &Path, bytes: &[u8]) -> Result<()> {
    use std::os::unix::fs::{OpenOptionsExt, PermissionsExt};
    static SERIAL: AtomicU64 = AtomicU64::new(0);
    let parent = path
        .parent()
        .filter(|p| !p.as_os_str().is_empty())
        .unwrap_or(Path::new("."));
    ensure_private_dir(parent)?;
    let (temp, mut file) = loop {
        let temp = parent.join(format!(
            ".eprec-{}-{}.tmp",
            std::process::id(),
            SERIAL.fetch_add(1, Ordering::Relaxed)
        ));
        match OpenOptions::new()
            .write(true)
            .create_new(true)
            .mode(0o600)
            .open(&temp)
        {
            Ok(file) => break (temp, file),
            Err(e) if e.kind() == std::io::ErrorKind::AlreadyExists => continue,
            Err(e) => return Err(e.into()),
        }
    };
    let result = (|| {
        file.set_permissions(fs::Permissions::from_mode(0o600))?;
        file.write_all(bytes)?;
        file.sync_all()?;
        fs::rename(&temp, path)?;
        fs::File::open(parent)?.sync_all()?;
        Ok(())
    })();
    if result.is_err() {
        let _ = fs::remove_file(temp);
    }
    result
}

pub fn write_press_file(path: &Path, record: &PressRecord) -> Result<()> {
    write_private_file(path, &record.encode()?)
}

pub fn read_press_file(path: &Path) -> Result<PressRecord> {
    let mut bytes = Vec::new();
    fs::File::open(path)?
        .take(MAX_BYTES as u64 + 1)
        .read_to_end(&mut bytes)?;
    PressRecord::decode(&bytes)
}

#[derive(Debug)]
pub struct FrameAnalysis {
    pub timestamp_ms: u32,
    pub touch: TouchStats,
    /// None for the first frame (background is not a preceding captured frame).
    pub frame_diff: Option<f32>,
}

#[derive(Debug)]
pub struct PressAnalysis {
    pub frames: Vec<FrameAnalysis>,
    pub peak_coverage: f32,
    pub steady_at_ms: Option<u32>,
    pub min_steady_diff: Option<f32>,
    pub duration_ms: u32,
    pub frame_count: usize,
    pub effective_fps: f32,
}

/// Steady onset is the first consecutive touched pair with mean abs diff <= 120.
/// FPS counts intervals, not frames; duplicate millisecond timestamps are legal.
pub fn analyze_press(
    record: &PressRecord,
    pixel_delta_threshold: u16,
    min_coverage: f32,
) -> Result<PressAnalysis> {
    record.validate()?;
    if !min_coverage.is_finite() || !(0.0..=1.0).contains(&min_coverage) {
        return Err(DatasetError::Invalid("coverage threshold"));
    }
    let mut result = PressAnalysis {
        frames: Vec::new(),
        peak_coverage: 0.0,
        steady_at_ms: None,
        min_steady_diff: None,
        duration_ms: 0,
        frame_count: record.frames.len(),
        effective_fps: 0.0,
    };
    let mut previous_touch = false;
    for (i, frame) in record.frames.iter().enumerate() {
        let touch = measure_touch(
            &frame.pixels,
            &record.background,
            pixel_delta_threshold,
            min_coverage,
        )
        .unwrap();
        let diff = i
            .checked_sub(1)
            .and_then(|p| frame_mean_abs_diff(&frame.pixels, &record.frames[p].pixels));
        result.peak_coverage = result.peak_coverage.max(touch.coverage);
        if touch.has_touch
            && previous_touch
            && let Some(d) = diff.filter(|&d| d <= STEADY_DIFF)
        {
            result.steady_at_ms.get_or_insert(frame.timestamp_ms);
            result.min_steady_diff = Some(result.min_steady_diff.map_or(d, |v| v.min(d)));
        }
        previous_touch = touch.has_touch;
        result.frames.push(FrameAnalysis {
            timestamp_ms: frame.timestamp_ms,
            touch,
            frame_diff: diff,
        });
    }
    if let (Some(first), Some(last)) = (record.frames.first(), record.frames.last()) {
        result.duration_ms = last.timestamp_ms - first.timestamp_ms;
        if result.duration_ms > 0 {
            result.effective_fps =
                (record.frames.len() - 1) as f32 * 1000.0 / result.duration_ms as f32;
        }
    }
    Ok(result)
}

#[cfg(test)]
mod tests {
    use super::*;
    fn sample() -> PressRecord {
        PressRecord {
            meta: PressMetadata {
                width: 2,
                height: 1,
                fw_version: 0x187,
                finger_label: "左 thumb".into(),
                note: "a\n\"note".into(),
                calibrate_requested: true,
                did_calibrate: true,
                calib_mean_before: 0x1234,
                bg_mean_before: 0x2345,
                calib_mean_after: 0x3456,
                bg_mean_after: 0x3210,
                calib_attempts: 100,
                calib_elapsed_ms: 5012,
                press_index: 15,
                unix_timestamp_secs: 1709251199,
            },
            background: vec![1000; 2],
            frames: [3000, 4000, 4050, 4060, 1000]
                .into_iter()
                .enumerate()
                .map(|(i, px)| TimedFrame {
                    timestamp_ms: i as u32 * 10,
                    pixels: vec![px; 2],
                })
                .collect(),
        }
    }
    #[test]
    fn roundtrip_and_every_truncation() {
        let original = sample();
        let bytes = original.encode().unwrap();
        assert_eq!(&bytes[..10], b"EPREC001\x01\x00");
        assert_eq!(PressRecord::decode(&bytes).unwrap(), original);
        for end in 0..bytes.len() {
            assert!(PressRecord::decode(&bytes[..end]).is_err(), "end={end}");
        }
        let mut extra = bytes.clone();
        extra.push(0);
        assert!(PressRecord::decode(&extra).is_err());
        for index in [0, 8, 16, 17] {
            let mut bad = bytes.clone();
            bad[index] = 255;
            assert!(PressRecord::decode(&bad).is_err());
        }
        let mut bad = bytes;
        bad[44..48].copy_from_slice(&u32::MAX.to_le_bytes());
        assert!(PressRecord::decode(&bad).is_err());
    }
    #[test]
    fn invalid_record_and_untrusted_lengths() {
        let mut r = sample();
        r.frames[0].pixels[0] = 0x4000;
        assert!(r.encode().is_err());
        r = sample();
        r.frames[2].timestamp_ms = 0;
        assert!(r.encode().is_err());
        r = sample();
        r.background.pop();
        assert!(r.encode().is_err());
        r = sample();
        r.meta.width = 0;
        assert!(r.encode().is_err());
        let bytes = sample().encode().unwrap();
        // metadata text length, background count, and frame count, without large allocations.
        let text_end = 48 + sample().meta.finger_label.len() + 4 + sample().meta.note.len();
        for (offset, value) in [(48, 0xff), (text_end + 5, 0x40)] {
            let mut bad = bytes.clone();
            bad[offset] = value;
            assert!(PressRecord::decode(&bad).is_err()); // invalid UTF-8 / non-14-bit pixel
        }
        for offset in [44, text_end, text_end + 8] {
            let mut bad = bytes.clone();
            bad[offset..offset + 4].copy_from_slice(&u32::MAX.to_le_bytes());
            assert!(PressRecord::decode(&bad).is_err());
        }
    }
    #[test]
    fn sequence_steady_detection() {
        let a = analyze_press(&sample(), 1200, 0.12).unwrap();
        assert_eq!(a.steady_at_ms, Some(20));
        assert_eq!(a.min_steady_diff, Some(10.0));
        assert_eq!(a.frames[0].frame_diff, None);
        assert_eq!(a.frames[1].frame_diff, Some(1000.0));
        assert_eq!(a.peak_coverage, 1.0);
        assert_eq!(a.duration_ms, 40);
        assert_eq!(a.effective_fps, 100.0);
        let mut r = sample();
        r.frames.iter_mut().for_each(|f| f.pixels.fill(1000));
        assert_eq!(analyze_press(&r, 1200, 0.12).unwrap().steady_at_ms, None);
        r.frames.clear();
        assert_eq!(analyze_press(&r, 1200, 0.12).unwrap().effective_fps, 0.0);
        assert!(analyze_press(&r, 1200, f32::NAN).is_err());
    }
    #[test]
    fn private_atomic_files() {
        use std::os::unix::fs::PermissionsExt;
        let root = std::env::temp_dir().join(format!("elan-dataset-test-{}", std::process::id()));
        let dir = root.join("nested");
        let file = dir.join("test.eprec");
        write_press_file(&file, &sample()).unwrap();
        for d in [&root, &dir] {
            assert_eq!(fs::metadata(d).unwrap().permissions().mode() & 0o777, 0o700);
        }
        assert_eq!(
            fs::metadata(&file).unwrap().permissions().mode() & 0o777,
            0o600
        );
        assert_eq!(read_press_file(&file).unwrap(), sample());
        fs::set_permissions(&file, fs::Permissions::from_mode(0o644)).unwrap();
        write_press_file(&file, &sample()).unwrap();
        assert_eq!(
            fs::metadata(&file).unwrap().permissions().mode() & 0o777,
            0o600
        );
        fs::set_permissions(&dir, fs::Permissions::from_mode(0o755)).unwrap();
        assert!(write_press_file(&file, &sample()).is_err());
        fs::remove_dir_all(root).unwrap();
    }
}
