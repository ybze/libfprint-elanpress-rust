mod cli;
mod protocol;
mod session;
mod usb;

use std::ffi::c_int;
use std::io::Write;
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicBool, Ordering};
use std::time::{SystemTime, UNIX_EPOCH};

use elanpress_core::dataset::{
    PressMetadata, PressRecord, analyze_press, ensure_private_dir, read_press_file,
    write_press_file, write_private_file,
};
use elanpress_core::{DEFAULT_TOUCH_MIN_COVERAGE, DEFAULT_TOUCH_PIXEL_DELTA};

use cli::{Command, Options};
use protocol::{ElanTransport, Sensor};
use session::{Clock, LiveClock};
use usb::{LibusbContext, UsbError};

type Result<T> = std::result::Result<T, Box<dyn std::error::Error>>;
static INTERRUPTED: AtomicBool = AtomicBool::new(false);
fn interrupted() -> bool {
    INTERRUPTED.load(Ordering::Relaxed)
}
extern "C" fn on_sigint(_: c_int) {
    INTERRUPTED.store(true, Ordering::Relaxed);
}
unsafe extern "C" {
    fn geteuid() -> u32;
    // Linux/POSIX signal handler address; SIG_ERR is (void (*)(int))-1.
    fn signal(sig: c_int, handler: usize) -> usize;
    fn umask(mask: u32) -> u32;
}
fn install_handler() -> Result<()> {
    // SAFETY: SIGINT=2 on supported Linux targets; handler only writes a lock-free atomic.
    if unsafe { signal(2, on_sigint as *const () as usize) } == usize::MAX {
        return Err(std::io::Error::last_os_error().into());
    }
    Ok(())
}
fn unix_secs() -> u64 {
    SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .unwrap_or_default()
        .as_secs()
}

fn main() {
    if let Err(error) = run() {
        if matches!(
            error.downcast_ref::<UsbError>(),
            Some(UsbError::Interrupted)
        ) {
            return;
        }
        eprintln!("error: {error}");
        std::process::exit(1);
    }
}
fn run() -> Result<()> {
    let command = cli::parse(std::env::args().skip(1))?;
    match command {
        Command::Help => print!("{}", cli::HELP),
        Command::Inspect(path) => inspect(&path)?,
        Command::Probe(options) | Command::Collect(options) => {
            // SAFETY: geteuid has no preconditions or side effects.
            cli::root_guard(unsafe { geteuid() }, options.allow_root)?;
            if options.allow_root {
                eprintln!(
                    "WARNING: --allow-root is strongly discouraged; do not use sudo for capture."
                );
            }
            install_handler()?;
            // SAFETY: process-wide privacy policy set before any data files are created.
            unsafe { umask(0o077) };
            if options.finger.is_empty() {
                probe(&options)?;
            } else {
                collect(&options)?;
            }
        }
    }
    Ok(())
}

fn print_preparation(meta: &PressMetadata) {
    println!(
        "FW={:04x} {}x{} calibration={} bg_mean={}->{} calib_mean={}->{} attempts={} elapsed={}ms",
        meta.fw_version,
        meta.width,
        meta.height,
        meta.did_calibrate,
        meta.bg_mean_before,
        meta.bg_mean_after,
        meta.calib_mean_before,
        meta.calib_mean_after,
        meta.calib_attempts,
        meta.calib_elapsed_ms
    );
}
fn probe(options: &Options) -> Result<()> {
    let context = LibusbContext::new()?;
    let mut sensor = Sensor::open(context.open_elan()?)?;
    println!("Keep the sensor clear for background capture.");
    let (background, meta) = sensor.prepare(options.calibrate, options.force)?;
    print_preparation(&meta);
    let mut clock = LiveClock::new();
    for i in 0..options.clear_frames {
        if interrupted() {
            break;
        }
        let frame = sensor.capture()?;
        let stats = session::stats(&frame, &background);
        println!(
            "clear[{}] mean_delta={:.1} coverage={:.1}% has_touch={}",
            i + 1,
            stats.mean_delta,
            stats.coverage * 100.0,
            stats.has_touch
        );
        clock.idle();
    }
    sensor.stop()?;
    Ok(())
}

