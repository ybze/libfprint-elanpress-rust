# M3-3: guided enrollment and isolated verification

A C/GTK4 shell around the isolated M3-2 `elanpress` driver. No system installation,
fprintd, PAM, login/lock-screen integration, network service or crates.io additions.
Verification remains strictly **>0.70**; enrollment accepts clean disconnected regions; C ABI v2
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
nix develop --offline -c target/gui/elanpress-enroll-gui \
  --demo-render-complete target/gui/demo-complete-preview.png
```

The shell includes GTK4, Cairo, Pango and desktop GSettings schemas for Wayland /
Hyprland. `--demo-render` does **not** initialize GTK, construct an `FpContext`,
enumerate devices or access USB. It renders synthetic coverage-driven (`target=0`) telemetry and an
80x48 coverage image through real `FpPrint`/`FpImage` objects. Its parent output
directory must exist. Only these **synthetic** PNGs may live outside `private/`.

For an interactive simulation, manually run (not part of automated verification):

```sh
./scripts/run-enroll-gui.sh --demo-window
```

This steps PREPARING / PLACE / HOLD STILL / LIFT through ten synthetic presses, then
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
supported. Startup shows **Preparing sensor / Keep your finger off the sensor for a moment / KEEP CLEAR**
until the driver reports NEEDED after calibration, LED and active background.
Then it immediately shows PLACE FINGER. During capture NEEDED|PRESENT means HOLD
STILL, PRESENT alone means LIFT FINGER; ten clear frames return to PLACE.

Coverage-driven enrollment has no fixed scan-count wording. `target_stages=0`
(or libfprint `nr_enroll_stages=100`) selects the same thresholds and percentage
formula as the core/adapter via **`driver/elanpress/elanpress-coverage.h`** and the
generated Rust constants. Actual accepted count comes from telemetry, **never**
from the percentage callback argument. The header reads e.g. **70% covered ·
6 / 9 areas lit**; the bar follows PercentComplete/100. Before Completed it stays
below 100%; successful completion reaches 100%. Explicit legacy fixed-target
telemetry still renders scan-count progress.

Until the Center is lit (**fill >=0.70 and >=2 accepted core presses**), show
**Lift and rest your finger / Press the center of your finger to light up the
core**. With dark outer sectors, show **Light up the remaining dim areas / Shift
or tilt your finger to cover the highlighted region**. If 9/9 are lit before ten
patches, show **Almost done — one more tap / Rest your finger once more to
finalize**. No overlap is required for a quality tap.

The canvas is a **vertical fingertip fingerprint**, eleven smooth curved ridge
contours clipped inside an anatomical oval. Its inner core and eight outer
segments truthfully encode the nine `sector_fill` values: outer ridges remain
dim slate **#2b384c below 0.35**, and switch to crisp luminous cyan **#22d3ee at
>=0.35**. The core lights partially while filling and becomes full emerald
**#10b981 at >=0.70** (and two accepted presses). A soft pulsing sky-blue halo
highlights the next dark region, amber on retry. There are **no compass letters,
motion arrows or rotated rectangular sensor outline**. The 80×48 density texture
is a subtle clipped glow, not a calibrated physical reconstruction. Disconnected
masks have nominal guided positions.

Retry #N and the separate PLACE/HOLD/LIFT status pill stay visible; exact friendly
reason text persists across lift and subsequent placement until the next completed
press. Full-coverage completion makes every ridge bright emerald with a checkmark
and **All set! Full fingerprint covered / Click Test Verify below to try
unlocking**. At the 24-patch safety ceiling the UI reports completion (100%) but
**does not invent 9/9 lit areas**: remaining ridges stay dim and the detail says
**Enrollment limit reached. Some areas remain dim; test your print or enroll
again.** Verify shows
full emerald **Matched!**, or red/amber feedback **Not recognized — try again**.
The isolated tool never actually unlocks the system.

After **9/9 lit + >=10 accepted patches** (or the 24-patch ceiling) and successful private storage, select **Test Verify**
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
For complete numerical diagnostics (manual hardware sessions only):

```sh
umask 077
G_MESSAGES_DEBUG=libfprint ./scripts/run-enroll-gui.sh --finger right-middle \
  > private/gui-enroll/live-debug.log 2>&1
```

The driver explicitly uses `G_LOG_DOMAIN="libfprint"`; GLib `g_debug` writes to
**stdout**, hence `2>&1` is required to capture both streams. No raw pixels are logged.
The launcher documents this environment switch instead of adding a log-path flag.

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
  eleven fingerprint contours, nine region fills, density glow, guidance, progress and status text.
- `demo.[ch]`: synthetic telemetry/image fixture, no context/device creation.
  Only this fixture needs pinned libfprint private structs to attach an image;
  production parsing and storage use public accessors/properties.
- `main.c`: GTK4 widgets, async libfprint callbacks, buttons and cancellation.

`./scripts/build-gui-isolated.sh` builds to `target/gui/` with
`gcc -Wall -Wextra -Werror`, explicitly linking and embedding an rpath for
`work/elanpress/build-rust-nix/libfprint/libfprint-2.so`. It builds M3-2 locally if
missing; there is no install step. Six `tests/test-gui-state.c` suites run both
normally and under ASan/UBSan with leak detection (state/storage/fixture code is
instrumented; upstream libfprint and the Rust static library are not):

1. Real FpPrint/FpImage telemetry, all sectors/pose/grid, malformed payloads.
2. All nine retry tokens, stripped tags, missing/unknown/malformed/long messages.
3. PREPARING→ENROLLING/VERIFYING, PLACE/HOLD/LIFT/NONE, persistent retry text,
   border reset, feedback timestamps and terminal-phase finger statuses.
4. Root refusal (test-only wrapped `geteuid`), traversal/link/type/mode guards,
   atomic replacement, multi-entry dictionary and genuine synthetic Rust
   `EPTPL001` -> `FP3` roundtrip through the exact example-reader schema.
5. Coverage mode via target 0/100, monotonic progress, exact f32 threshold
   boundaries, two-press Center floor, 98% at nine fully covered patches,
   99% before completion, 100% afterwards, reinforcement and truthful cap feedback.
6. Subprocess headless render with DISPLAY/WAYLAND_DISPLAY unset; PNG signature,
   nonempty data and 640x520 IHDR for all three preview modes.

The script renders `target/gui/demo-preview.png` (70%, 6/9 lit),
`target/gui/demo-retry-preview.png` (amber halo + Retry #1 + PLACE FINGER), and
`target/gui/demo-complete-preview.png` (100%, 9/9 lit, emerald + checkmark), visually
inspected without hardware, and checks `ldd` resolves
libfprint to the local M3-2 library, not a system libfprint.

Verified in the offline pinned Nix shell; GTK **4.24.1**, Cairo
**1.18.6**; **62 Rust tests**, clippy `-D warnings`, `cargo fmt --check`; strict C
build and **6/6 tests in both runs**, with no sanitizer/leak findings; valid
640x520 PNGs (all three regenerated and visually inspected) and local libfprint linkage.
Offline log: `private/coverage-gui-build.txt` (0600). `flake.lock` is unchanged. No physical
USB access, interactive display, system auth changes, installation or commit was
performed. Hardware cancellation/LED behavior, interactive Wayland behavior and
real enrollment/verification accuracy still require manual acceptance; this is
not a claim of authentication readiness (see `docs/m3-driver.md`).
