# M3-3: guided enrollment and isolated verification

A C/GTK4 shell around the isolated M3-2 `elanpress` driver. No system installation,
fprintd, PAM, login/lock-screen integration, network service or crates.io additions.
Verification and enrollment connectivity remain strictly **>0.70**; C ABI v2
signatures and private template storage are unchanged.

## Build and preview (no hardware or display needed)

Run from the repository root:

```sh
# Fetch the pinned GTK closure once; do not update flake.lock.
nix develop -c pkg-config --modversion gtk4 cairo
nix develop --offline -c ./scripts/build-gui-isolated.sh
nix develop --offline -c target/gui/elanpress-enroll-gui --help
nix develop --offline -c target/gui/elanpress-enroll-gui \
  --demo-render target/gui/demo-preview.png
nix develop --offline -c target/gui/elanpress-enroll-gui \
  --demo-render-retry target/gui/demo-retry-preview.png
```

The shell includes GTK4, Cairo, Pango and desktop GSettings schemas for Wayland /
Hyprland. `--demo-render` does **not** initialize GTK, construct an `FpContext`,
enumerate devices or access USB. It renders synthetic 8/12 telemetry and an
80x48 coverage image through real `FpPrint`/`FpImage` objects. Its parent output
directory must exist. Only these **synthetic** PNGs may live outside `private/`.

For an interactive simulation, manually run (not part of automated verification):

```sh
./scripts/run-enroll-gui.sh --demo-window
```

This steps PREPARING / PLACE / HOLD STILL / LIFT through 12 synthetic stages, then
enables a simulated Test Verify. It never constructs a device context or reads/writes
print storage. The script skips even sysfs/ACL inspection for demo/help modes.

## Live enrollment and single-press test (manual, opt-in only)

**These commands access real hardware.** Do not use them for offline validation.

```sh
./scripts/run-enroll-gui.sh --finger right-middle
./scripts/run-enroll-gui.sh --verify --finger right-middle
# Optional alternative private dictionary:
./scripts/run-enroll-gui.sh --storage private/gui-enroll/another.variant
```

All ten `left-*` / `right-*` thumb, index, middle, ring and little fingers are
supported. Startup shows **Preparing sensor — keep finger off... / KEEP CLEAR**
until the driver reports NEEDED after calibration, LED and active background.
Then it immediately shows PLACE FINGER. During capture NEEDED|PRESENT means HOLD
STILL, PRESENT alone means LIFT FINGER; ten clear frames return to PLACE.

Scans 1–3 reinforce the center: **Place center of finger / Rest naturally and hold
~0.5s**. Scans 4–12 expand coverage: fully lift, shift ~2mm or tilt slightly,
keeping overlap. The glowing sector is an **uncovered map target, NOT a physical
slide direction**; no inverted motion arrows are drawn. The nine zones show
sector coverage;
the heatmap is the actual 80x48 progress image. The rotated outline shows the
last accepted **150x52** sensor footprint in the driver's centered 320x192 canvas
(four canvas pixels per grid cell). Sector fill and accepted stage count are
separate measures; coverage percentage is not a match score. The full 80×48 grid
uses 3 display px/cell (240×144); the 320×192 canvas and last accepted sensor
outline share exactly 0.75 scale, without the decorative finger clipping them.
Labels sit outside the target arc. Guidance is bright cyan on acceptance and
**always visible in amber on retry**. A Retry #N badge and high-contrast status
pill remain distinct. Every completed press pulses, accept or retry.
Retry explanations remain readable through lift/PLACE/HOLD until the next press
completes; only the transient amber border clears on PLACE.

After **12** accepted stages and successful private storage, select **Test Verify**
for a single-press match/no-match test in the same window. Repeat with Test Verify,
or select **Re-enroll** to replace that finger only after successful enrollment.
An unsuccessful re-enrollment leaves the old on-disk dictionary intact. Quality
retries are not reported as matches. Neither success nor failure unlocks anything.
Cancel / Close, window close, SIGINT and SIGTERM cancel the active operation,
wait for its completion, then asynchronously close the device before quitting.

The launcher refuses root and checks read/write ACLs on `04f3:0c4d`; if missing,
it prints the exact per-node `sudo setfacl -m u:<uid>:rw /dev/bus/usb/BBB/DDD`
command. It **never runs sudo or modifies permissions itself**. It exports only
`FP_DRIVERS_ALLOWLIST=elanpress` and the local libfprint library directory.

## Storage and isolation

