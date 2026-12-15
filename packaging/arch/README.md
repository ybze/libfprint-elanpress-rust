# Local Arch split packages

One reviewed build and one pacman transaction install the complete stack. Run in
an ordinary Arch shell, **not Nix**, after accepting the host-installation risks:

```sh
cd packaging/arch
makepkg -si
```

This command is for the user, not the isolated tests below. It replaces the
system libfprint/fprintd packages. Verify enrollment, different-finger rejection
and suspend/resume on your reader. See the [Arch guide](../../docs/m4-arch-integration.md)
for installation and package recovery. No install hooks, service enable/start
commands, PAM configuration or permission-relaxing polkit/udev rules are added.
Standard pacman/system hooks may reload installed metadata during a real install.

## Packages, versions and migration

All three split packages have the **package-set version `1.94.10.r2-1`**.
Arch split packages share `pkgver/pkgrel`; that version is not a claim that
fprintd upstream is 1.94.10. Its source and `provides` version remain 1.94.5.

| Package | Contents / relationships |
| --- | --- |
| `libfprint-elanpress-rust` | Rust-backed libfprint, headers, pkg-config, autosuspend hwdb; provides `libfprint=1.94.100` and `libfprint-2.so=2-64`, conflicts with `libfprint` |
| `fprintd-elanpress` | Patched fprintd 1.94.5, four standard CLI tools, PAM module, systemd/D-Bus/polkit files, translations and manuals; provides `fprintd=1.94.5`, conflicts with `fprintd`, depends on this exact lib package and SONAME |
| `elanpress-enroll-gui` | GUI, English desktop entry (`Exec=elanpress-enroll-gui`), legacy `elanpress-fp3-validate` and `elanpress-fprintd-import`; depends on both exact package-set versions |

`r2` upgrades the existing `1.94.10.r1` lib package **under the same name**.
Its three old `/usr/bin/elanpress-*` files now belong only to the GUI package.
Install/upgrade all three together (`makepkg -si` does this); pacman can transfer
ownership within that transaction. Do not install the GUI against the old r1
lib, force overwrites, or remove files manually. There is deliberately no
`conflicts` between the GUI and its lib dependency. Upgrading only the lib would
remove its old GUI files without installing their replacement.

The lib's `libfprint=1.94.100` compatibility provision is retained from M4, not
an upstream source version. Keep `provides=('libfprint=1.94.100' 'libfprint-2.so')`
in the recipe: makepkg derives the final `libfprint-2.so=2-64` from the installed
ELF64 SONAME. The fprintd SONAME dependency is similarly resolved by makepkg.

## Fixed sources and offline workspace

The recipe requires this local project tree, not just a standalone downloaded
PKGBUILD. `ELANPRESS_REPO_ROOT` defaults to `packaging/arch/../..`; set it when
copying the recipe elsewhere.

- libfprint: `filip-rs/libfprint` commit
  `157f5d68a5a9abe610a0841165fcd814ba4c3b3d` (1.94.10). The existing behavior is
  preserved: when `work/elanpress` exists its HEAD must match. Otherwise makepkg
  downloads the git source at that exact commit.
- fprintd: upstream 1.94.5, commit
  `b54a007ccf58ac0ae074c7151b223f35cbd17306`. If `work/fprintd-1.94.5` exists,
  `git archive` reads that exact commit object, regardless of HEAD/local edits.
  An absent object fails rather than falling back to the network. If the local
  directory is absent, makepkg downloads the freedesktop git source at the fixed
  commit; build checks object identity again. `SKIP` is only the VCS checksum.
- Both upstream copies remain read-only: no checkout/reset/fetch/build there.
  Patches apply only to clean archives in `$srcdir`. fprintd uses
  `patches/fprintd-1.94.5-elanpress.patch` with `-p1`.
- Only Cargo manifests, `crates/`, `driver/`, `tools/` are copied into the build
  workspace; never `private/`, `work/` or `target/`. Cargo uses
  `--offline --locked`, with zero crates.io dependencies. The local source and
  patches intentionally affect output: retain their reviewed revision/diff,
  toolchain versions, flags and `SOURCE_DATE_EPOCH` for reproducibility.
- libfprint retains the M4 Meson integration and staging diagnostic patch, with
  only `elanpress` enabled. No matching thresholds or behavior are changed here.
  fprintd links against the newly built library via a relocated private `.pc`
  file, not against the host's installed libfprint.

