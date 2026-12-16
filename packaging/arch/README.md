<div align="center">

# Arch Linux Split Packages

**English** · [简体中文](README.zh-CN.md)

</div>

Builds and installs the `libfprint` driver, patched `fprintd` daemon, and GTK4 enrollment GUI in a single `pacman` transaction.

## Build and install

Run in a regular Arch shell (**not Nix**) after reviewing host-installation risks:

```bash
cd packaging/arch
makepkg -si
```

This replaces the system `libfprint` and `fprintd` packages. No install hooks, service enable/start commands, PAM rules, or relaxed Polkit/udev rules are shipped (standard pacman/system hooks may still reload installed metadata). Verify enrollment, different-finger rejection, and suspend/resume on your reader.

See [`docs/m4-arch-integration.md`](../../docs/m4-arch-integration.md) for upgrade, enrollment, and package rollback instructions.

## Package set and upgrade path

All three split packages share package-set version **`1.94.10.r2-1`**. Arch split packages share `pkgver`/`pkgrel`, so `1.94.10.r2` does not mean upstream `fprintd` is 1.94.10 — its source and `provides` version remain `1.94.5`.

| Package | Contents | Relationships |
| --- | --- | --- |
| `libfprint-elanpress-rust` | Rust-backed `libfprint` (`elanpress` driver only), headers, `pkg-config`, autosuspend `hwdb` | Provides `libfprint=1.94.100`, `libfprint-2.so=2-64`; conflicts with `libfprint` |
| `fprintd-elanpress` | Patched `fprintd` 1.94.5, CLI tools, `pam_fprintd.so`, systemd/D-Bus/Polkit files, translations, man pages | Provides `fprintd=1.94.5`; conflicts with `fprintd`; depends on exact `libfprint-elanpress-rust` version + SONAME |
| `elanpress-enroll-gui` | GTK4 GUI, desktop entry (`Exec=elanpress-enroll-gui`), legacy `elanpress-fp3-validate`, `elanpress-fprintd-import` | Depends on exact versions of both `libfprint-elanpress-rust` and `fprintd-elanpress` |

**Upgrading from `1.94.10.r1-1`**:
- `r2` replaces the earlier all-in-one `libfprint-elanpress-rust` package under the same name, moving `/usr/bin/elanpress-*` into `elanpress-enroll-gui`.
- Install or upgrade all three packages together (`makepkg -si` does this) so pacman transfers file ownership atomically.
- Do not install `elanpress-enroll-gui` against `r1`, force overwrites, or delete files manually. Upgrading only `libfprint-elanpress-rust` would remove the old GUI binaries without installing the new GUI package.
- Keep `provides=('libfprint=1.94.100' 'libfprint-2.so')` in `PKGBUILD`: `libfprint=1.94.100` preserves compatibility with `v0.1.0` (`1.94.10.r1-1`), and `makepkg` resolves `libfprint-2.so=2-64` from the built ELF64 SONAME automatically.

## Pinned sources and offline build

`PKGBUILD` builds from this repository tree (not as a standalone downloaded file). `ELANPRESS_REPO_ROOT` defaults to `packaging/arch/../..`; set it if you copy `PKGBUILD` elsewhere.

