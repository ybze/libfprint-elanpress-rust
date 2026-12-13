# M3-3: two-phase countless enrollment and isolated verification

C/GTK4 around the isolated driver. Zero crates.io dependencies, unchanged C ABI
v2/report layouts/GVariant telemetry/private storage, strict **score >0.70**.
No physical USB, system installation, fprintd/PAM changes or git commit.

## Build and synthetic previews

```sh
nix develop --offline -c ./scripts/build-libfprint-isolated.sh
nix develop --offline -c ./scripts/build-gui-isolated.sh
```

Both builds are local-only. The GUI build uses `-Wall -Wextra -Werror`, passes
**6/6 state/storage/headless suites** normally and with ASan/UBSan/leak detection,
and verifies isolated linkage with `ldd`. Rust/upstream libraries themselves are
not sanitizer-instrumented. All four **640×520 synthetic-only** PNGs were visually
inspected:

| Path | State |
|---|---|
| `target/gui/demo-preview.png` | Center partially emerald, gentle blue core glow; all outer ridges silver-gray |
| `target/gui/demo-outer-preview.png` | “Now try another angle”; emerald core, partial cyan edges, blue target band and gray outer rim |
| `target/gui/demo-retry-preview.png` | Same edge state with amber target, “Already scanned — shift further or tilt finger toward the highlighted area”, Retry and PLACE FINGER |
| `target/gui/demo-complete-preview.png` | “All set!”; entire fingerprint emerald, checkmark, Complete |

Direct flags: `--demo-render`, `--demo-render-outer`, `--demo-render-retry`,
`--demo-render-complete`, each followed by a PNG path. They do not initialize GTK
or construct/enumerate FpContext. The launcher bypasses USB/sysfs ACL inspection
for demos. `--demo-window` simulates all 17 accepted units without USB/storage.
Only synthetic previews may live outside `private/`; real biometric screenshots,
frames, templates and logs must remain inside it.

## Exactly two enrollment phases, no counters

Only **Test Verify**, **Re-enroll**, **Cancel / Close** buttons exist. No improve
or add-edges action. No scan, area, step, retry-number or percentage counters are
rendered, including in legacy fixed-target mode. Telemetry counts stay internal.
The progress bar eases between actual percentages over350ms with GTK frame-clock
rendering; animation never changes telemetry or completion decisions. Static
previews show its settled value.

- **Center**, `sector_fill[0] < .99`: first readiness says **“Touch the fingerprint
  sensor”**, then **“Lift and rest your finger”**. Detail: **“Keep pressing the
  center of your finger until the inner ridges glow”**. Caption: **“Scanning finger
  center”**. Five center intensity levels progressively illuminate emerald ridges
  against a gentle sky-blue core glow; outer ridges remain clearly gray.
- **Edges**, center full: **“Now try another angle”**. With all cardinals still zero,
  detail is **“Shift or tilt your finger further to capture the edges”**; thereafter
  **“Move or tilt toward the highlighted gray edge until it lights up”**. Caption:
  **“Scanning fingerprint edges”**. The four 90° quadrants each have **three**
  concentric bands, progressively cyan at one-third/two-thirds/full fill. The
  currently guided unlit band alone receives a pulsing blue highlight, amber on
  retry. No third phase, diagonal targets, slide arrows or sensor rectangle.
- **Complete**: **“All set!”**, **“Your full fingerprint is ready. Click Test Verify
  below to test.”**, **“Complete”**. All ridges glow emerald with a checkmark.
  Defensive cap completion with incomplete fills instead retains dim regions and
  explicitly warns that the enrollment limit was reached; it never invents coverage.

The oval has radii112×148 and13 anatomical ridge contours. Core radii36×48;
outer band boundaries62×81,87×115,112×148. Dim ridges are opaque **#7084a0**, width2.6,
against **#080d16** with a .01 density glow. Script-checked contrast is **5.09:1**
on the base and **5.04:1** over maximal density glow. Lit core/completion is
**#10b981**, lit edges **#22d3ee**, guidance **#38bdf8**, retry **#fbbf24**.
Shared clips keep highlights off already-lit bands.

Rust now requires five center units then three per cardinal, least-filled ties
Right/Left/Top/Bottom. In the edge phase, connected near-duplicates (score>.82,
min distance<18px AND min angle<12°) retry without progress. Real shifts/angles or
disconnected quality-passing contacts always credit one region. Percentage is
round(100*(5*Center+3*(Top+Right+Bottom+Left))/17), capped99 until Completed.
Nine-slot telemetry remains Center0, Top1, Right3, Bottom5, Left7,
diagonals=min(adjacent cardinals). Actual patches come from telemetry, never the
libfprint callback percentage. The cap is24; ordinary completion is17 units.
These are guided credits, not measured anatomical reconstruction or edge-TAR proof.

PLACE FINGER / HOLD STILL / LIFT FINGER and the count-free Retry badge remain
separate. Retry explanation and amber target survive lift/placement until the
next completed press. PREPARING says KEEP CLEAR until active-background NEEDED;
NEEDED|PRESENT means HOLD, PRESENT means LIFT, clean NEEDED means PLACE.

## Live use (manual opt-in only; not run)

```sh
./scripts/run-enroll-gui.sh --finger right-middle
./scripts/run-enroll-gui.sh --verify --finger right-middle
umask 077
G_MESSAGES_DEBUG=libfprint ./scripts/run-enroll-gui.sh --finger right-middle \
  > private/gui-enroll/live-debug.log 2>&1
```

All ten fingers supported. Startup validates storage before enumeration, refuses
root, uses only isolated libfprint. Launcher checks per-device ACLs but never runs
sudo or changes permissions. GLib debug uses stdout; redirect both streams.
Verification logs real v2 fields rather than unavailable clarity (no nan).

Test Verify runs one isolated match/no-match after successful private persistence.
Re-enroll replaces only that finger on success; failure preserves existing data.
Cancel/window close/SIGINT/SIGTERM await cancellation then asynchronously close.
No system unlock occurs. Independent guided edge accuracy, cancellation/LED and
Wayland interaction still need manual acceptance; offline results are not auth readiness.

## Storage and structure

Default `private/gui-enroll/test-storage.variant`; absolute paths must remain under
repository `$PWD/private/`. Owned directories0700/files0600/umask077. Reject root,
traversal, empty/dot components, symlinks, hardlinks, FIFOs, permissive files.
Descriptor-relative `openat(O_NOFOLLOW)` reads are bounded16MiB. Atomic save uses a
0600 unique temporary, full write/fsync, renameat and directory fsync; failures
remove temporary files. One writer per dictionary (no lock).

Upstream binary `a{sv}` storage schema: `<driver>/<device-id>/<finger hex>` → `ay`
holding FP3. Other fingers survive updates; only final v2 payloads persist, not
progress telemetry. Upstream examples must run from `private/` because they can
write `test-storage.variant` and `verify.pgm` in their working directory.

`gui_state.[ch]`: GLib telemetry/text/status/bar state, no GTK dependency;
`gui_render.[ch]`: Cairo/Pango; `storage_helper.[ch]`: private persistence;
`demo.[ch]`: synthetic FpPrint/telemetry; `main.c`: async GTK/libfprint lifecycle.
Only synthetic fixtures use private libfprint structs to attach an image. Tests
cover first readiness, center→edge transition text, exact 17-unit percentages,
cardinal cues/derived diagonals, animation midpoint/end, truthful cap, malformed
telemetry, retry tokens/status persistence, storage/FP3 and all four headless modes.
