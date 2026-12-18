<div align="center">

# Developer Guide

**English** · [简体中文](development.zh-CN.md)

</div>

Technical overview, repository layout, Nix isolated development workflow, and test commands for `libfprint-elanpress-rust`.

## Architecture

```text
ELAN 04f3:0c4d (USB bulk EP 0x01 / 0x82 / 0x83, no pre-scan)
  │
  ▼
driver/elanpress/               Thin C libfprint adapter (static link, 0 exported Rust symbols)
  │
  ▼
crates/elanpress-core/          Pure-std Rust core (rlib + staticlib, C ABI v2)
  ├─ preprocess.rs                Steady-5 fusion, DC-invariant DoG/local norm, contact mask
  ├─ fft.rs                       Radix-2 2D FFT
  ├─ matcher.rs                   ±56° BLPOC + full-res phase + tangent/detail + uniqueness
  ├─ mosaic.rs                    Two-phase coverage model (center + 4 cardinal edges)
  ├─ template.rs                  EPTPL001 binary codec + IEEE CRC32
  └─ ffi.rs                       cbindgen C ABI v2 (include/elanpress_core.h)
  │
  ▼
fprintd-elanpress               Device access, Polkit authorization, FP3 template storage
  ├─▶ standard fprintd clients    fprintd-enroll / fprintd-verify / fprintd-list / fprintd-delete
  └─▶ elanpress-enroll-gui        GTK4 UI (standard API + unicast Enrollment1 guidance)
```

Additional workspace crates:
- `crates/elanpress-capture` — standalone 14-bit raw `libusb` probe/collect/inspect CLI (`EPREC001`, writes only under `private/`).
- `crates/elanpress-bench` — offline signal diagnostics, matcher ablations, and template quantization benchmarks.

## Pipeline overview

| Stage | Implementation |
| --- | --- |
| **USB transport** | Keeps `filip-rs/libfprint`'s no-pre-scan frame-difference touch detection (`0x40 0x3f` pre-scan is bypassed because FW `0x0187` can stall or return undocumented `0xaf`/`0xcc` bytes). |
| **Capture & preprocess** | Pre-LED hardware calibration (`0x40 0x23` / `0x40 0x24`, with stall fallback), 14-bit multi-frame bursts (~40.8 fps), steady-5 frame fusion (~3.1 ms/press), and DC-invariant DoG + local normalization (tolerates all-zero or uneven sensor backgrounds). |
| **2D hybrid matcher** | Pure-`std` Rust radix-2 2D FFT Band-Limited Phase-Only Correlation (BLPOC) across `±56°`, verified with full-resolution aligned phase correlation, along-/cross-ridge peak uniqueness, fine-detail and tangent-derivative correlation, `±1 px` elastic block consistency, and overlap-area confidence. Fixed operating threshold `score > 0.70`; ~35–62 ms/probe on 4 threads for 12–17 patches. |
| **Templates** | Compact `EPTPL001` binary format (`i8` quantized ridge fields + 1-bit contact masks, ~8.8 KB/patch, ~150 KB for 17 patches) with IEEE CRC32, carried inside standard `libfprint` `FP3` `FpPrint` payloads. |
| **Driver & daemon** | Zero external crates.io dependencies (`std` only); thin C adapter statically links `libelanpress_core.a` with zero exported Rust symbols. `fprintd-elanpress` keeps the standard D-Bus API intact and adds a signal-only interface (`io.github.ybze.Elanpress.Enrollment1`) that unicasts live coverage, direction, and retry hints only to the active claimant. |
| **Enrollment UI** | Light-mode GTK4 + Cairo app (`tools/elanpress-enroll-gui/`) with two-phase visual coverage guidance (5 center credits + 3 per cardinal edge, 17 units total). Installed builds use `fprintd` over D-Bus; isolated dev builds and `--direct` use direct `libfprint`. |

## Isolated development & testing (Nix)

For system installation, see [NixOS and other Linux distributions](installation.md). To check the installable packages without activating them, run from the repository root:

```bash
nix flake check
nix develop .#m5 -c ./packaging/linux/build.sh --check
```

The flake check evaluates the NixOS module, builds the driver, daemon and GUI, checks service registration and library paths, and renders a synthetic preview. The second command checks the source build and discards its temporary files. Neither test exercises live system authorization or a physical reader.

### Prerequisites for full driver / `fprintd` tests

Clone the two pinned upstream checkouts into `work/` (ignored by git):

```bash
git clone --no-checkout https://github.com/filip-rs/libfprint.git work/elanpress
git -C work/elanpress checkout --detach 157f5d68a5a9abe610a0841165fcd814ba4c3b3d
git clone --branch v1.94.5 --depth=1 https://gitlab.freedesktop.org/libfprint/fprintd.git work/fprintd-1.94.5
```

### Guided enrollment tests (`.#m5` shell)

```bash
# Synthetic end-to-end test: virtual sensor, private D-Bus, mock Polkit, GTK + stock CLI
./scripts/test-m5-nix.sh

# Isolated live-sensor run: real USB device on a private bus, templates in private/m5-live/state
./scripts/run-m5-live-nix.sh
./scripts/run-m5-live-nix.sh list
./scripts/run-m5-live-nix.sh verify -f right-index-finger
```

Synthetic probes test integration and D-Bus contracts, not real biometric security. Never install disposable builds under `target/m5-nix/`.

### Core, driver, GUI, and packaging checks

```bash
# Enter the pinned dev shell
nix develop

# Rust unit tests, strict clippy, formatting
cargo test --workspace --offline
cargo clippy --workspace --all-targets --offline -- -D warnings
cargo fmt --check

# Isolated libfprint build + unit, mocked-USB, and ASan/UBSan tests
./scripts/build-libfprint-isolated.sh

# Isolated GTK4 GUI build + ASan/UBSan tests + headless PNG palette checks
./scripts/build-gui-isolated.sh

# Isolated fprintd extension & client unit tests (Arch host with meson/polkit/dbus-daemon)
./scripts/test-fprintd-extension.sh
./scripts/test-fprintd-client.sh

# Isolated packaging checks (no install, no sudo)
./scripts/test-m4-packaging.sh   # Nix staging: library, GUI, FP3 serialization round-trips
./scripts/test-m5-packaging.sh   # Arch host toolchain: builds and audits all 3 .pkg.tar.* archives
```

Preview the enrollment GUI animation without hardware:

```bash
./scripts/run-enroll-gui.sh --demo-window
```

## Privacy & testing rules

- Keep all raw frames, templates, screenshots, and debug logs inside `private/` (`0700` directories, `0600` files, `umask 077`). Never commit biometric data.
- Never lower the `score > 0.70` matching threshold to chase genuine acceptance; evaluate genuine TAR, different-finger rejection, and score separation together.
- Do not run hardware test scripts under `sudo`; grant temporary single-node ACLs (`sudo setfacl -m u:$USER:rw /dev/bus/usb/BBB/DDD`) and revoke them afterward.

## Deep-dive specifications

See [`docs/README.md`](README.md) for the full list of architecture, protocol, signal-evaluation, and historical investigation docs.
