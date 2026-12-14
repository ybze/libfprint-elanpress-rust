# Local Arch package

**Nothing here installs automatically.** For the manual, reversible Arch +
Hyprland/hyprlock/greetd/polkit procedure, see
[`docs/m4-arch-integration.md`](../../docs/m4-arch-integration.md).
No PAM configuration, USB permission rules, service units or install hooks ship.
The optional desktop entry is deliberately omitted: enrollment is CLI-selected.

## Sources and reproducibility

Run `makepkg` from this directory in an ordinary Arch shell (not Nix).
`ELANPRESS_REPO_ROOT` defaults to this directory's `../..`; set it explicitly when
using another checkout. The recipe requires the local workspace source tree;
it is not an independently downloadable AUR source package.

- Exact upstream: `filip-rs/libfprint` commit
  `157f5d68a5a9abe610a0841165fcd814ba4c3b3d` (upstream version 1.94.10).
- If `work/elanpress` exists, its **HEAD must match**. No fetch/reset/checkout is
  performed there. An unexpected or incomplete checkout fails, never silently
  uses the network. `git archive` takes committed upstream content, ignoring
  local driver/Meson edits and build products.
- Otherwise makepkg downloads
  `git+https://github.com/filip-rs/libfprint.git#commit=157f5d68a5a9abe610a0841165fcd814ba4c3b3d`.
  Git's pinned object identity is verified again before building (`SKIP` is for
  the VCS checksum, not the commit check). Only this source acquisition may need
  network; Cargo always uses `--offline --locked` with zero crates.io packages.
- The recipe snapshots **only** Cargo manifests, `crates/`, `driver/`, `tools/`
  into `$srcdir/workspace`; it never copies `private/`, `work/` or `target/`.
  Build/check artifacts remain under `$srcdir`. Use identical reviewed local
  source contents, toolchain/Arch package versions, build flags and
  `SOURCE_DATE_EPOCH` when reproducing a package. Local uncommitted source edits
  intentionally affect the result: record the repository revision and diff.
- All patches apply to a clean archive in `$srcdir/libfprint-src`, never to
  `work/elanpress`. `meson-integration.patch` links the offline Rust archive.
  `staging-build.patch` changes two expected upstream configuration warnings to
  informational messages (explicit hwdb alongside systemd and intentionally
  disabled introspection/hardware tests), and deletes an unused NBIS counter
  that GCC 16 diagnoses. It changes no matching/driver behavior or thresholds.

The prefix is `/usr`, libdir `lib`, only `elanpress` is enabled, introspection,
docs, installed tests and udev access rules are disabled; autosuspend hwdb is
explicitly enabled at `/usr/lib/udev/hwdb.d`. The installed GUI is built with
`ELANPRESS_INSTALLED_BUILD=1` and **no build-directory rpath**. Arch gets no GUI
rpath at all. Nix-only staging links immutable `/nix/store` dependencies, while
removing wrapper-injected source/output/build paths. Do **not** install the
Nix-built stage on Arch; rebuild with makepkg in the Arch environment.

## fprintd dependencies: both names matter

Arch fprintd `1.94.5-2` requires **`libfprint` and `libfprint-2.so=2-64`**, in
addition to dbus/glib2/glibc/libgcc/pam/polkit/systemd/systemd-libs. The recipe has:

```bash
provides=('libfprint=1.94.100' 'libfprint-2.so')
conflicts=('libfprint')
```

