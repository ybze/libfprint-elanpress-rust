<div align="center">

![libfprint-elanpress-rust](../../docs/assets/logo.svg)

# Arch Linux Packages

**Split `PKGBUILD` for the `libfprint` driver, patched `fprintd` daemon, and GTK4 enrollment app.**

**English** · [简体中文](README.zh-CN.md)

</div>

## Build & install

Install `base-devel` and `git`, then run these commands in a regular Arch shell:

```bash
git clone https://github.com/ybze/libfprint-elanpress-rust.git
cd libfprint-elanpress-rust/packaging/arch
makepkg -si
```

This builds and installs all three packages in a single `pacman` transaction, replacing system `libfprint` and `fprintd`. The packages do not modify PAM or system authentication rules.

For enrollment walkthroughs, upgrade cautions, and package rollback, see [`docs/m4-arch-integration.md`](../../docs/m4-arch-integration.md).

## Package set & upgrading

All three packages share package-set version **`1.94.10.r2-1`** (`fprintd` upstream source and `provides` remain `1.94.5`).

| Package | What it installs | Replaces / depends on |
| --- | --- | --- |
| `libfprint-elanpress-rust` | `libfprint` with `elanpress` driver only, headers, `pkg-config`, autosuspend `hwdb` | Provides `libfprint=1.94.100`, `libfprint-2.so=2-64`; conflicts with `libfprint` |
| `fprintd-elanpress` | Patched `fprintd` 1.94.5, CLI tools, `pam_fprintd.so`, systemd/D-Bus/Polkit files, man pages | Provides `fprintd=1.94.5`; conflicts with `fprintd`; requires exact `libfprint-elanpress-rust` |
| `elanpress-enroll-gui` | GTK4 enrollment GUI, desktop entry, optional `elanpress-fp3-validate` & `elanpress-fprintd-import` CLI tools | Requires exact versions of both packages above |

**Upgrading from `v0.1.0` (`1.94.10.r1-1`)**:
- Always install/upgrade all three packages together (`makepkg -si`) so `pacman` transfers `/usr/bin/elanpress-*` ownership from the old driver package to `elanpress-enroll-gui` cleanly.
- Do not mix `elanpress-enroll-gui` with `r1`, force overwrites, or delete files manually.
- Existing enrolled fingerprints in `/var/lib/fprint` need no migration.

### Finger slot mappings

`fprintd` stores templates at `/var/lib/fprint/<user>/elanpress/0/<hex>`. GUI/importer flags omit `-finger` (except thumbs), while stock `fprintd` CLI commands expect the full name:

| GUI / importer `--finger` | `fprintd` CLI name | Storage file (`hex`) |
| --- | --- | --- |
| `left-thumb` | `left-thumb` | `1` |
| `left-index` | `left-index-finger` | `2` |
| `left-middle` | `left-middle-finger` | `3` |
| `left-ring` | `left-ring-finger` | `4` |
| `left-little` | `left-little-finger` | `5` |
| `right-thumb` | `right-thumb` | `6` |
| `right-index` | `right-index-finger` | `7` |
| `right-middle` | `right-middle-finger` | `8` |
| `right-ring` | `right-ring-finger` | `9` |
| `right-little` | `right-little-finger` | `a` |

---

## Pinned sources and offline build

`PKGBUILD` builds from this full repository tree (`ELANPRESS_REPO_ROOT` defaults to `packaging/arch/../..`).

