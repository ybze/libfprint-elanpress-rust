<div align="center">

![libfprint-elanpress-rust](docs/assets/logo.svg)

# libfprint-elanpress-rust

**Natural press-to-unlock and guided fingerprint enrollment for ELAN `04f3:0c4d` on Linux.**

**English** · [简体中文](README.zh-CN.md)

[Install](#install) · [Enroll](#enroll--verify) · [Compatibility](#compatibility--notes) · [Developer Guide](docs/development.md) · [Docs](docs/README.md)

![ELAN 04f3:0c4d](https://img.shields.io/badge/ELAN-04f3%3A0c4d-111827?style=flat-square)
[![Linux installation](https://img.shields.io/badge/Linux-Installation-0067C0?style=flat-square)](#install)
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

- **Swipe mode feels awkward** — dragging a finger across a tiny flat button rarely feels natural and fails easily.
- **Generic press drivers struggle on small pads** — single-frame capture often rejects genuine touches, and terminal prompts never show which part of your finger still needs scanning.

**What this project brings instead:**

- **Press naturally to unlock** — a recognition engine built specifically for narrow press pads, tolerating normal pressure changes and finger rotation.
- **Visual guided enrollment** — green marks captured regions and blue guides you toward each remaining edge until your fingertip is covered.
- **Native `fprintd` integration** — pick a finger, click **Enroll**, authorize as usual, and your print is saved straight to the system service.

## Install

Check the reader's USB ID:

```bash
lsusb -d 04f3:0c4d
```

If there's no output, check your reader model before proceeding. Installation changes the fingerprint service for all users. Keep password login available and finish any fingerprint operations before switching services.

Expand the instructions for your distribution. Enrollment has been tested on hardware running Arch Linux. The NixOS and source builds have only been checked in isolation.

<details open>
<summary><strong>Arch Linux</strong> · Install with makepkg</summary>

Run these commands from a regular user account:

```bash
sudo pacman -S --needed base-devel git
git clone https://github.com/ybze/libfprint-elanpress-rust.git
cd libfprint-elanpress-rust/packaging/arch
makepkg -si
```

`makepkg -si` builds the driver, the `fprintd` service and the enrollment app. Review the `pacman` prompts to replace `libfprint` and `fprintd`, and install all three packages together.

If `fprintd` was running before an upgrade, close fingerprint apps and let the old daemon exit when idle before opening the enrollment app.

[Package details](packaging/arch/README.md) · [Upgrades and rollback](docs/m4-arch-integration.md)

</details>

<details>
<summary><strong>NixOS</strong> · Import the NixOS module</summary>

**1. Add the flake input** to your system's `flake.nix`:

```nix
inputs.elanpress.url = "github:ybze/libfprint-elanpress-rust";
```

**2. Enable the module.** Add `elanpress` to the `outputs` arguments, then add the module and setting to your host's existing `modules` list. For a host named `laptop`:

```nix
outputs = { nixpkgs, elanpress, ... }: {
  nixosConfigurations.laptop = nixpkgs.lib.nixosSystem {
    modules = [
      ./configuration.nix
      elanpress.nixosModules.default
      { services.elanpress.enable = true; }
    ];
  };
};
```

Remove any conflicting `services.fprintd.package` override and disable TOD. For enrollment and verification alone, you only need to enable `services.elanpress.enable`.

**3. Build and switch.** Run these commands from your system configuration directory, replacing `laptop` with your configuration name:

```bash
sudo nixos-rebuild build --flake .#laptop
sudo nixos-rebuild switch --flake .#laptop
```

[Installation without flakes and system rollback](docs/installation.md#nixos)

</details>

<details>
<summary><strong>Debian, Ubuntu, Fedora and other systemd distributions</strong> · Build from source</summary>

Keep your distribution's `fprintd` package and command-line tools. A systemd drop-in runs the daemon from `/opt/elanpress`. You'll need to update the files in that directory yourself.

**1. Install dependencies.** Choose the command for your distribution.

Debian 13, Ubuntu 24.04 and newer:

```bash
sudo apt install --no-install-recommends fprintd polkitd git build-essential meson \
  ninja-build pkg-config patch patchelf gettext python3 \
  libglib2.0-dev libgusb-dev libgtk-4-dev libpolkit-gobject-1-dev
```

Fedora:

```bash
sudo dnf install fprintd polkit git gcc gcc-c++ meson ninja-build \
  pkgconf-pkg-config patch patchelf gettext python3 glib2-devel \
  libgusb-devel gtk4-devel polkit-devel
```

**2. Check the toolchain and service.** You'll need Rust 1.88 or newer, matching Cargo and GTK 4.12 or newer. You can install stable Rust with [rustup](https://rustup.rs/).

```bash
rustc --version
cargo --version
pkg-config --modversion gtk4
systemctl cat fprintd.service
grep '^SystemdService=' /usr/share/dbus-1/system-services/net.reactivated.Fprint.service
```

Look for `BusName=net.reactivated.Fprint` in the unit and `SystemdService=fprintd.service` in the last command's output. Stop if the service already has a custom launch command or your security policy blocks execution from `/opt`. Do not disable SELinux or AppArmor.

**3. Build** as a regular user in your distribution's native shell:

```bash
git clone https://github.com/ybze/libfprint-elanpress-rust.git
cd libfprint-elanpress-rust
stage=$(./packaging/linux/build.sh) && printf '%s\n' "$stage"
```

**4. Install and switch services.** A successful build prints the staging directory. Stay in the same terminal and check that the destination paths are free before running these first-install commands:

```bash
(
  set -eu
  test -x "${stage:?}/libexec/fprintd"
  test ! -e /etc/systemd/system/fprintd.service.d/elanpress.conf
  sudo mkdir -p /opt /usr/local/bin
  sudo mkdir -m755 /opt/elanpress
  sudo install -Dm755 "$stage/lib/libfprint-2.so.2" /opt/elanpress/lib/libfprint-2.so.2
  sudo install -Dm755 "$stage/libexec/fprintd" /opt/elanpress/libexec/fprintd
  sudo install -Dm755 "$stage/bin/elanpress-enroll-gui" /opt/elanpress/bin/elanpress-enroll-gui
  sudo ln -s /opt/elanpress/bin/elanpress-enroll-gui /usr/local/bin/elanpress-enroll-gui
  sudo install -Dm644 packaging/linux/elanpress.conf /etc/systemd/system/fprintd.service.d/elanpress.conf
  sudo systemctl daemon-reload
  sudo systemctl try-restart fprintd.service
)
```

Run `systemctl show -p ExecStart fprintd.service` and check that the executable is `/opt/elanpress/libexec/fprintd`.

[Updates and rollback](docs/installation.md#rollback-and-updates)

</details>

### Check the installation

Run as your usual user:

```bash
fprintd-list "$USER"
```

If the ELAN reader is listed, you're ready to enroll. The message `has no fingers enrolled` is normal on first use. If you see `No devices available`, check the USB ID and inspect the service logs with `journalctl -u fprintd.service -b`.

## Enroll & verify

Launch the guided enrollment app:

```bash
elanpress-enroll-gui
```

1. Choose a finger and click **Enroll** (authorize if prompted).
2. Tap the center of your fingertip a few times, then follow the blue highlight around the four edges.
3. Click **Test Verify** when finished — or verify from a terminal with `fprintd-verify -f right-middle-finger`.

> **Replacing an existing print?** Run **Test Verify** first, or try an unused finger for your first test. Confirming **Replace** removes the old print before the new scan completes, and canceling won't restore it.

Enrollment and verification do not modify PAM. Once verification works reliably on your reader, follow your distribution or application documentation to enable fingerprint authentication where you want it.

## Compatibility & notes

- **Tested hardware**: Lenovo Xiaoxin Air 14 (Arch Linux), ELAN USB `04f3:0c4d`, FW `0x0187` (`150×52`).
- **Reader support**: the Elanpress service only handles `04f3:0c4d`. Other readers will be unavailable through `fprintd` while it is active.
- **Validation scope**: tested on a single user and sensor so far — not a population-scale security certification. Test different-finger rejection and suspend/resume on your own hardware.
- **Static templates**: templates stay fixed after enrollment (no post-match online learning).

## Developers & documentation

Architecture, algorithm internals, Nix isolated builds, and test suites live in the [**Developer Guide**](docs/development.md) and the [**Documentation Index**](docs/README.md).

## License & credits

- USB transport foundation adapted from [`filip-rs/libfprint`](https://github.com/filip-rs/libfprint) (`elanpress` driver by Filip Spanne) and upstream [`libfprint`](https://gitlab.freedesktop.org/libfprint/libfprint).
- Project code: **LGPL-2.1-or-later** ([`LICENSE`](LICENSE)).
- `fprintd` patches: **GPL-2.0-or-later**.
