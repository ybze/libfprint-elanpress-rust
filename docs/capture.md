# M1: isolated raw press capture

`elanpress-capture` uses only Rust `std`, the local `elanpress-core` crate and
system/Nix `libusb-1.0`. No libfprint, fprintd, PAM, kernel-driver detachment,
USB reset, or authentication changes. `inspect` never initializes libusb.

## Usage (hardware commands require explicit user participation)

Build and inspect help offline:

```sh
nix develop --command cargo build --workspace --offline
nix develop --command cargo run --offline -p elanpress-capture -- --help
nix develop --command cargo run --offline -p elanpress-capture -- inspect private/raw-dataset/SESSION
```

The following commands **access the sensor**; run them only with explicit user
participation. Keep the sensor clear at startup for background measurement.

```sh
# Read-only-to-disk probe: no fingerprint images saved
nix develop --command cargo run --offline -p elanpress-capture -- probe --calibrate
# Force calibration polling (already-calibrated sensors may stay idle)
nix develop --command cargo run --offline -p elanpress-capture -- probe --force-calibrate
# Fifteen 0–800ms presses, saved immediately after each press
nix develop --command cargo run --offline -p elanpress-capture -- collect --finger left-thumb --calibrate
```

Calibration defaults to **off** so calibrated/non-calibrated sessions can be
compared explicitly. `--force-calibrate` implies `--calibrate` and conflicts
with `--no-calibrate`. Preparation reads the initial background (`00 09`) and
calibration mean (`40 24`) **before LED enablement**, matching `elan.c`.
`--calibrate` polls only when these means differ by **more than 500**;
`--force-calibrate` always polls (`40 23`). Success requires `01` (busy) then
`03` (ok), within **100 total polls**, with 50ms between polls. Initial `03`
is ignored past the documented 100ms firmware quirk: only a forced attempt
with initial delta <=500 may finish without busy at poll **6** (~250ms) or
later, reporting `did_calibrate=false`. Larger deltas keep waiting for busy.
Unexpected statuses include the byte in hex; exhaustion reports attempts,
`saw_busy`, and the last status in hex.

After a completed busy -> ok cycle, preparation re-reads both means before
turning the LED on (`40 31`). If calibration was skipped or stayed idle,
before/after means are unchanged. It then captures a **fresh LED-on background**
for touch detection, so background and live frames have identical LED state.
The recorded before/after means describe pre-LED calibration, not that active
background. `stop` is attempted on success, errors, Ctrl-C, and Drop after LED
enablement (including a partial LED command). Transfers already in flight can
delay Ctrl-C cleanup until their USB timeout. Only the expected FW `0187`,
`150x52` sensor is accepted after dimension parsing.

Do not run under sudo. If access is denied, the error identifies the exact node:

```sh
sudo setfacl -m u:$USER:rw /dev/bus/usb/BBB/AAA
```

`--allow-root` is an explicit, strongly discouraged override for hardware
commands. `probe --clear-frames N` defaults to 3 and prints touch statistics.
`collect` supports `--count`, `--duration-ms`, `--out`, `--note`. Labels contain
1–64 ASCII letters/digits, `-` or `_` (safe for paths and prompts).
All interactive `collect` prompts and per-press summaries flush stdout
immediately, including when piped or run via `nix develop --command`.

## Privacy and session behavior

- Default output is `private/raw-dataset/YYYYMMDD-HHMMSS-LABEL` (**UTC**).
  Relative paths are workspace-root-relative and must be under `private/`.
  Workspace destinations outside `private/`, `..` traversal, and symlinks in
  output paths are refused. Absolute external paths are allowed for an explicitly
  chosen private storage location; keep those paths out of other repositories.
- Session directories are created exclusively, mode `0700`; an existing session
  is never reused. Missing parents are created `0700`. Existing dataset parent
  directories used for writes must be `0700`; unsafe permissions are rejected,
  not silently changed. Process umask is `077` for hardware commands.
- Each `.eprec` and `session.json` is written via a new `0600` temporary file in
  the same directory, synced and renamed atomically. Replacements remain `0600`.
