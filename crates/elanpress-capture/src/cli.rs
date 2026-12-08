use std::path::{Component, Path, PathBuf};

pub const HELP: &str = "elanpress-capture — isolated ELAN 04f3:0c4d raw frame capture

USAGE:
  elanpress-capture probe [--calibrate | --no-calibrate] [--force-calibrate]
                          [--clear-frames N] [--allow-root]
  elanpress-capture collect --finger LABEL [--count N] [--duration-ms MS]
                            [--calibrate | --no-calibrate] [--force-calibrate]
                            [--out DIR] [--note TEXT] [--allow-root]
  elanpress-capture inspect DIR_OR_FILE

Defaults: no calibration, 3 probe frames, 15 presses, 800ms per press.
--force-calibrate implies --calibrate; cannot combine with --no-calibrate.
Output: private/raw-dataset/<YYYYMMDD-HHMMSS UTC>-<finger>.
Labels: 1–64 ASCII letters/digits, '-' or '_'. Relative output must be under
private/; workspace paths outside private/ and symlink paths are refused.
Files are private (0600), directories 0700. Existing sessions are never reused.
probe never writes images. inspect is offline and never prints raw pixels.
Do NOT run capture under sudo. Use the device-specific setfacl hint instead.
Ctrl-C stops USB capture and preserves saved presses plus session.json.
";

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Options {
    pub calibrate: bool,
    pub force: bool,
    pub allow_root: bool,
    pub clear_frames: u32,
    pub finger: String,
    pub count: u32,
    pub duration_ms: u32,
    pub out: Option<PathBuf>,
    pub note: String,
}
impl Default for Options {
    fn default() -> Self {
        Self {
            calibrate: false,
            force: false,
            allow_root: false,
            clear_frames: 3,
            finger: String::new(),
            count: 15,
            duration_ms: 800,
            out: None,
            note: String::new(),
        }
    }
}
#[derive(Debug, PartialEq, Eq)]
pub enum Command {
    Help,
    Probe(Options),
    Collect(Options),
    Inspect(PathBuf),
}

pub fn parse(args: impl IntoIterator<Item = String>) -> Result<Command, String> {
    let mut args = args.into_iter();
    let Some(sub) = args.next() else {
        return Ok(Command::Help);
    };
    if sub == "--help" || sub == "-h" {
        return Ok(Command::Help);
    }
    if sub == "inspect" {
        let path = args.next().ok_or("inspect requires DIR_OR_FILE")?;
        if path == "--help" || path == "-h" {
            return Ok(Command::Help);
        }
        if path.starts_with('-') || args.next().is_some() {
            return Err("inspect takes exactly one path".into());
        }
        return Ok(Command::Inspect(path.into()));
    }
    if sub != "probe" && sub != "collect" {
        return Err(format!("unknown subcommand: {sub}"));
    }
    let collect = sub == "collect";
    let mut options = Options::default();
    let mut calibration_flag = None;
    let mut seen = std::collections::HashSet::new();
    while let Some(flag) = args.next() {
        if flag == "--help" || flag == "-h" {
            return Ok(Command::Help);
        }
        if !seen.insert(flag.clone()) {
            return Err(format!("duplicate argument: {flag}"));
        }
        match flag.as_str() {
            "--calibrate" | "--no-calibrate" => {
                if calibration_flag.is_some() {
                    return Err("conflicting calibration flags".into());
                }
                calibration_flag = Some(flag == "--calibrate");
            }
            "--force-calibrate" => options.force = true,
            "--allow-root" => options.allow_root = true,
            "--clear-frames" if !collect => {
                options.clear_frames = number(&mut args, &flag, 0, 10000)?
            }
            "--finger" if collect => options.finger = value(&mut args, &flag)?,
            "--count" if collect => options.count = number(&mut args, &flag, 1, 10000)?,
            "--duration-ms" if collect => options.duration_ms = number(&mut args, &flag, 1, 60000)?,
            "--out" if collect => options.out = Some(value(&mut args, &flag)?.into()),
            "--note" if collect => options.note = value(&mut args, &flag)?,
            _ => return Err(format!("unknown argument for {sub}: {flag}")),
        }
    }
    if options.force && calibration_flag == Some(false) {
        return Err("--force-calibrate conflicts with --no-calibrate".into());
    }
    options.calibrate = calibration_flag.unwrap_or(false) || options.force;
    if collect && !valid_label(&options.finger) {
        return Err("--finger requires 1–64 ASCII letters/digits, '-' or '_'".into());
    }
    if options.note.len() > 65536 {
        return Err("--note exceeds 65536 UTF-8 bytes".into());
    }
    Ok(if collect {
        Command::Collect(options)
    } else {
        Command::Probe(options)
    })
}
fn value(args: &mut impl Iterator<Item = String>, flag: &str) -> Result<String, String> {
    let value = args
        .next()
        .ok_or_else(|| format!("missing value for {flag}"))?;
    if value.starts_with("--") {
        return Err(format!("missing value for {flag}"));
    }
    Ok(value)
}
fn number(
    args: &mut impl Iterator<Item = String>,
    flag: &str,
    min: u32,
    max: u32,
) -> Result<u32, String> {
    let n = value(args, flag)?
        .parse::<u32>()
        .map_err(|_| format!("invalid number for {flag}"))?;
    if !(min..=max).contains(&n) {
        return Err(format!("{flag} must be in {min}..={max}"));
    }
    Ok(n)
}
fn valid_label(label: &str) -> bool {
    !label.is_empty()
        && label.len() <= 64
        && label
            .bytes()
            .all(|b| b.is_ascii_alphanumeric() || b == b'-' || b == b'_')
}

