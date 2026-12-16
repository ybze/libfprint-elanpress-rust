<div align="center">

![libfprint-elanpress-rust](docs/assets/logo.svg)

# libfprint-elanpress-rust

**Natural press-to-unlock and guided fingerprint enrollment for ELAN `04f3:0c4d` on Linux.**

**English** · [简体中文](README.zh-CN.md)

[Install](#install-arch-linux) · [Enroll](#enroll--verify) · [Compatibility](#compatibility--notes) · [Developer Guide](docs/development.md) · [Docs](docs/README.md)

![ELAN 04f3:0c4d](https://img.shields.io/badge/ELAN-04f3%3A0c4d-111827?style=flat-square)
![Arch Linux PKGBUILD](https://img.shields.io/badge/Arch_Linux-PKGBUILD-0067C0?style=flat-square)
![License](https://img.shields.io/badge/License-LGPL--2.1%20%2F%20GPL--2.0-16A34A?style=flat-square)

</div>

| 1. Center | 2. Edges | 3. Done |
| :---: | :---: | :---: |
| ![Center enrollment](docs/assets/enroll-center.png) | ![Edge enrollment](docs/assets/enroll-edges.png) | ![Enrollment complete](docs/assets/enroll-complete.png) |
| Rest your fingertip naturally | Follow the blue highlight around each side | Saved straight to `fprintd` |

*Synthetic renders from `--demo-render`. No real biometric data is stored in this repository.*

---

## Why

Thin-and-light laptops like the Lenovo Xiaoxin Air 14 ship with a narrow ELAN capacitive fingerprint strip (`04f3:0c4d`). On Linux, existing drivers usually leave you stuck between two frustrations:

- **Swipe mode feels awkward** — dragging a finger across a tiny flat button rarely feels natural, and firmware quirks often stall enrollment.
- **Press drivers miss genuine touches and make enrollment guesswork** — single-frame capture struggles on small pads, and blind terminal prompts never show which part of your finger still needs scanning.

**What this project brings instead:**

- **Press naturally to unlock** — a custom recognition engine built specifically for narrow press pads, tolerating normal pressure changes and finger rotation.
- **Visual guided enrollment** — green marks what's captured, blue shows which side to tilt toward next, with no distracting tap counters.
- **Works straight through `fprintd`** — pick a finger, click **Enroll**, and you're done. No USB permission workarounds or manual template imports.

## Install (Arch Linux)

First, check that your laptop has the matching ELAN sensor:

```bash
lsusb | grep -i 04f3:0c4d
```

Then build and install from a regular Arch shell (with `base-devel` and `git` installed):

```bash
git clone https://github.com/ybze/libfprint-elanpress-rust.git
cd libfprint-elanpress-rust/packaging/arch
makepkg -si
```

This builds and installs three matching packages together (`libfprint-elanpress-rust`, `fprintd-elanpress`, and `elanpress-enroll-gui`), replacing system `libfprint` and `fprintd`. Keep password login available and review pacman's replacement prompts before confirming.

Need upgrade or rollback steps? See the [Arch guide](docs/m4-arch-integration.md) and [Arch packaging README](packaging/arch/README.md).

## Enroll & verify

Launch the guided enrollment app:

```bash
elanpress-enroll-gui
```

1. Choose a finger and click **Enroll** (authorize if prompted).
2. Tap the center of your fingertip a few times, then follow the blue highlight around the four edges.
3. Click **Test Verify** when finished — or verify from a terminal with `fprintd-verify -f right-middle-finger`.

> **Already have enrolled prints?** Select that finger and run **Test Verify** first — existing templates need no migration. Confirming **Replace** removes the old print before the new scan completes, and canceling won't bring it back. Try an unused finger for your first test.

Enrollment and verification do not modify PAM. Once verification works reliably on your reader, follow your distribution or application documentation to enable fingerprint authentication where you want it.

## Compatibility & notes

- **Tested hardware**: Lenovo Xiaoxin Air 14 (Arch Linux), ELAN USB `04f3:0c4d`, FW `0x0187` (`150×52`).
- **Single-driver build**: only `04f3:0c4d` is enabled in this package; other fingerprint readers are disabled while it is installed.
- **Validation scope**: tested on a single user and sensor so far — not a population-scale security certification. Test different-finger rejection and suspend/resume on your own hardware.
- **Static templates**: post-match template learning is not implemented yet.

## Developers & documentation

Architecture, algorithm internals, Nix isolated builds, and test suites live in the [**Developer Guide**](docs/development.md) and the [**Documentation Index**](docs/README.md).

## License & credits

- USB transport foundation adapted from [`filip-rs/libfprint`](https://github.com/filip-rs/libfprint) (`elanpress` driver by Filip Spanne) and upstream [`libfprint`](https://gitlab.freedesktop.org/libfprint/libfprint).
- Project code: **LGPL-2.1-or-later** ([`LICENSE`](LICENSE)).
- `fprintd` patches: **GPL-2.0-or-later**.