fn workspace_root() -> Result<PathBuf> {
    let cwd = std::env::current_dir()?.canonicalize()?;
    Ok(cwd
        .ancestors()
        .find(|p| p.join(".git").exists())
        .unwrap_or(&cwd)
        .to_path_buf())
}
fn new_session_dir(path: &Path) -> Result<()> {
    use std::os::unix::fs::{DirBuilderExt, PermissionsExt};
    let parent = path.parent().ok_or("output directory has no parent")?;
    if !parent.exists() {
        ensure_private_dir(parent)?;
    }
    // Atomic exclusive creation refuses existing sessions instead of clobbering presses.
    std::fs::DirBuilder::new().mode(0o700).create(path)?;
    std::fs::set_permissions(path, std::fs::Permissions::from_mode(0o700))?;
    Ok(())
}
fn collect(options: &Options) -> Result<()> {
    let started = unix_secs();
    let default = PathBuf::from(format!(
        "private/raw-dataset/{}-{}",
        cli::timestamp_name(started),
        options.finger
    ));
    let out = cli::safe_output(
        options.out.as_deref().unwrap_or(&default),
        &workspace_root()?,
    )?;
    new_session_dir(&out)?;
    let mut saved = Vec::new();
    write_manifest(&out, options, started, &saved, "starting", None)?;
    let result = (|| -> Result<()> {
        let context = LibusbContext::new()?;
        let mut sensor = Sensor::open(context.open_elan()?)?;
        println!(
            "Keep the sensor clear for background capture. Output: {}",
            out.display()
        );
        std::io::stdout().flush()?;
        let (mut background, meta) = sensor.prepare(options.calibrate, options.force)?;
        print_preparation(&meta);
        let result = collect_loop(
            &mut sensor,
            options,
            &out,
            &mut background,
            &meta,
            started,
            &mut saved,
        );
        let stop = sensor.stop();
        result?;
        stop?;
        Ok(())
    })();
    let status = if interrupted() {
        "interrupted"
    } else if result.is_ok() {
        "complete"
    } else {
        "error"
    };
    let error = result.as_ref().err().map(|e| e.to_string());
    write_manifest(&out, options, started, &saved, status, error.as_deref())?;
    println!(
        "Saved {}/{} presses in {} ({status})",
        saved.len(),
        options.count,
        out.display()
    );
    std::io::stdout().flush()?;
    result
}

fn collect_loop<T: ElanTransport>(
    sensor: &mut Sensor<T>,
    options: &Options,
    out: &Path,
    background: &mut Vec<u16>,
    meta: &PressMetadata,
    started: u64,
    saved: &mut Vec<String>,
) -> Result<()> {
    let mut clock = LiveClock::new();
    for press_index in 1..=options.count {
        if sensor.is_interrupted() {
            break;
        }
        println!(
            "[{press_index}/{}] Place {} on sensor...",
            options.count, options.finger
        );
        std::io::stdout().flush()?;
        let Some(trigger) = session::wait_trigger(sensor, &mut clock, background)? else {
            break;
        };
        let timestamp = unix_secs();
        let (frames, error) =
            session::capture_press(sensor, &clock, background, trigger, options.duration_ms);
        let mut metadata = meta.clone();
        metadata.press_index = press_index;
        metadata.unix_timestamp_secs = timestamp;
        metadata.finger_label = options.finger.clone();
        metadata.note = options.note.clone();
        let record = PressRecord {
            meta: metadata,
            background: background.clone(),
            frames,
        };
        let name = format!("press-{press_index:03}.eprec");
        write_press_file(&out.join(&name), &record)?;
        saved.push(name);
        write_manifest(out, options, started, saved, "collecting", None)?;
        let analysis = analyze_press(
            &record,
            DEFAULT_TOUCH_PIXEL_DELTA,
            DEFAULT_TOUCH_MIN_COVERAGE,
        )?;
        println!(
            "frames={} duration={}ms peak_cov={:.1}% steady_at={}ms",
            analysis.frame_count,
            analysis.duration_ms,
            analysis.peak_coverage * 100.0,
            optional_time(analysis.steady_at_ms)
        );
        std::io::stdout().flush()?;
        if let Some(error) = error {
            return Err(error.into());
        }
        if sensor.is_interrupted() {
            break;
        }
        println!("Lift finger; waiting for 10 consecutive clear frames...");
        std::io::stdout().flush()?;
        session::wait_lift(sensor, &mut clock, background)?;
    }
    Ok(())
}

