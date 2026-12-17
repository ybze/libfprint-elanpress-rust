# GTK4 guided enrollment UI

Native light-mode C/GTK4/Cairo enrollment app. Installed builds talk to
`fprintd-elanpress` over the system D-Bus (see [m5-fprintd.md](m5-fprintd.md));
isolated project builds and `--direct` talk to `libfprint` directly with private
storage. Both modes share the same canvas, state machine, coverage telemetry,
and strict **score > 0.70** verification threshold.

## Offline verification and previews

```sh
nix develop --offline -c ./scripts/build-gui-isolated.sh
nix develop --offline -c cargo test --workspace --offline
```

Verified: zero-warning `gcc -Wall -Wextra -Werror` build; GUI state test suites
pass normally and under ASan/UBSan/leak detection; `ldd` resolves the local
`work/elanpress/build-rust-nix/libfprint/libfprint-2.so`; **64/64 Rust tests**.
Rust/upstream libraries and the PNG-rendering subprocess are not sanitizer-instrumented.
The script verifies PNG IHDR dimensions, exact light background (`#F9FAFB`), and
state palettes across all four **520×504 synthetic canvas previews**:

| Path | State |
| --- | --- |
| `target/gui/demo-preview.png` | “Lift and touch again”; expanding green center (`#16A34A`), blue target halo (`#0067C0`), cool-gray outer ridges |
| `target/gui/demo-outer-preview.png` | “Now try another angle”; green enrolled core and edges, blue target band and outward chevron |
| `target/gui/demo-retry-preview.png` | “Move your finger slightly”; amber title, target wash, chevron, and progress bar |
| `target/gui/demo-complete-preview.png` | “All set!”; green fingerprint, white check badge, “Fingerprint saved” |

Flags: `--demo-render`, `--demo-render-outer`, `--demo-render-retry`, and
`--demo-render-complete`, each followed by a PNG path. These paths initialize
neither GTK/display nor `FpContext`/device enumeration, and the launcher bypasses
USB/sysfs inspection for demos. `--demo-window` opens an optional synthetic
animation without hardware. Only synthetic previews may live outside `private/`;
real biometric screenshots, frames, templates, and logs must remain inside it.

## Light desktop design

Window content defaults to **520×560**: a 504 px canvas and a 56 px white footer
with an `#E5E7EB` top hairline. One unified `#F9FAFB` light surface with centered
typography and high-contrast ridge states. Centered 440 px header: 22 px bold
title at `y = 28`, 14 px secondary subtitle at `y = 62` (up to two lines). Titles
reflect preparing, first touch, repeat touch, edge phase, retry reason, and
verify result.

The hero at **(260, 248)** draws eleven smooth, tangent-continuous 3 px cubic
ridge loops with subtly asymmetric arches, rounded bases, and three short outer
ridge breaks. Radii are approximately **76×104**. Unscanned ridges are `#CBD5E1`;
enrolled core and credited edge bands are **green (`#16A34A`)**. Core clip radii
`26×36` expand with accepted fill (`0.35 + 0.65 * fill`). Four cardinal quadrants
share three elliptical depth bands (`rx = 26 / 43 / 60 / 78`,
`ry = 36 / 59 / 82 / 106`). Only the currently guided unfilled band receives a
soft `#DBEAFE` wash and pulsing blue ridges; a small outward `#0067C0` chevron
sits 14 px outside that cardinal edge. Center guidance uses a soft core wash
with no arrow.

`GuiRetryReason` parses exact `reason=duplicate/low-contact/too-short/blurry`
tokens from the trailing `[guidance=... reason=...]` tag (or `RetryReasonChanged`
over D-Bus in `fprintd` mode). Respective titles are “Move your finger slightly”,
“Press a bit firmer”, “Hold a moment longer”, and “Hold your finger still”.
Unknown or missing reasons fall back to “Try again” and a cleaned, UTF-8-safe
explanation. Retry titles and live cues use `#B45309`, target wash `#FEF3C7`,
and target ridges/chevron/bar `#D97706`. Retry explanations survive lift until the
next accepted press. Monotonic `progress_us` drives a 280 ms green acceptance
ring and 350 ms eased progress bar; independent `retry_us` drives a 280 ms damped
horizontal micro-shake. Static previews show settled feedback.