GUI compilation includes `fprintd_client.c` and `ELANPRESS_INSTALLED_BUILD=1`.
The installed Arch ELF binaries have no build-directory RPATH/RUNPATH (indeed
no rpaths). Nix-only M4 staging may retain immutable `/nix/store` dependency
rpaths. **Never install Nix stage artifacts on Arch.**

## Arch paths and security

- `/usr/lib/fprintd`, `/usr/bin/fprintd-{enroll,verify,list,delete}`
- `/usr/lib/security/pam_fprintd.so` (no `/etc/pam.d` changes)
- `/usr/lib/systemd/system/fprintd.service`: unchanged upstream sandbox,
  `StateDirectory=fprint`, `StateDirectoryMode=0700`
- `/usr/share/dbus-1/{system-services,system.d,interfaces}/`: standard activation,
  bus policy and interfaces, plus the Elanpress enrollment extension interface
- `/usr/share/polkit-1/actions/net.reactivated.fprint.device.policy`: upstream
  authorization defaults, no permissive override
- `/etc/fprintd.conf`, declared in `backup` so pacman preserves user changes
- `/usr/share/applications/elanpress-enroll-gui.desktop`

The legacy FP3 tools remain **development compatibility tools**, not the normal
desktop enrollment path. The GUI uses fprintd for normal enrollment. Headless
`--export-fp3`/`--validate-fp3` and the standalone validator retain strict
serialization, driver/device/finger and byte-exact round-trip checks. Installed
storage/export stays in the XDG app directory (or private/-only isolation inside
the repository), owned directories 0700 and single-link regular files 0600.
The GUI refuses root. Raw biometric data must never enter git.

`elanpress-fprintd-import --user USER --finger NAME --fp3 FILE [--state-dir DIR]
[--dry-run]` retains its old guards. Custom state directories are unprivileged,
offline-only and never call systemctl/getent. Only the default `/var/lib/fprint`
permits privileged service handling; it stops an active fprintd before atomic
publication and does not start it. Close clients to avoid D-Bus reactivation.
Dry-run writes nothing. A stale `.elanpress-import.lock` after interruption needs
administrator inspection; never use the importer as a concurrent writer.

## Isolated verification (no install, services, bus or hardware)

From the repository root, as an ordinary user:

```sh
./scripts/test-m4-packaging.sh  # offline Nix: existing lib/GUI/FP3 coverage
./scripts/test-m5-packaging.sh  # Arch host toolchain: three real package archives
```

Both scripts write only beneath `target/m5-packaging/`, never touch existing
`packaging/arch/{src,pkg,*.pkg.tar.*}`, never use sudo, and set bus addresses to
nonexistent staging sockets. Upstream tracked diffs are checked unchanged.

M4 invokes the shared production lib/GUI build and split package functions,
not the full fprintd build, so the original Nix environment needs neither PAM
nor polkit. It runs offline Rust tests, three libfprint unit suites, zero-warning
checks, ELF/SONAME/export checks, headless PNG, XDG storage, synthetic FP3
round-trips/permissions/dry-run and negative guards. It does not claim to build
or test the M5 daemon. Logs: `target/m5-packaging/m4-stage/verification.log`.

M5 copies the recipe into its own stage and runs **makepkg without `-s`/`-i`**,
including `check()`, fakeroot, stripping/compression and package metadata. Needs
Arch `base-devel` plus the recipe's `makedepends` already installed; additional
test tools: `python`, `desktop-file-utils`, `libarchive`, `binutils` (and git
upstream objects present for fully offline execution). Missing build dependencies
fail, never install themselves. Upstream fprintd may warn about missing optional
test-only `pam_wrapper`, `gi.repository.FPrint` or `pypamtest`; its integration
suite is deliberately not run by this recipe. Automatic debug splitting is
disabled so the result is exactly three packages. It verifies actual `.PKGINFO`,
exact package/SONAME dependencies/provisions, disjoint migrated GUI ownership,
standard daemon/CLI/PAM/config/man/interface paths, unchanged upstream
systemd/D-Bus/polkit permissions, loader links to the staged library, no rpaths,
and device-free desktop/PNG checks. Logs/packages:
`target/m5-packaging/arch-stage/{verification.log,packages/}`.

Neither test performs a pacman installation/upgrade transaction, fprintd daemon
or PAM integration tests, real authorization, biometric enrollment/verification,
or suspend/resume tests. Synthetic FP3 fixtures validate the container only.
A successful stage is not acceptance of production authentication reliability.