| Upstream | Pinned commit | Local checkout behavior |
| --- | --- | --- |
| [`filip-rs/libfprint`](https://github.com/filip-rs/libfprint) (`1.94.10`) | `157f5d68a5a9abe610a0841165fcd814ba4c3b3d` | Uses `work/elanpress` if present (HEAD must match exactly); otherwise fetches that commit |
| [`freedesktop/fprintd`](https://gitlab.freedesktop.org/libfprint/fprintd) (`v1.94.5`) | `b54a007ccf58ac0ae074c7151b223f35cbd17306` | Archives the exact commit object from `work/fprintd-1.94.5` if present (fails if missing, no silent network fallback); otherwise fetches that commit |

Build hygiene:
- Both local upstream trees stay read-only; patches apply only to clean archives inside `$srcdir` (`patches/fprintd-1.94.5-elanpress.patch` with `-p1`, plus `driver/elanpress/meson-integration.patch` and `staging-build.patch`).
- Only `Cargo.toml`, `Cargo.lock`, `crates/`, `driver/`, and `tools/` are copied into `$srcdir/workspace` — never `private/`, `work/`, or `target/`.
- Cargo runs with `--offline --locked` (zero crates.io dependencies).
- `fprintd` links against the freshly built `libfprint` via a relocated `.pc` file, never the host's installed `libfprint`.
- `elanpress-enroll-gui` compiles with `fprintd_client.c` and `ELANPRESS_INSTALLED_BUILD=1`. Arch ELF binaries have no RPATH/RUNPATH. **Never install Nix staging artifacts on Arch** (they may contain `/nix/store` rpaths).

## Installed paths and security model

- `/usr/lib/fprintd`, `/usr/bin/fprintd-{enroll,verify,list,delete}`
- `/usr/lib/security/pam_fprintd.so` (no `/etc/pam.d` changes)
- `/usr/lib/systemd/system/fprintd.service` (upstream sandbox, `StateDirectory=fprint`, `StateDirectoryMode=0700`)
- `/usr/share/dbus-1/{system-services,system.d,interfaces}/` (standard activation/policy/interfaces plus `io.github.ybze.Elanpress.Enrollment1`)
- `/usr/share/polkit-1/actions/net.reactivated.fprint.device.policy` (upstream defaults, no permissive override)
- `/etc/fprintd.conf` (listed in `backup` so pacman keeps local edits)
- `/usr/share/applications/elanpress-enroll-gui.desktop`

## Legacy FP3 tools and finger mappings

Normal desktop enrollment goes through `fprintd`. The direct-USB storage and FP3 tools remain installed only for development and compatibility:

- `elanpress-enroll-gui --export-fp3` / `--validate-fp3` and `elanpress-fp3-validate` run headless and enforce driver, device, finger, and byte-exact serialization round-trip checks.
- Installed local storage lives in `${XDG_DATA_HOME:-$HOME/.local/share}/elanpress-enroll-gui/` (or `private/` inside a repo checkout), with `0700` directories and single-link `0600` regular files. The GUI refuses to run as root.
- `elanpress-fprintd-import --user USER --finger NAME --fp3 FILE [--state-dir DIR] [--dry-run]`:
  - Custom `--state-dir` is unprivileged and offline-only (never calls `systemctl` or `getent`).
  - Default `/var/lib/fprint` requires root, stops an active `fprintd` before atomic publication, and leaves it stopped (next D-Bus call reactivates it).
  - `--dry-run` writes nothing. If an interrupted run leaves `.elanpress-import.lock`, inspect it manually; never run concurrent imports.

### Finger slot mappings

`fprintd` stores templates at `/var/lib/fprint/<user>/elanpress/0/<hex>`. Note that GUI/importer names omit the `-finger` suffix used by `fprintd-verify` / `fprintd-enroll` (except thumbs):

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

## Isolated packaging checks

From the repository root, as an ordinary user (no `sudo`, no system install, no host bus or hardware access):

```bash
./scripts/test-m4-packaging.sh   # Offline Nix: libfprint, GUI, and FP3 bridge checks
./scripts/test-m5-packaging.sh   # Arch host toolchain: builds and audits all 3 .pkg.tar.* archives
```

Both scripts write only under `target/m5-packaging/`, leave `packaging/arch/{src,pkg,*.pkg.tar.*}` untouched, point D-Bus variables to nonexistent sockets, and verify that upstream git working trees are clean.

| Script | Environment | What it checks | Output |
| --- | --- | --- | --- |
| `test-m4-packaging.sh` | Offline Nix | Rust tests, `libfprint` unit suites, `-Werror` builds, ELF/SONAME/symbol hygiene, headless PNG palettes, XDG storage guards, synthetic FP3 round-trips and negative guards (does not build `fprintd`) | `target/m5-packaging/m4-stage/verification.log` |
| `test-m5-packaging.sh` | Arch host (`base-devel`, PKGBUILD `makedepends`, `python`, `desktop-file-utils`, `libarchive`, `binutils`) | Full `makepkg` (without `-s`/`-i`), `check()`, fakeroot, exact 3-package output (`!debug`), `.PKGINFO` versions/provides/SONAME deps, disjoint file ownership, systemd/D-Bus/Polkit permissions, loader linkage, zero RPATHs, desktop/PNG checks | `target/m5-packaging/arch-stage/{verification.log,packages/}` |

Neither script performs a real `pacman` transaction, live Polkit/PAM authorization, physical sensor capture, or suspend/resume testing.