fn optional_time(t: Option<u32>) -> String {
    t.map_or_else(|| "-".into(), |t| t.to_string())
}
fn json_string(text: &str) -> String {
    use std::fmt::Write;
    let mut out = String::from("\"");
    for c in text.chars() {
        match c {
            '"' => out.push_str("\\\""),
            '\\' => out.push_str("\\\\"),
            '\n' => out.push_str("\\n"),
            '\r' => out.push_str("\\r"),
            '\t' => out.push_str("\\t"),
            c if c < '\u{20}' => {
                write!(out, "\\u{:04x}", c as u32).unwrap();
            }
            c => out.push(c),
        }
    }
    out.push('"');
    out
}
fn write_manifest(
    out: &Path,
    options: &Options,
    started: u64,
    saved: &[String],
    status: &str,
    error: Option<&str>,
) -> Result<()> {
    let files = saved
        .iter()
        .map(|s| json_string(s))
        .collect::<Vec<_>>()
        .join(", ");
    let json = format!(
        "{{\n  \"format\": \"EPREC001\",\n  \"version\": 1,\n  \"started_unix_secs\": {started},\n  \"finger_label\": {},\n  \"note\": {},\n  \"calibrate_requested\": {},\n  \"force_calibrate\": {},\n  \"requested_count\": {},\n  \"duration_ms\": {},\n  \"saved_count\": {},\n  \"presses\": [{files}],\n  \"status\": {},\n  \"error\": {}\n}}\n",
        json_string(&options.finger),
        json_string(&options.note),
        options.calibrate,
        options.force,
        options.count,
        options.duration_ms,
        saved.len(),
        json_string(status),
        error.map_or_else(|| "null".into(), json_string)
    );
    write_private_file(&out.join("session.json"), json.as_bytes())?;
    Ok(())
}

