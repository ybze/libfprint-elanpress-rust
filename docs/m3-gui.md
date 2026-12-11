# M3-3: guided enrollment and isolated verification

C/GTK4 around the isolated M3-2 driver, with no system installation, fprintd/PAM,
network service or crates.io additions. Verification stays strictly **score >0.70**.
C ABI v2 layouts, telemetry signature and private template storage are unchanged.

## Build and synthetic previews (no USB or display)

```sh
nix develop --offline -c ./scripts/build-libfprint-isolated.sh
nix develop --offline -c ./scripts/build-gui-isolated.sh
nix develop --offline -c target/gui/elanpress-enroll-gui --help
```

The GUI script generates four **640×520 synthetic-only** PNGs:

| Path | State |
|---|---|
| `target/gui/demo-preview.png` | Edges (1/2), 58%; emerald core, Right/Left/Top inner bands cyan, Bottom inner band sky-blue; wide rim silver-gray |
| `target/gui/demo-outer-preview.png` | Outer edges, 83%; Right/Left full cyan, all mid-edges cyan; Top outer band sky-blue, Bottom rim silver-gray |
| `target/gui/demo-retry-preview.png` | Outer edges, 83%; amber Top outer-band highlight, Retry #1 and PLACE FINGER, persistent duplicate reason |
| `target/gui/demo-complete-preview.png` | 100%, 5/5 full regions, entire wide fingerprint emerald with checkmark |

Direct headless flags are `--demo-render`, `--demo-render-outer`,
`--demo-render-retry`, `--demo-render-complete`, each followed by a PNG path.
They never initialize GTK or construct/enumerate an FpContext. The launcher also
bypasses sysfs/USB ACL inspection for these modes. Only synthetic previews may
live outside `private/`; real frames, templates, screenshots and logs must not.

Manual `./scripts/run-enroll-gui.sh --demo-window` simulates PLACE/HOLD/LIFT through
**12** synthetic scans, then enables simulated verification. No USB or storage.

## Three phases and truthful coverage

The vertical fingerprint oval is **112×148 radius**, with **13 anatomical ridge
contours** and a dashed full-target boundary. Elliptical clips divide core
(36×48), mid-edge (out to76×100), and wide rim (out to112×148). The center uses
four accepted units (`0/.25/.5/.75/1`); the four cardinal quadrants
Top/Right/Bottom/Left each have inner-edge and wide-edge units (`0/.5/1`).
Each quadrant spans a generous **90°**, not eight thin compass slivers. The full 80×48 heatmap is only a subtle density glow;
nominal disconnected placements are illustrative, not calibrated anatomy.

- Unscanned ridges: crisp cool silver-gray **#8094b0**, alpha **.95**, width **2.6**
  against **#0d1524**. This slightly brighter silver is deliberate: the suggested
  #7084a0 at .95 would only yield **4.43:1**, below the required4.5. Actual silver
  gives **5.44:1**, and remains above4.5 even over maximum density glow. The build
  script asserts both alpha-composited WCAG contrast bounds.
- Core gradually emerald **#10b981**; full at **>=.99**. Mid-edge cyan **#22d3ee**
  at **>=.49**; wide rim cyan **only >=.99**. Half-filled directions retain a
  clearly visible gray outer band. Full completion makes every ridge emerald.
- The target highlight is strictly clipped to **only the still-needed band**:
  core in Phase1, mid-edge wedge in Phase2, wide-rim wedge in Phase3. Sky-blue
  **#38bdf8** glow normally, amber **#fbbf24** during retries. No compass controls,
  physical slide arrows or rectangular sensor overlay.

The coverage header and guidance are:

1. **25% covered · Center** — Lift and rest the center of your finger.
2. **58% covered · Edges (1/2)** — Shift slightly toward the highlighted edge.
3. **83% covered · Outer edges** — Tilt or shift a bit further onto the highlighted edge.
4. **100% covered · Full fingerprint ready** — All set! Full fingerprint covered.

The bar uses **round(100*(4*Center+2*(Top+Right+Bottom+Left))/12)**, capped99 before Completed,100 after. Normal progress is **8,17,25,33,42,50,58,67,75,83,92,100%**. The counter counts **five full regions**, not half-bands or derived diagonals. Coverage mode is target0 (or class stage count100); actual patches come only from telemetry, never the callback percentage. Fixed-target telemetry still shows scan counts. Nine-slot telemetry stays unchanged: Center0, Top1, Right3, Bottom5, Left7, diagonals=min(adjacent cardinals). Diagonals do not affect percentage, phase or region count.