- The triggering frame is retained at `t=0`. Subsequent frames are captured
  without intentional sleeps, until the requested duration or three consecutive
  clear frames. Timestamps describe completion of each transfer, in milliseconds
  since trigger detection; the final transfer can overshoot the duration.
- Idle polling sleeps 5ms. Background refresh requires 50 consecutive clear
  frames with lower mean. Release requires 10 consecutive clear frames. A touch
  resets the respective debounce count.
- Ctrl-C saves the partial current press, retains prior saved presses, attempts
  `stop`, and finalizes `session.json`. Transfer errors also preserve a partial
  press when available. The manifest is updated after every saved press and
  includes saved filenames, requested settings, status and any final error.
  SIGKILL/power loss cannot run cleanup; previously committed files remain.
- Raw memory is bounded to 128 MiB per captured press. No raw pixels appear in
  CLI summaries, error messages or the manifest. Tests use synthetic pixels only.

## Shared EPREC001 codec

Rust API: `elanpress_core::dataset::{PressMetadata, TimedFrame, PressRecord,
write_press_file, read_press_file, analyze_press}`. The C ABI is unchanged.

Version 1 encoding (no padding; all multi-byte integers little-endian):

| Field | Encoding |
|---|---|
| Magic, version | ASCII `EPREC001` (8 bytes), `u16 = 1` |
| width, height, fw_version | Three `u16` |
| calibrate_requested, did_calibrate | Two `u8`, strictly 0 or 1 |
| calib_mean_before, bg_mean_before, calib_mean_after, bg_mean_after, calib_attempts | Five `u16` |
| calib_elapsed_ms, press_index | Two `u32` |
| unix_timestamp_secs | `u64` |
| finger_label, note | Each: `u32` UTF-8 byte length, then those bytes |
| background | `u32` pixel count, followed by LE `u16` pixels |
| frames | `u32` count, then each: `u32 timestamp_ms`, `u32 pixel count`, LE `u16` pixels |

Pixels are row-major, 14-bit (`0..=16383`), with exactly `width * height` values
per frame/background. Dimensions must be nonzero, at most 1,048,576 pixels.
Files are bounded to 256 MiB, each text field to 65,536 bytes. The decoder checks
counts against remaining input **before allocating**, validates UTF-8, version,
booleans, pixels and nondecreasing timestamps, and rejects trailing data. Equal
millisecond timestamps and empty sequences are legal. Calibration before/after
means describe preparation; the stored background can later be refreshed and
`inspect` reports its actual mean.

`analyze_press` uses the existing positive-delta `measure_touch` (default pixel
threshold 1200, coverage 0.12), and consecutive-frame mean absolute differences.
Steady onset is the first consecutive **touched** pair with difference <=120.
`min_steady_diff` is the minimum such qualifying difference. Coverage peaks over
all frames. Duration is last minus first timestamp; FPS is `(frames-1)*1000 /
duration_ms`, or zero for zero duration/empty input. These are descriptive raw
capture metrics, not fingerprint quality, matching, or authentication decisions.

## Offline verification

All tests are synthetic, including scripted endpoint/timeout/short-transfer
checks, calibration ordering, already-calibrated forced no-op, quirks and budget
boundaries, partial-session cancellation, codec corruption/truncation, privacy
modes, path guards and offline CLI inspection.

```sh
nix develop --command bash -c '
  set -eu
  cargo test --workspace --offline
  cargo clippy --workspace --all-targets --offline -- -D warnings
  cargo fmt --check
  cargo build --workspace --offline
  cbindgen --config crates/elanpress-core/cbindgen.toml --crate elanpress-core --output target/elanpress_core.generated.h
  cmp crates/elanpress-core/include/elanpress_core.h target/elanpress_core.generated.h
  cc -Wall -Wextra -Werror -I crates/elanpress-core/include tests/test-core-ffi.c target/debug/libelanpress_core.a -ldl -lpthread -lm -o target/test-core-ffi
  target/test-core-ffi
'
```

User-operated no-touch FW `0187`, `150x52` probes succeeded with calibration
disabled and with `--calibrate` skipping an initial mean delta of 56. These
ordering/forced-polling changes are verified synthetically only; hardware
retesting, actual bus throughput, and positive/negative finger datasets still
require separate user-operated collection.
