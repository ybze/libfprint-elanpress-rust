//! Only offline commands run here. No test opens/enumerates a USB device.
use std::process::Command;

use elanpress_core::dataset::{PressMetadata, PressRecord, TimedFrame, write_press_file};

#[test]
fn help_inspect_and_malformed_input() {
    let binary = env!("CARGO_BIN_EXE_elanpress-capture");
    let help = Command::new(binary).arg("--help").output().unwrap();
    assert!(help.status.success());
    assert!(String::from_utf8_lossy(&help.stdout).contains("Do NOT run capture under sudo"));
    let dir = std::env::temp_dir().join(format!("elan-offline-cli-{}", std::process::id()));
    let path = dir.join("press-001.eprec");
    let record = PressRecord {
        meta: PressMetadata {
            width: 2,
            height: 1,
            finger_label: "synthetic".into(),
            press_index: 1,
            ..Default::default()
        },
        background: vec![1000; 2],
        frames: vec![
            TimedFrame {
                timestamp_ms: 0,
                pixels: vec![3000; 2],
            },
            TimedFrame {
                timestamp_ms: 10,
                pixels: vec![3010; 2],
            },
        ],
    };
    write_press_file(&path, &record).unwrap();
    for target in [&path, &dir] {
        let result = Command::new(binary)
            .arg("inspect")
            .arg(target)
            .output()
            .unwrap();
        assert!(result.status.success(), "{:?}", result.stderr);
        let text = String::from_utf8(result.stdout).unwrap();
        assert!(text.contains("min_steady_diff"));
        assert!(text.contains("synthetic"));
        assert!(!text.contains("3010"));
    }
    std::fs::write(&path, b"EPREC001").unwrap();
    let bad = Command::new(binary)
        .arg("inspect")
        .arg(&path)
        .output()
        .unwrap();
    assert!(!bad.status.success());
    assert!(String::from_utf8_lossy(&bad.stderr).contains("truncated input"));
    std::fs::remove_dir_all(dir).unwrap();
}