The core guides Center four times, then the least-filled cardinal with ties **Right, Left, Top, Bottom**: one symmetric mid-edge pass followed by a wider-edge pass. Every accepted press advances one region, including connected presses whose true landed edge is full or whose novelty is low; exact duplicates retry instead. Normal completion is **12 accepted scans/all five regions full**; safety cap **20**. A defensive capped completion **does not fake full regions or turn dark ridges green**: it shows Enrollment limit reached and a partial-coverage warning. Credits rely on following the highlighted cue, not measured anatomical reconstruction. Actual ease of use and physical edge accuracy remain untested in this hardware-free revision.

Retry #N, friendly reason and high-contrast PLACE FINGER / HOLD STILL / LIFT
FINGER pills remain separate. Reasons and amber targets persist across lift and
placement until the next completed press. PREPARING shows KEEP CLEAR until the
post-calibration active-background NEEDED signal. NEEDED|PRESENT means HOLD;
PRESENT alone means LIFT; the next clean-lift signal means PLACE.

## Live use (manual opt-in only; not run for this revision)

```sh
./scripts/run-enroll-gui.sh --finger right-middle
./scripts/run-enroll-gui.sh --verify --finger right-middle
# Full numerical logging, including enrollment clarity:
umask 077
G_MESSAGES_DEBUG=libfprint ./scripts/run-enroll-gui.sh --finger right-middle \
  > private/gui-enroll/live-debug.log 2>&1
```

All ten left/right fingers are supported. Startup validates storage before device
enumeration, refuses root and uses only the isolated libfprint. The launcher
checks per-device ACLs but never runs sudo or changes permissions. GLib debug
writes stdout; `2>&1` is necessary. No pixels are logged. No system unlock occurs.

After Completed and successful private persistence, Test Verify performs one
isolated match/no-match operation. Re-enroll replaces only that finger after
success; failures preserve the old dictionary. Cancel/Close/window close/SIGINT/
SIGTERM cancel, await completion, then asynchronously close the device.

## Storage and isolation

Default `private/gui-enroll/test-storage.variant`, beneath repository `$PWD`.
Absolute paths must also be beneath `$PWD/private/`. Owned directories0700,
regular single-link owned files0600, umask077. Reject root, traversal, empty/dot
components, symlinks, hardlinks, FIFOs and permissive files. Descriptor-relative
`openat(O_NOFOLLOW)` reads are bounded16MiB. Malformed dictionaries are rejected.
Atomic saves use a0600 unique temporary, full write/fsync, renameat and directory
fsync; failed temporaries are removed. Run one writer per dictionary (no lock).

Upstream `examples/storage.c` schema remains binary `a{sv}`, key
`<driver>/<device-id>/<finger hex>`, value `ay` holding FP3; other fingers survive
updates. Final v2 payloads are saved; progress telemetry is never persisted.
If using upstream examples later, keep their working directory in `private/`:
upstream hardcodes `test-storage.variant` and may write `verify.pgm` there.

## Structure and validation

`gui_state.[ch]` parses GLib state/telemetry without GTK; `gui_render.[ch]` uses
Cairo/Pango; `storage_helper.[ch]` enforces private storage; `demo.[ch]` generates
synthetic telemetry/FpImage; `main.c` handles async GTK/libfprint and cancellation.
Only the fixture uses private libfprint structs to attach an image.

Strict `-Wall -Wextra -Werror` GUI build and all **6/6 state/storage/headless
suites**, plain and ASan/UBSan with leaks, pass. Tests cover target0/100,
three-phase transitions, exact percentages/cardinal cues/partial bands/derived diagonals/truthful cap, malformed
telemetry, all retry tokens/status persistence, storage/FP3 roundtrip and all
four headless modes. All four PNGs were visually inspected. `ldd` resolves
`work/elanpress/build-rust-nix/libfprint/libfprint-2.so`, not system libfprint.
Rust/upstream shared libraries are not sanitizer-instrumented. No physical USB,
interactive display, system auth change, installation or git commit. Live edge
accuracy, cancellation/LED and Wayland interaction still require manual acceptance;
this is not authentication-readiness evidence.