pub fn root_guard(euid: u32, allow_root: bool) -> Result<(), String> {
    if euid == 0 && !allow_root {
        Err("refusing to capture as root; do not use sudo (override: --allow-root, strongly discouraged)".into())
    } else {
        Ok(())
    }
}

/// Reject traversal and symlinks before any directory creation or USB access.
/// Relative paths are anchored at the workspace root, not an arbitrary subdirectory.
pub fn safe_output(path: &Path, workspace: &Path) -> Result<PathBuf, String> {
    if path.as_os_str().is_empty() || path.components().any(|c| matches!(c, Component::ParentDir)) {
        return Err("empty paths and '..' traversal are forbidden".into());
    }
    let clean: PathBuf = path
        .components()
        .filter(|c| !matches!(c, Component::CurDir))
        .collect();
    if !clean.is_absolute() && !clean.starts_with("private") {
        return Err("relative output must be inside private/".into());
    }
    let absolute = if clean.is_absolute() {
        clean
    } else {
        workspace.join(clean)
    };
    if absolute.starts_with(workspace) && !absolute.starts_with(workspace.join("private")) {
        return Err("refusing workspace output outside private/".into());
    }
    let mut prefix = PathBuf::new();
    for component in absolute.components() {
        prefix.push(component);
        match std::fs::symlink_metadata(&prefix) {
            Ok(meta) if meta.file_type().is_symlink() => {
                return Err("symlink output paths are forbidden".into());
            }
            Ok(_) => (),
            Err(e) if e.kind() == std::io::ErrorKind::NotFound => (),
            Err(e) => return Err(e.to_string()),
        }
    }
    Ok(absolute)
}

/// UTC civil date conversion, no locale, subprocess or time crate required.
pub fn timestamp_name(unix_secs: u64) -> String {
    let days = (unix_secs / 86400) as i64 + 719468;
    let era = days / 146097;
    let doe = days - era * 146097;
    let yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    let mut year = yoe + era * 400;
    let doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    let mp = (5 * doy + 2) / 153;
    let day = doy - (153 * mp + 2) / 5 + 1;
    let month = mp + if mp < 10 { 3 } else { -9 };
    year += i64::from(month <= 2);
    let second = unix_secs % 86400;
    format!(
        "{year:04}{month:02}{day:02}-{:02}{:02}{:02}",
        second / 3600,
        second / 60 % 60,
        second % 60
    )
}

#[cfg(test)]
mod tests {
    use super::*;
    fn p(args: &[&str]) -> Result<Command, String> {
        parse(args.iter().map(|s| s.to_string()))
    }
    #[test]
    fn defaults_and_flags() {
        assert_eq!(p(&[]).unwrap(), Command::Help);
        assert_eq!(p(&["probe"]).unwrap(), Command::Probe(Options::default()));
        let Command::Collect(o) =
            p(&["collect", "--finger", "left-thumb", "--force-calibrate"]).unwrap()
        else {
            panic!()
        };
        assert!(o.calibrate && o.force);
        assert_eq!((o.count, o.duration_ms), (15, 800));
        assert_eq!(
            p(&["inspect", "private/test"]).unwrap(),
            Command::Inspect("private/test".into())
        );
        let Command::Collect(o) = p(&[
            "collect",
            "--finger",
            "thumb",
            "--count",
            "2",
            "--duration-ms",
            "10",
            "--out",
            "private/x",
            "--note",
            "hello",
            "--allow-root",
        ])
        .unwrap() else {
            panic!()
        };
        assert_eq!((o.count, o.duration_ms), (2, 10));
        assert!(o.allow_root);
        assert_eq!(o.note, "hello");
    }
    #[test]
    fn invalid_args() {
        for args in [
            vec!["bad"],
            vec!["collect"],
            vec!["probe", "--count", "2"],
            vec!["inspect"],
            vec!["inspect", "x", "y"],
            vec!["probe", "--calibrate", "--no-calibrate"],
            vec!["probe", "--no-calibrate", "--force-calibrate"],
            vec!["probe", "--clear-frames", "x"],
            vec!["collect", "--finger", "../x"],
            vec!["collect", "--finger", "x", "--count", "0"],
            vec!["collect", "--finger", "x", "--duration-ms", "0"],
            vec!["probe", "--clear-frames"],
            vec!["probe", "--calibrate", "--calibrate"],
        ] {
            assert!(p(&args).is_err(), "{args:?}");
        }
    }
    #[test]
    fn paths_root_and_dates() {
        let workspace = Path::new("/nonexistent-elan-workspace");
        for path in [
            "crates/x",
            "docs",
            "src/x",
            "tests/x",
            "private/../docs",
            "../private/x",
            "/nonexistent-elan-workspace/docs",
            "",
            ".",
        ] {
            assert!(safe_output(Path::new(path), workspace).is_err(), "{path}");
        }
        assert_eq!(
            safe_output(Path::new("./private/raw/test"), workspace).unwrap(),
            workspace.join("private/raw/test")
        );
        assert!(safe_output(Path::new("/nonexistent-external-private/test"), workspace).is_ok());
        assert!(root_guard(0, false).is_err());
        assert!(root_guard(0, true).is_ok());
        assert!(root_guard(1000, false).is_ok());
        assert_eq!(timestamp_name(0), "19700101-000000");
        assert_eq!(timestamp_name(1709251199), "20240229-235959");
    }
    #[test]
    fn refuses_symlink_escapes() {
        let root = std::env::temp_dir().join(format!("elan-cli-path-{}", std::process::id()));
        std::fs::create_dir(&root).unwrap();
        std::os::unix::fs::symlink(std::env::temp_dir(), root.join("private")).unwrap();
        assert!(safe_output(Path::new("private/escaped"), &root).is_err());
        std::fs::remove_dir_all(root).unwrap();
    }
}
