# elanpress-rust

Press-to-unlock fingerprint engine, `libfprint` driver, and Windows Hello-style guided enrollment UI for the **ELAN `04f3:0c4d`** (`150×52`, FW `0x0187`) narrow capacitive fingerprint sensor on Linux.

Built to replace swipe-only workarounds and fix genuine-finger false rejects on `150×52` press sensors, while remaining 100% compatible with standard `libfprint` / `fprintd` / PAM (`sudo`, `hyprlock`, `polkit`, KeePassXC 2.8+).

<p align="center">
  <img src="docs/assets/enroll-center.png" width="31%" alt="Phase 1: Center enrollment" />
  <img src="docs/assets/enroll-edges.png" width="31%" alt="Phase 2: Edge enrollment" />
  <img src="docs/assets/enroll-complete.png" width="31%" alt="Enrollment complete" />
</p>

> *Preview renders generated from synthetic fixtures (`--demo-render`); no real biometric data is stored in this repository.*

---

## Why this exists

On small `150×52` (~7.6 × 2.6 mm) ELAN press sensors:
1. Standard `libfprint` swipe mode is awkward on a small press pad, and pre-scan (`0x40 0x3f`) can stall or return ambiguous `0xaf`/`0xcc` responses on FW `0x0187`.
2. [`filip-rs/libfprint`](https://github.com/filip-rs/libfprint)'s `elanpress` driver solves USB stability cleanly by detecting touch via frame differences instead of pre-scan, but its fixed-200ms single-frame capture + generic SIFT matcher suffers severe genuine-finger false rejects on some `150×52` units (0/7 genuine verification on our unit; see also upstream issues [#7](https://github.com/filip-rs/libfprint/issues/7) and [#12](https://github.com/filip-rs/libfprint/issues/12)).
3. Blind enrollment without visual coverage feedback makes it hard to know which parts of the fingertip have been captured on such a narrow strip.

This project keeps `elanpress`'s proven no-pre-scan USB transport as the hardware foundation and replaces capture, preprocessing, matching, template storage, and enrollment guidance with a zero-dependency Rust core + native GTK4 guided UI.

---

## Highlights

- **Zero external Rust dependencies** (`std` only): deterministic, fast offline builds with `nix develop` or Arch `makepkg`.
- **Steady-frame burst capture & DC-invariant preprocessing**:
  - Pre-LED hardware calibration (`0x40 0x23` / `0x40 0x24`, ordered before `0x40 0x31` LED enable) with safe fallback if calibration stalls.
  - Captures multi-frame 14-bit raw bursts (~40.8 fps) and fuses the 5 lowest-motion steady frames (~3.1 ms/press).
  - Bandpass DoG + local normalization without relying on absolute DC baseline (survives all-zero and nonuniform sensor backgrounds).
- **Small-area 2D hybrid matcher (`score > 0.70`)**:
  - Pure-Rust radix-2 2D FFT Band-Limited Phase-Only Correlation (BLPOC) across **`±56°`** rotation.
  - Verified by full-resolution aligned phase correlation, anisotropic along-ridge / cross-ridge peak uniqueness, fine-detail & tangent-derivative correlation, tight `±1 px` elastic block consistency, and overlap-area confidence.
  - ~35–62 ms per probe (4 workers) for 12–17 patch templates.
- **Compact CRC32-checked binary templates (`EPTPL001`)**:
  - Quantized `i8` normalized ridge field + 1-bit contact mask (~8.8 KB/patch; ~150 KB for 17 patches), stored inside standard `libfprint` `"FP3"` `FpPrint` payloads.
- **Standard `libfprint` C ABI + Windows Hello-style GTK4 UI**:
  - Thin C adapter statically links `libelanpress_core.a` with **0 exported Rust symbols**.
  - Native light-mode GTK4 + Cairo guided enrollment UI with count-free two-phase guidance (center core → `"Now try another angle"` edges) and clean `fprintd` `"FP3"` import tooling.

---

## Hardware & Scope

- **Tested hardware**: Lenovo Xiaoxin Air 14 (Arch Linux, Hyprland), ELAN USB **`04f3:0c4d`**, FW **`0x0187`**, **`150×52`**.
- **Tested system integrations**: `fprintd`, `sudo`, `hyprlock`, `polkit`, and KeePassXC 2.8+ Quick Unlock (via Polkit).
- **Honest limitations**:
  - Only `04f3:0c4d` (`150×52`) is currently enabled in the driver table.
  - Offline and live evaluations were performed on a single user/sensor unit; this is **not** a formal NIST/FIDO population FAR certification.
  - The Arch package builds `libfprint` with `-Ddrivers=elanpress` only and conflicts with official `libfprint` (other fingerprint readers are not enabled in this build).
  - Online template self-learning after successful verification is not implemented in v0.1.

---

## Architecture

```text
ELAN 04f3:0c4d (USB bulk EP 0x01 / 0x82 / 0x83, no pre-scan)
  │
  ▼
driver/elanpress/ (thin C libfprint adapter)
  │  pre-LED calibration · steady burst capture · standard FpPrint v2 ("FP3")
  │  static link (C ABI v2, 0 leaked symbols)
  ▼
crates/elanpress-core/ (pure Rust std, rlib + staticlib)
  ├─ preprocess.rs   steady-5 fusion, DC-invariant DoG/local norm, contact mask
  ├─ fft.rs          radix-2 2D FFT
  ├─ matcher.rs      ±56° BLPOC + full-res phase + tangent/detail + uniqueness
  ├─ mosaic.rs       two-phase coverage enrollment (Center + 4 edges)
  ├─ template.rs     EPTPL001 quantized binary codec + IEEE CRC32
  └─ ffi.rs          cbindgen C ABI v2 (include/elanpress_core.h)
  │
  ├──▶ fprintd / PAM (sudo, hyprlock, polkit, KeePassXC 2.8+)
  └──▶ tools/elanpress-enroll-gui/ (GTK4 + Cairo guided UI & FP3 exporter)
```

Other workspace tools:
- `crates/elanpress-capture`: isolated raw 14-bit `libusb` probe/collect/inspect CLI (`EPREC001` format, `private/` only).
- `crates/elanpress-bench`: offline signal diagnostics, matching ablation, and mosaic quantization benchmarks.

---

## Quick Start (Arch Linux)

Full step-by-step instructions, safety checks, and one-command rollback are documented in [`docs/m4-arch-integration.md`](docs/m4-arch-integration.md).

### 1. Build and install the local package

```bash
sudo pacman -S --needed libgusb fprintd
cd packaging/arch
makepkg -si
```

`libfprint-elanpress-rust` provides `libfprint` and `libfprint-2.so=2-64` (replacing official `libfprint` when prompted).

### 2. Enroll with the guided GUI and import into `fprintd`

> Standard `fprintd-enroll` also works directly if you prefer CLI enrollment without the GUI.

```bash
# Find the current ELAN 04f3:0c4d USB node (BBB/DDD) and grant temporary access
lsusb -d 04f3:0c4d
sudo systemctl stop fprintd.service 2>/dev/null || true
node=/dev/bus/usb/BBB/DDD
sudo setfacl -m "u:$USER:rw" "$node"

# Run the guided enrollment UI, test verify inside the window, then close it
cd "$HOME"
elanpress-enroll-gui --finger right-middle
sudo setfacl -x "u:$USER" "$node"

# Export validated FP3 print, atomically import into /var/lib/fprint, and verify via fprintd
umask 077
out="${XDG_DATA_HOME:-$HOME/.local/share}/elanpress-enroll-gui/right-middle.fp3"
elanpress-enroll-gui --finger right-middle --export-fp3 "$out"
sudo elanpress-fprintd-import --user "$USER" --finger right-middle --fp3 "$out"
shred -u -- "$out"
fprintd-verify --finger right-middle "$USER"
```

### 3. Enable fingerprint authentication (always keep password fallback)

Keep a separate `sudo -i` root shell open while editing PAM files.

- **`/etc/pam.d/sudo`** — add as the first line:
  ```pam
  auth      sufficient pam_fprintd.so
  ```
- **`hyprlock`** — prefer Hyprlock's native simultaneous config in `hyprlock.conf` (`auth { pam { enabled = true } fingerprint { enabled = true } }`) so you can type your password or touch the sensor immediately without editing `/etc/pam.d/hyprlock`.
- **Polkit & KeePassXC 2.8+ Quick Unlock** — copy `/usr/lib/pam.d/polkit-1` to `/etc/pam.d/polkit-1` and add `auth sufficient pam_fprintd.so` at the top, ensure a Polkit authentication agent is running in your session, and enable **Quick Unlock (Polkit)** in KeePassXC settings.

See [`docs/m4-arch-integration.md`](docs/m4-arch-integration.md) for rollback commands and troubleshooting.

---

## Isolated Development & Testing (Nix)

All Rust core tests, `libfprint` builds, GUI builds, and packaging staging checks run completely isolated without touching `/usr`, `/etc`, or USB hardware:

```bash
# Enter pinned dev environment
nix develop

# Core Rust tests, lints, and C FFI smoke test
cargo test --workspace --offline
cargo clippy --workspace --all-targets --offline -- -D warnings
cargo fmt --check

# Isolated libfprint driver build + unit/mocked-USB/ASan tests
./scripts/build-libfprint-isolated.sh

# Isolated GTK4 GUI build + ASan/UBSan tests + headless PNG previews
./scripts/build-gui-isolated.sh

# Full offline Arch staging & FP3 import round-trip verification
./scripts/test-m4-packaging.sh
```

To preview the enrollment GUI animation without hardware:
```bash
./scripts/run-enroll-gui.sh --demo-window
```

---

## Documentation

- [`docs/architecture.md`](docs/architecture.md) — system architecture & design decisions
- [`docs/capture.md`](docs/capture.md) — isolated raw 14-bit frame capture CLI (`EPREC001`)
- [`docs/m2-offline.md`](docs/m2-offline.md) — raw signal physics & offline matcher evaluation
- [`docs/m3-mosaic.md`](docs/m3-mosaic.md) — coverage enrollment model & `EPTPL001` codec
- [`docs/m3-driver.md`](docs/m3-driver.md) — thin C `libfprint` adapter & protocol notes
- [`docs/m3-gui.md`](docs/m3-gui.md) — GTK4 guided UI & private storage design
- [`docs/m4-arch-integration.md`](docs/m4-arch-integration.md) — Arch packaging, PAM setup & rollback

---

## Credits & License

- USB transport foundation based on [`filip-rs/libfprint`](https://github.com/filip-rs/libfprint) (`elanpress` driver by Filip Spanne, commit `157f5d68`) and upstream [`libfprint`](https://gitlab.freedesktop.org/libfprint/libfprint).
- Licensed under **LGPL-2.1-or-later** — see [`LICENSE`](LICENSE).