The first is a compatibility provision, not a claim that the source is upstream
1.94.100. The second is intentionally **unversioned in PKGBUILD**:
[Arch PKGBUILD(5), provides](https://man.archlinux.org/man/PKGBUILD.5.en)
specifies that makepkg finds `.so` provisions in the built package and appends
the library version automatically; manually appending a version disables that
detection. Our packaged ELF64 `usr/lib/libfprint-2.so.2` has SONAME
`libfprint-2.so.2`, so makepkg emits **`libfprint-2.so=2-64`** in `.PKGINFO`.
Do not confuse unversioned `.SRCINFO` input with final `.PKGINFO` output, or use
`libfprint-2.so=2` (missing ELF class). Both provisions are needed.
After a manual makepkg build, inspect the package without installing:

```sh
bsdtar -xOf libfprint-elanpress-rust-*.pkg.tar.zst .PKGINFO
```

Check for both `provides = libfprint=1.94.100` and
`provides = libfprint-2.so=2-64`. Offline Nix staging verifies the exact ELF64
SONAME from which makepkg derives this provision; it does not run makepkg's
fakeroot/archive/pacman transaction or claim to test host fprintd.

## FP3 bridge and security

Exact `FpFinger` enum in pinned `libfprint/fp-print.h` (one lowercase `%x` digit):

| Finger | Hex | Finger | Hex |
|---|---|---|---|
| left-thumb | 1 | right-thumb | 6 |
| left-index | 2 | right-index | 7 |
| left-middle | 3 | right-middle | 8 |
| left-ring | 4 | right-ring | 9 |
| left-little | 5 | right-little | a |

`elanpress-enroll-gui --storage PATH --finger NAME --export-fp3 OUTPUT` is
headless and device-free. It checks dictionary normal form, FP3 magic,
`driver=elanpress`, `device_id=0`, exact finger, and byte-exact libfprint
serialization. Atomic export shares storage's no-root/no-symlink/no-traversal,
owned-directory 0700, owned/single-link regular-file 0600 and fsync guards.
The stdout result is one metadata-only key=value line. Whitespace in output
paths/usernames is refused to keep that format unambiguous. Installed absolute
storage/export paths are confined to the XDG application directory; repository
and relative paths retain private/-only isolation. No concurrent dictionary
writers are supported. Real data stays in ignored private/ in the repo, or in
the installed XDG directory outside it; never add it to git.

```text
elanpress-fprintd-import --user USER --finger NAME --fp3 FILE [--state-dir DIR] [--dry-run]
```

The importer requires a lowercase POSIX-style username (max 32 characters),
regular non-symlink/single-link input, 64 bytes–4 MiB and exact FP3 magic. The
packaged read-only `elanpress-fp3-validate FILE HEX` deserializes, checks identity
and finger and byte-exact reserialization, including on the private publication
snapshot. It can run as root **only because it reads files and never writes,
initializes GTK, creates FpContext or accesses a device**. The GUI still refuses
root. The GUI's `--validate-fp3 FILE --finger NAME` is a non-root fallback if only
the GUI is available. If neither validator exists, a standalone copied importer
can check only size/magic/path safety; install/use the complete package for full
validation. No raw bytes are printed.

Only the exact default `/var/lib/fprint` destination permits root/service
operations. Production requires getent user existence, root, trusted ancestors,
root:root 0700 destination directories and 0600 print files. It stops an active
fprintd immediately before atomic publication; it does not start the service.
A custom state directory is **unprivileged-only**, never calls systemctl or
getent, and is for offline testing. Dry-run validates without creating any files
or stopping services. A mkdir lock serializes import writers; interrupted
SIGKILL/power loss can leave `.elanpress-import.lock` for an administrator to
inspect/remove before retrying. Fingerprint operations must not race an import;
close clients first to prevent a new D-Bus activation during publication.

Path checks refuse symlinks along source/destination paths and writable/untrusted
destination ancestors (except root-owned sticky dirs such as `/tmp`). Destination
subtrees must belong to the importer UID. As with shell-based administration,
concurrent hostile writers with that same UID are outside the trust boundary.
The explicit `--user` selects the account; FP3's informational username does not
select the destination. Existing other fingers are not removed.

## Fully offline verification

From the repository root:

```sh
nix develop --offline -c cargo test --workspace --offline
nix develop --offline -c cargo clippy --workspace --all-targets --offline -- -D warnings
nix develop --offline -c cargo fmt --check
./scripts/build-gui-isolated.sh
./scripts/test-m4-packaging.sh
```

The staging script runs the **actual PKGBUILD build/check/package functions**,
not a divergent implementation. Everything it writes (including temporary files,
caches, synthetic FP3/dictionaries, PNG and logs) is in ignored
`target/m4-stage/`. It checks zero build warnings, three upstream unit suites,
SONAME/ELF64, zero exported Rust symbols, rpaths, pkg-config, hwdb `04F3:0C4D`, a
520×504 headless PNG, installed default XDG storage, byte-exact FP3 imports at
`synthetic/elanpress/0/{8,a}`, permissions, dry-run and negative guards.
Synthetic raw FpPrint fixtures prove the **container format**, not usable
biometric enrollment or PAM authentication. No hardware tests run. The original
work checkout's tracked diff is checked unchanged; no host installation occurs.

Verified offline: **64/64 Rust tests**, clippy with `-D warnings`, fmt check;
**7/7 GUI suites** normally and with ASan/UBSan/leak detection; **3/3 upstream
unit suites**, full staging assertions and **zero build/configuration warnings**.
Logs: `target/m4-rust-verification.log`, `target/gui/m4-verification.log`,
`target/m4-stage/verification.log`.