| Upstream | Pinned commit | Local checkout behavior |
| --- | --- | --- |
| [`filip-rs/libfprint`](https://github.com/filip-rs/libfprint) (`1.94.10`) | `157f5d68a5a9abe610a0841165fcd814ba4c3b3d` | Uses `work/elanpress` if present (HEAD must match); otherwise fetches that commit |
| [`freedesktop/fprintd`](https://gitlab.freedesktop.org/libfprint/fprintd) (`v1.94.5`) | `b54a007ccf58ac0ae074c7151b223f35cbd17306` | Archives that exact commit from `work/fprintd-1.94.5` if present (fails if missing, no silent network fallback); otherwise fetches that commit |

Build rules:
- Local upstream checkouts stay read-only; patches apply only to clean archives inside `$srcdir`.
- Only `Cargo.toml`, `Cargo.lock`, `crates/`, `driver/`, and `tools/` enter `$srcdir/workspace` — never `private/`, `work/`, or `target/`.
- Cargo compiles with `--offline --locked` (zero crates.io dependencies).
- `fprintd` links against the freshly built `libfprint` via a relocated `.pc` file, not the host library.
- Keep `provides=('libfprint=1.94.100' 'libfprint-2.so')` in `PKGBUILD`: `libfprint=1.94.100` preserves compatibility with `v0.1.0`, and `makepkg` derives `libfprint-2.so=2-64` from the ELF64 SONAME.
- Arch binaries carry zero RPATH/RUNPATH. **Never install Nix staging artifacts on Arch.**

## Installed paths & standalone FP3 tools

Installed system paths:
- `/usr/lib/fprintd`, `/usr/bin/fprintd-{enroll,verify,list,delete}`, `/usr/lib/security/pam_fprintd.so`
- `/usr/lib/systemd/system/fprintd.service` (upstream sandbox, `StateDirectory=fprint`, `StateDirectoryMode=0700`)
- `/usr/share/dbus-1/{system-services,system.d,interfaces}/` (standard files plus `io.github.ybze.Elanpress.Enrollment1`)
- `/usr/share/polkit-1/actions/net.reactivated.fprint.device.policy` (upstream defaults)
- `/etc/fprintd.conf` (in `backup` so pacman preserves local edits)
- `/usr/share/applications/elanpress-enroll-gui.desktop`

Optional standalone FP3 CLI tools (for offline template inspection or manual import; normal enrollment uses `elanpress-enroll-gui` over `fprintd`):
- `elanpress-enroll-gui --export-fp3` / `--validate-fp3` and `elanpress-fp3-validate` run headless with strict driver, device, finger, and byte-exact round-trip checks.
- Direct-mode local template storage uses `${XDG_DATA_HOME:-$HOME/.local/share}/elanpress-enroll-gui/` (`0700` dirs, single-link `0600` files); the GUI refuses root.
- `elanpress-fprintd-import --user USER --finger NAME --fp3 FILE [--state-dir DIR] [--dry-run]` stops an active `fprintd` before atomic publication into `/var/lib/fprint` (root only); custom `--state-dir` runs unprivileged and offline.

## Isolated packaging checks

Run from the repository root as an ordinary user (no `sudo`, no install, no host bus or USB access):

```bash
./scripts/test-m4-packaging.sh   # Offline Nix: libfprint, GUI, and FP3 round-trip checks
./scripts/test-m5-packaging.sh   # Arch host toolchain: builds and audits all 3 .pkg.tar.* archives
```

| Script | Environment | What it checks | Output |
| --- | --- | --- | --- |
| `test-m4-packaging.sh` | Offline Nix | Rust tests, `libfprint` unit suites, `-Werror` builds, ELF/SONAME/symbol hygiene, headless PNG palettes, XDG storage guards, synthetic FP3 round-trips (does not build `fprintd`) | `target/m5-packaging/m4-stage/verification.log` |
| `test-m5-packaging.sh` | Arch host (`base-devel`, PKGBUILD `makedepends`, `python`, `desktop-file-utils`, `libarchive`, `binutils`) | Full `makepkg` (without `-s`/`-i`), `check()`, fakeroot, exact 3 packages (`!debug`), `.PKGINFO` versions/SONAME deps, disjoint ownership, systemd/D-Bus/Polkit permissions, loader links, zero RPATHs, desktop/PNG checks | `target/m5-packaging/arch-stage/{verification.log,packages/}` |

Neither script performs a real `pacman` transaction, live Polkit/PAM authorization, physical sensor capture, or suspend/resume testing.
