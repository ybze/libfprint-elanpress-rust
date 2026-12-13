# M3-3: native light enrollment and isolated verification

C/GTK4 around the isolated M3-2 driver. Unchanged C ABI v2, telemetry, private
FP3 storage and strict **score >0.70**. No system authentication integration.

## Offline verification and previews

```sh
nix develop --offline -c ./scripts/build-gui-isolated.sh
nix develop --offline -c cargo test --workspace --offline
```

Verified: zero-warning `gcc -Wall -Wextra -Werror` build; **6/6 GUI suites** both
normally and with ASan/UBSan/leak detection; `ldd` resolves local
`work/elanpress/build-rust-nix/libfprint/libfprint-2.so`; **64/64 Rust tests**.
Rust/upstream libraries and the PNG-rendering subprocess are not sanitizer-instrumented.
The script checks PNG IHDR, exact light background and state palettes. All four
**520×504 synthetic canvas previews** were visually inspected:

| Path | State |
|---|---|
| `target/gui/demo-preview.png` | “Lift and touch again”; expanding blue center, cool-gray outer ridges |
| `target/gui/demo-outer-preview.png` | “Now try another angle”; blue core/credited edge bands, blue target and outward chevron |
| `target/gui/demo-retry-preview.png` | “Move your finger slightly”; amber title, target, chevron and bar |
| `target/gui/demo-complete-preview.png` | “All set!”; emerald fingerprint, white check badge, “Saved locally” |

Flags: `--demo-render`, `--demo-render-outer`, `--demo-render-retry`,
`--demo-render-complete`, each followed by a PNG path. These paths initialize
neither GTK/display nor FpContext/device enumeration. The launcher also bypasses
USB/sysfs inspection for demos. `--demo-window` remains an optional synthetic
simulation; it was **not run**. No physical USB, interactive window, system
installation, fprintd/PAM modification or git commit was performed.
Only synthetic previews may live outside `private/`; real biometric screenshots,
frames, templates and logs must remain inside it.

## Light desktop design

Window content defaults to **520×560**: 504px canvas and 56px white footer with
an `#E5E7EB` top hairline. One unified `#F9FAFB` surface, no outer card, dark oval,
heatmap wash, dashed border or bloom. Centered 440px header: 22px bold title at
y28, 14px secondary subtitle at y62 (up to two lines). Titles immediately reflect
preparing, first touch, repeat touch, edge phase, retry reason and verify result.

The hero at **(260,248)** has eleven smooth, tangent-continuous 3px cubic ridge
loops, subtly asymmetric arches, rounded bases and three short outer ridge breaks.
Radii are approximately **76×104**. Unscanned ridges are `#CBD5E1`; **both** core
and credited edges are `#0067C0`. Core clip radii26×36 expand with accepted fill
(`.35 + .65*fill`). Four cardinal quadrants share three elliptical depth bands:
rx26/43/60/78, ry36/59/82/106. Only the guided unfilled band receives a soft
`#DBEAFE` wash and pulsing blue ridges; a tiny outward blue chevron sits 14px
outside that cardinal edge. Center guidance uses a soft core wash, no arrow.

`GuiRetryReason` parses exact `reason=duplicate/low-contact/too-short/blurry`
tokens in the trailing `[guidance=... reason=...]` tag. Respective titles are
“Move your finger slightly”, “Press a bit firmer”, “Hold a moment longer”, and
“Hold your finger still”. Unknown/missing reasons use “Try again” and a cleaned,
UTF-8-safe driver explanation. Retry title/live cue use `#B45309`, target wash
`#FEF3C7`, target ridges/chevron/bar `#D97706`. Retry explanation survives lift
until the next accepted press. Monotonic `progress_us` drives a subtle 280ms
acceptance ring and 350ms eased bar; independent `retry_us` drives a 280ms damped
horizontal micro-shake. Static previews show settled feedback.

Live action at y394 is a small dot plus 15px semibold guidance: keep clear,
place, hold, lift (or lift then adjust), saved locally, match confirmed, or no
match. The **260×5** bar at y438 has `#E5E7EB` track and blue/amber/green fill;
it is hidden throughout verification. Complete/match ridges and check badge are
`#16A34A`, titles `#15803D`; no-match/error ridges `#DC2626`, titles `#B91C1C`.
Completion green means saved, not measured anatomical coverage: the defensive
cap warning remains and telemetry is never fabricated.

Footer: muted 12px `<finger_name> · Isolated test` on the left, then only
**Re-enroll**, blue **Test Verify**, **Close** on the right with 8px spacing,
6px corners and native light hover states. Close cancels an active operation.
There are **no scan/area/step/retry-number counters or percentages anywhere**.

## Enrollment and lifecycle contracts

Two phases only: five center credits then three per cardinal (17 units, cap24).
Cardinal telemetry uses Center0, Top1, Right3, Bottom5, Left7; diagonal values
remain adjacent minima, never independent credits. Actual patches/fills come
from telemetry, not callback percentages. Guided credits are not anatomical
reconstruction or edge-TAR proof. Rust, driver and acceptance thresholds are
untouched by this redesign.

PREPARING stays clear until active-background NEEDED; NEEDED|PRESENT means HOLD,
PRESENT means LIFT, clean NEEDED means PLACE. Test Verify runs one isolated match
only after successful private persistence; another attempt uses Test Verify.
Re-enroll replaces only that finger on success; failures preserve existing data.
Cancel/window close/SIGINT/SIGTERM await cancellation and asynchronously close.
No system unlock occurs. Independent guided edge accuracy, cancellation/LED,
GTK footer allocation and Wayland interaction still require manual acceptance.

Manual opt-in only (not run):

```sh
./scripts/run-enroll-gui.sh --finger right-middle
./scripts/run-enroll-gui.sh --verify --finger right-middle
umask 077
G_MESSAGES_DEBUG=libfprint ./scripts/run-enroll-gui.sh --finger right-middle \
  > private/gui-enroll/live-debug.log 2>&1
```

## Storage and structure

All storage guards are unchanged: default `private/gui-enroll/test-storage.variant`,
absolute paths confined to repository `$PWD/private/`; owned directories0700,
files0600, umask077, no root/traversal/empty-dot components/symlinks/hardlinks/FIFOs/
permissive files. Descriptor-relative `openat(O_NOFOLLOW)`, bounded16MiB reads;
atomic0600 temporary, full write/fsync, renameat and directory fsync, cleanup on
failure. One writer per dictionary (no lock).

Upstream binary `a{sv}` schema: `<driver>/<device-id>/<finger hex>` → `ay` holding
FP3. Other fingers survive updates; only final v2 payloads persist, not progress
telemetry. Upstream examples must run from `private/` since they can write
`test-storage.variant` and `verify.pgm`. Startup validates storage before device
enumeration, refuses root and uses isolated libfprint. Launcher never invokes
sudo or changes ACLs. Redirect both debug streams into `private/`.

`gui_state.[ch]`: GLib state/text/telemetry, no GTK dependency;
`gui_render.[ch]`: Cairo/Pango; `storage_helper.[ch]`: private persistence;
`demo.[ch]`: synthetic FpPrint/telemetry; `main.c`: async GTK/libfprint lifecycle.
Tests cover phase text, exact internal percentages, cardinal/diagonal telemetry,
bar easing, truthful cap, malformed data, every retry token and legacy fallback,
status persistence, storage security/FP3 compatibility and all four headless PNGs.