Default: `private/gui-enroll/test-storage.variant`, relative to repository root.
The launcher changes to that root; when invoking the binary directly, run there
as well. Absolute storage paths must also be beneath `$PWD/private/`. Validation
happens **before any device enumeration**. No root override exists.

- `umask 077`; owned parent directories are created/secured to `0700`.
- Reject outside paths, `.` / `..`, empty components and symlinks at every
  private path component. Existing storage must be an owned, single-link,
  regular `0600` file; FIFOs, hard links and permissive files are rejected.
- Descriptor-relative `openat(O_NOFOLLOW)` traversal and reads, bounded to 16 MiB;
  untrusted malformed dictionaries are rejected, never silently overwritten.
- Save merges the existing dictionary and writes a unique `0600` temporary in
  its parent, fully writes and `fsync`s it, then `renameat`s and `fsync`s the
  directory. Failed temporary files are removed. There is no multi-writer merge
  lock: run only one enrollment writer per dictionary at a time.
- Exact upstream `examples/storage.c` schema: binary `a{sv}` (`GVariantDict`),
  key `<driver>/<device-id>/<finger hex>`, value `ay` containing an `FP3` print.
  Final M3-2 v2 template payloads are preserved; progress telemetry is never saved.
  Other fingers' dictionary entries are retained.

To use upstream `examples/verify` later, launch its isolated executable with
`private/gui-enroll/` as the working directory: upstream hardcodes
`test-storage.variant` and may save `verify.pgm` there. This keeps both templates
and any example-generated biometric image in `private/`. Do not run an example
from a public working directory or copy its data outside `private/`. No real
image, print or telemetry is exported by the GUI preview controls. Keep any
manual screenshots or diagnostic logs from live sessions in `private/` too.

## Structure and verification

`tools/elanpress-enroll-gui/`:

- `gui_state.[ch]`: GLib/libfprint parsing and phase/prompt state, no GTK.
- `storage_helper.[ch]`: private storage and upstream-compatible serialization.
- `gui_render.[ch]`: Cairo + Pango only, no GTK; resizable dark-slate canvas,
  nine zones, coverage heatmap, pose, guidance, progress and status text.
- `demo.[ch]`: synthetic telemetry/image fixture, no context/device creation.
  Only this fixture needs pinned libfprint private structs to attach an image;
  production parsing and storage use public accessors/properties.
- `main.c`: GTK4 widgets, async libfprint callbacks, buttons and cancellation.

`./scripts/build-gui-isolated.sh` builds to `target/gui/` with
`gcc -Wall -Wextra -Werror`, explicitly linking and embedding an rpath for
`work/elanpress/build-rust-nix/libfprint/libfprint-2.so`. It builds M3-2 locally if
missing; there is no install step. Five `tests/test-gui-state.c` suites run both
normally and under ASan/UBSan with leak detection (state/storage/fixture code is
instrumented; upstream libfprint and the Rust static library are not):

1. Real FpPrint/FpImage telemetry, all sectors/pose/grid, malformed payloads.
2. All nine retry tokens, stripped tags, missing/unknown/malformed/long messages.
3. PREPARING→ENROLLING/VERIFYING, PLACE/HOLD/LIFT/NONE, persistent retry text,
   border reset, feedback timestamps and terminal-phase finger statuses.
4. Root refusal (test-only wrapped `geteuid`), traversal/link/type/mode guards,
   atomic replacement, multi-entry dictionary and genuine synthetic Rust
   `EPTPL001` -> `FP3` roundtrip through the exact example-reader schema.
5. Subprocess headless render with DISPLAY/WAYLAND_DISPLAY unset; PNG signature,
   nonempty data and 640x520 IHDR.

The script renders both `target/gui/demo-preview.png` (accepted) and
`target/gui/demo-retry-preview.png` (amber guidance + retry count), visually
inspected without hardware, and checks `ldd` resolves
libfprint to the local M3-2 library, not a system libfprint.

Verified: online pinned Nix fetch then offline shell; GTK **4.24.1**, Cairo
**1.18.6**; **57 Rust tests**, clippy `-D warnings`, `cargo fmt --check`; strict C
build and **5/5 tests in both runs**, with no sanitizer/leak findings; valid
640x520 PNG and local libfprint linkage. `flake.lock` is unchanged. No physical
USB access, interactive display, system auth changes, installation or commit was
performed. Hardware cancellation/LED behavior, interactive Wayland behavior and
real enrollment/verification accuracy still require manual acceptance; this is
not a claim of authentication readiness (see `docs/m3-driver.md`).