Live action at `y = 394` is a small dot plus 15 px semibold guidance: keep clear,
place, hold, lift (or lift then adjust), fingerprint saved, match confirmed, or
not recognized. The **260×5** bar at `y = 438` has an `#E5E7EB` track and
blue/amber/green fill; it is hidden throughout verification. Complete/match ridges
and check badge are `#16A34A`, titles `#15803D`; no-match/error ridges `#DC2626`,
titles `#B91C1C`. Completion green means the template was saved, not measured
anatomical coverage: the defensive cap warning remains and telemetry is never
fabricated.

Footer: in installed `fprintd` mode, a ten-finger selector sits on the left with
**Enroll**, **Test Verify**, and **Close** on the right. In isolated direct mode,
muted 12 px `<finger_name> · Isolated test` sits on the left with **Re-enroll**,
blue **Test Verify**, and **Close** on the right (8 px spacing, 6 px corners,
native light hover states). Close cancels any active operation. Progress is
communicated visually through the illuminated fingerprint regions and the bottom
progress bar rather than numeric step counters.

## Enrollment and lifecycle contracts

Two phases: five center credits followed by three per cardinal edge (17 units,
defensive cap 24). Cardinal telemetry uses Center (0), Top (1), Right (3),
Bottom (5), and Left (7); diagonal slots remain adjacent minima and never carry
independent credits. Actual patches and fills come from driver/D-Bus telemetry,
never callback percentages. Guided credits are not anatomical reconstruction or
edge-TAR proof.

`PREPARING` stays clear until active-background `NEEDED`; `NEEDED|PRESENT` means
HOLD, `PRESENT` means LIFT, and clean `NEEDED` means PLACE. **Test Verify** runs
one verification attempt (in direct mode, only after private persistence). In
direct mode, **Re-enroll** replaces only that finger on success and preserves
existing data on failure (for `fprintd` replacement semantics, see
[m5-fprintd.md](m5-fprintd.md#client-lifecycle)). Cancel, window close, `SIGINT`,
and `SIGTERM` await cancellation and close cleanly.

Isolated direct-USB launch examples:

```sh
./scripts/run-enroll-gui.sh --finger right-middle
./scripts/run-enroll-gui.sh --verify --finger right-middle
umask 077
G_MESSAGES_DEBUG=libfprint ./scripts/run-enroll-gui.sh --finger right-middle \
  > private/gui-enroll/live-debug.log 2>&1
```

## Storage and structure

Direct-mode storage guards: default `private/gui-enroll/test-storage.variant`,
absolute paths confined to repository `$PWD/private/` (or the XDG app directory
in installed `--direct` mode); owned directories `0700`, files `0600`, `umask 077`,
refusing root, traversal, empty/dot components, symlinks, hardlinks, FIFOs, and
permissive files. Descriptor-relative `openat(O_NOFOLLOW)`, bounded 16 MiB reads;
atomic `0600` temporary file, full write/`fsync`, `renameat`, directory `fsync`,
and cleanup on failure. One writer per dictionary (no lock).

Upstream binary `a{sv}` schema: `<driver>/<device-id>/<finger hex>` → `ay`
holding `FP3`. Other fingers survive updates; only final v2 payloads persist,
not progress telemetry. Upstream examples must run from `private/` since they can
write `test-storage.variant` and `verify.pgm`. Startup validates storage before
device enumeration, refuses root, and uses the isolated `libfprint`. The launcher
never invokes `sudo` or changes ACLs. Redirect both debug streams into `private/`.

Source layout under `tools/elanpress-enroll-gui/`:
- `gui_state.[ch]`: GLib state, copy, and telemetry (no GTK dependency)
- `gui_render.[ch]`: Cairo/Pango canvas rendering
- `fprintd_client.[ch]`: async GIO D-Bus client for `fprintd-elanpress`
- `storage_helper.[ch]`: private `a{sv}` persistence and FP3 export/validation
- `demo.[ch]`: synthetic `FpPrint`/telemetry fixtures
- `main.c`: async GTK4 + `fprintd`/`libfprint` lifecycle

Tests cover phase text, exact internal percentages, cardinal/diagonal telemetry,
D-Bus telemetry authority, bar easing, truthful cap, malformed data, every retry
token and legacy fallback, status persistence, storage security, FP3
compatibility, and all four headless PNGs.
