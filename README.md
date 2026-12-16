<div align="center">

# libfprint-elanpress-rust

Press-based fingerprint engine, `libfprint` driver, and guided GTK4 enrollment UI for the **ELAN `04f3:0c4d`** reader on Linux.

ELAN `04f3:0c4d` · `150×52` · FW `0x0187` · Rust `std` + C

**English** · [简体中文](README.zh-CN.md)

</div>

| Center | Edges | Complete |
| :---: | :---: | :---: |
| <img src="docs/assets/enroll-center.png" alt="Center enrollment" width="260" /> | <img src="docs/assets/enroll-edges.png" alt="Edge enrollment" width="260" /> | <img src="docs/assets/enroll-complete.png" alt="Enrollment complete" width="260" /> |

<p align="center"><sub>Synthetic renders generated with <code>--demo-render</code>. No biometric data is stored in this repository.</sub></p>

---

## Background

Small `150×52` (~7.6 × 2.6 mm) ELAN capacitive press pads have three practical problems on Linux:

1. Standard `libfprint` swipe capture is awkward on a press pad, and the `pre-scan` command (`0x40 0x3f`) can stall or return undocumented `0xaf` / `0xcc` bytes on FW `0x0187`.
2. [`filip-rs/libfprint`](https://github.com/filip-rs/libfprint)'s `elanpress` driver drops `pre-scan` and detects touch from frame differences, which fixes USB stability, but its single-frame capture at 200 ms plus SIFT matching rejected 7/7 genuine presses on our unit (similar reports exist in upstream issues [#7](https://github.com/filip-rs/libfprint/issues/7) and [#12](https://github.com/filip-rs/libfprint/issues/12)).
3. Blind presses on a 2.6 mm-tall strip leave large parts of the fingertip uncovered unless the enrollment UI guides where to press next.

This repository keeps `elanpress`'s no-pre-scan USB transport and replaces the rest of the pipeline: burst capture, preprocessing, matching, template storage, a minimal `fprintd` signal extension, and a guided GTK4 enrollment app.

## How it works

| Stage | Implementation |
| --- | --- |
| **Capture** | Pre-LED hardware calibration (`0x40 0x23` / `0x40 0x24`, with stall fallback), 14-bit bursts (~40.8 fps), steady-5 frame fusion (~3.1 ms/press), and DC-invariant DoG + local normalization (works even on all-zero or uneven sensor backgrounds). |
| **Matching** | Pure-`std` Rust radix-2 2D FFT BLPOC across `±56°`, verified with full-resolution phase correlation, along-/cross-ridge peak uniqueness, fine-detail and tangent-derivative correlation, `±1 px` elastic block consistency, and overlap-area confidence. Fixed threshold `score > 0.70`; ~35–62 ms/probe on 4 threads for 12–17 patches. |
| **Templates** | Compact `EPTPL001` binary blobs (`i8` quantized ridge fields + 1-bit contact masks, ~8.8 KB/patch, ~150 KB for 17 patches) with IEEE CRC32, stored inside standard `libfprint` `FP3` `FpPrint` payloads. |
| **Driver & daemon** | Thin C `libfprint` adapter statically links `libelanpress_core.a` (zero crates.io deps, zero exported Rust symbols). `fprintd-elanpress` preserves the standard D-Bus API and adds a signal-only interface (`io.github.ybze.Elanpress.Enrollment1`) that unicasts coverage, direction, and retry hints only to the active claimant. |
| **Enrollment UI** | Light-mode GTK4 + Cairo app with count-free two-phase guidance (center → four edges). No direct USB permissions or manual template import needed. |

## Quick start (Arch Linux)

For upgrade details, rollback steps, and the legacy direct-USB development path, see [`docs/m4-arch-integration.md`](docs/m4-arch-integration.md) and [`packaging/arch/README.md`](packaging/arch/README.md).

### 1. Build and install the split packages

In a regular Arch shell with `base-devel` and `git` installed (**outside Nix**):

```bash
cd packaging/arch
makepkg -si
```

This builds and installs three matching-version packages in a single transaction:

| Package | Role |
| --- | --- |
| `libfprint-elanpress-rust` | Replaces `libfprint` (built with `elanpress` only) |
| `fprintd-elanpress` | Replaces `fprintd` (daemon, CLI tools, PAM module) with the `Enrollment1` signal extension |
| `elanpress-enroll-gui` | GTK4 enrollment GUI, desktop entry, and legacy FP3 tools |

Keep password login working and review pacman's replacement prompts before confirming.

### 2. Enroll and verify

```bash
elanpress-enroll-gui
```

Pick a finger, click **Enroll**, and authorize when prompted. Scan the center of your fingertip first, then follow the blue highlights around the four edges. Once finished, click **Test Verify**. `fprintd` handles device ownership and stores the template directly.

> **Upgrading with existing prints?** Select the enrolled finger and run **Test Verify** first — existing templates need no migration. Confirming **Replace** lets `fprintd` delete the old print before the new enrollment completes; canceling or failing afterwards will not restore it. Try an unused finger for your first test.

You can also verify from the terminal with stock `fprintd` tools (using `fprintd`'s full finger names):

```bash
fprintd-verify -f right-middle-finger
```

Enrollment and verification do not alter PAM. To enable fingerprint authentication for system login or desktop apps, follow your distribution or application documentation.

## Architecture

```text
ELAN 04f3:0c4d (USB bulk EP 0x01 / 0x82 / 0x83, no pre-scan)
  │
  ▼
driver/elanpress/               Thin C libfprint adapter (static link, 0 leaked symbols)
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

## Hardware & limitations

- **Tested unit**: Lenovo Xiaoxin Air 14 (Arch Linux), ELAN USB `04f3:0c4d`, FW `0x0187`, `150×52`.
- **Single device enabled**: only `04f3:0c4d` (`150×52`) is listed in the driver table, and the Arch package builds `libfprint` with `-Ddrivers=elanpress` only, so other fingerprint readers are disabled while it is installed.
- **Limited validation sample**: offline and live testing were done on one user and one physical sensor. This is not a population-scale FAR evaluation.
- **Static templates**: post-verification template adaptation is not implemented yet.

## Development & isolated testing (Nix)

All development builds and tests run in Nix without installing packages or modifying host services.

### Guided enrollment tests (`.#m5` shell)

Prepare the two [pinned upstream checkouts](packaging/arch/README.md#pinned-sources-and-offline-build) under `work/elanpress` and `work/fprintd-1.94.5`, then run:

```bash
# Full synthetic end-to-end test: virtual sensor, private D-Bus, mock Polkit, GTK + stock CLI
./scripts/test-m5-nix.sh

# Isolated live-sensor run: real USB device on a private bus, state under private/m5-live/state
./scripts/run-m5-live-nix.sh
./scripts/run-m5-live-nix.sh verify -f right-index-finger
```

Synthetic probes verify integration and D-Bus contracts, not biometric security.

### Core, driver, GUI, and packaging checks

```bash
# Enter the pinned development shell
nix develop

# Rust tests, strict clippy, formatting
cargo test --workspace --offline
cargo clippy --workspace --all-targets --offline -- -D warnings
cargo fmt --check

# Isolated libfprint build + unit, mocked-USB, and ASan/UBSan tests
./scripts/build-libfprint-isolated.sh

# Isolated GTK4 GUI build + ASan/UBSan tests + headless PNG checks
./scripts/build-gui-isolated.sh

# Isolated packaging checks (no install, no sudo)
./scripts/test-m4-packaging.sh   # Nix staging: library, GUI, legacy FP3 round-trips
./scripts/test-m5-packaging.sh   # Arch host toolchain: three split .pkg.tar.* archives
```

To preview the enrollment GUI animation without hardware:

```bash
./scripts/run-enroll-gui.sh --demo-window
```

## Documentation

See [`docs/README.md`](docs/README.md) for the full index.

| Document | Topic |
| --- | --- |
| [`docs/m4-arch-integration.md`](docs/m4-arch-integration.md) | Arch installation, upgrades, guided enrollment, and rollback |
| [`docs/m5-fprintd.md`](docs/m5-fprintd.md) | `Enrollment1` D-Bus contract, privacy boundary, and private-bus tests |
| [`packaging/arch/README.md`](packaging/arch/README.md) | Split PKGBUILD layout, pinned sources, finger mappings, and packaging checks |
| [`docs/architecture.md`](docs/architecture.md) | System architecture and design decisions (中文) |
| [`docs/m3-mosaic.md`](docs/m3-mosaic.md) | Two-phase coverage enrollment model, `EPTPL001` codec, and C ABI v2 |
| [`docs/m3-driver.md`](docs/m3-driver.md) | Thin C `libfprint` adapter, calibration sequence, and burst timing |
| [`docs/m3-gui.md`](docs/m3-gui.md) | GTK4 UI layout, palette, state machine, and private storage |
| [`docs/m2-offline.md`](docs/m2-offline.md) | Raw signal diagnostics and offline matcher evaluation |
| [`docs/capture.md`](docs/capture.md) | Standalone 14-bit raw capture CLI and `EPREC001` format |

## License & credits

- USB transport foundation adapted from [`filip-rs/libfprint`](https://github.com/filip-rs/libfprint) (`elanpress` driver by Filip Spanne, commit `157f5d68`) and upstream [`libfprint`](https://gitlab.freedesktop.org/libfprint/libfprint).
- Project code: **LGPL-2.1-or-later** ([`LICENSE`](LICENSE)).
- Patched [`fprintd`](https://gitlab.freedesktop.org/libfprint/fprintd/-/tree/v1.94.5) sources (`patches/fprintd-1.94.5-elanpress.patch`): **GPL-2.0-or-later**.