fn inspect(path: &Path) -> Result<()> {
    let files = if path.is_dir() {
        let mut files = Vec::new();
        for entry in std::fs::read_dir(path)? {
            let entry = entry?;
            if entry.file_type()?.is_file()
                && entry.path().extension().is_some_and(|e| e == "eprec")
            {
                files.push(entry.path());
            }
        }
        files.sort();
        files
    } else {
        vec![path.to_path_buf()]
    };
    if files.is_empty() {
        return Err("no .eprec files found".into());
    }
    println!(
        "press finger calibrated bg_mean calib_mean frames duration_ms fps peak_cov steady_at_ms min_steady_diff"
    );
    for file in files {
        let r = read_press_file(&file).map_err(|e| format!("{}: {e}", file.display()))?;
        let a = analyze_press(&r, DEFAULT_TOUCH_PIXEL_DELTA, DEFAULT_TOUCH_MIN_COVERAGE)?;
        println!(
            "{} {} {} {} {} {} {} {:.1} {:.1}% {} {}",
            r.meta.press_index,
            json_string(&r.meta.finger_label),
            r.meta.did_calibrate,
            protocol::mean(&r.background),
            r.meta.calib_mean_after,
            a.frame_count,
            a.duration_ms,
            a.effective_fps,
            a.peak_coverage * 100.0,
            optional_time(a.steady_at_ms),
            a.min_steady_diff
                .map_or_else(|| "-".into(), |v| format!("{v:.1}"))
        );
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn mocked_collection_preserves_completed_and_interrupted_presses() {
        use protocol::tests::Mock;
        struct CancelAfter {
            inner: Mock,
            remaining: usize,
            cancelled: bool,
        }
        impl ElanTransport for CancelAfter {
            fn bulk(&mut self, endpoint: u8, bytes: &mut [u8], timeout: u32) -> usb::Result<usize> {
                let result = self.inner.bulk(endpoint, bytes, timeout);
                if endpoint == 0x82 {
                    self.remaining -= 1;
                    if self.remaining == 0 {
                        self.cancelled = true;
                    }
                }
                result
            }
            fn interrupted(&self) -> bool {
                self.cancelled
            }
        }
        let mock = Mock::default();
        mock.initial();
        mock.prepare(1000, [3, 235]);
        mock.active_background(1000);
        mock.frame(3000);
        for _ in 0..13 {
            mock.frame(1000);
        } // three lift frames + ten release debounce frames
        mock.frame(3000);
        mock.frame(3050); // Ctrl-C during the second press
        mock.command([0, 0x0b], 5000);
        let source = CancelAfter {
            inner: mock.clone(),
            remaining: 18,
            cancelled: false,
        };
        let mut sensor = Sensor::open(source).unwrap();
        let (mut bg, meta) = sensor.prepare(false, false).unwrap();
        let options = Options {
            finger: "synthetic".into(),
            count: 3,
            duration_ms: 10000,
            ..Default::default()
        };
        let dir = std::env::temp_dir().join(format!("elan-mock-collect-{}", std::process::id()));
        new_session_dir(&dir).unwrap();
        let mut saved = Vec::new();
        collect_loop(&mut sensor, &options, &dir, &mut bg, &meta, 0, &mut saved).unwrap();
        sensor.stop().unwrap();
        drop(sensor);
        mock.done();
        assert_eq!(saved, ["press-001.eprec", "press-002.eprec"]);
        let first = read_press_file(&dir.join(&saved[0])).unwrap();
        let second = read_press_file(&dir.join(&saved[1])).unwrap();
        assert_eq!(first.frames.len(), 4);
        assert_eq!(second.frames.len(), 2);
        assert_eq!(second.frames[0].timestamp_ms, 0);
        assert_eq!(second.meta.press_index, 2);
        write_manifest(&dir, &options, 0, &saved, "interrupted", None).unwrap();
        assert!(
            std::fs::read_to_string(dir.join("session.json"))
                .unwrap()
                .contains("\"saved_count\": 2")
        );
        std::fs::remove_dir_all(dir).unwrap();
    }
    #[test]
    fn json_escaping() {
        assert_eq!(
            json_string("\"\\\n\r\t\0汉"),
            "\"\\\"\\\\\\n\\r\\t\\u0000汉\""
        );
    }
    #[test]
    fn manifest_privacy_and_no_session_reuse() {
        use std::os::unix::fs::PermissionsExt;
        let dir = std::env::temp_dir().join(format!("elan-session-test-{}", std::process::id()));
        new_session_dir(&dir).unwrap();
        assert!(new_session_dir(&dir).is_err());
        write_manifest(
            &dir,
            &Options::default(),
            0,
            &["press-001.eprec".into()],
            "interrupted",
            None,
        )
        .unwrap();
        let file = dir.join("session.json");
        assert_eq!(
            std::fs::metadata(&file).unwrap().permissions().mode() & 0o777,
            0o600
        );
        assert!(
            std::fs::read_to_string(file)
                .unwrap()
                .contains("\"saved_count\": 1")
        );
        std::fs::remove_dir_all(dir).unwrap();
    }
}
