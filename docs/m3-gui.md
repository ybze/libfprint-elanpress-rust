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
| `target/gui/demo-preview.png` | Phase2, 33%; emerald core, four cyan mid-ring wedges, remaining mid-ring and entire wide rim silver-gray; mid-ring target sky-blue |
| `target/gui/demo-outer-preview.png` | Phase3, 77%; core full, entire mid-ring cyan, four cyan outer wedges, four silver-gray outer wedges; only target outer band sky-blue |
| `target/gui/demo-retry-preview.png` | Phase3, amber outer-band highlight, Retry #1 and PLACE FINGER, persistent duplicate reason |
| `target/gui/demo-complete-preview.png` | 100%, 9/9 full zones, entire wide fingerprint emerald with checkmark |

Direct headless flags are `--demo-render`, `--demo-render-outer`,
`--demo-render-retry`, `--demo-render-complete`, each followed by a PNG path.
They never initialize GTK or construct/enumerate an FpContext. The launcher also
bypasses sysfs/USB ACL inspection for these modes. Only synthetic previews may
live outside `private/`; real frames, templates, screenshots and logs must not.

Manual `./scripts/run-enroll-gui.sh --demo-window` simulates PLACE/HOLD/LIFT through
**19** synthetic scans, then enables simulated verification. No USB or storage.

## Three phases and truthful coverage

The vertical fingerprint oval is **112×148 radius**, with **13 anatomical ridge
contours** and a dashed full-target boundary. Elliptical clips divide core
(36×48), mid-edge (out to76×100), and wide rim (out to112×148). The center uses
three accepted units (`0/.34/.67/1`); each outer direction has inner-edge and
wide-edge units (`0/.5/1`). The full 80×48 heatmap is only a subtle density glow;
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

1. **Step 1/3: Finger center** — Lift and rest the center of your finger.
2. **Step 2/3: Around center** — Slightly shift your finger to light up the
   highlighted gray area.
3. **Step 3/3: Outer edges & tips** — Roll or tilt your finger further onto the
   highlighted outer edge.
4. **100% covered · Full fingerprint ready** — All set! Full fingerprint covered.

The bar uses `floor(100*sum(sector_fill)/9)`, capped99 before Completed,100 after.
The separate counter counts **full zones**, not half-rings. Coverage-driven mode
is target0 (or class stage count100); actual patches come only from telemetry,
never the progress callback percentage. Fixed-target telemetry still shows scan
counts. The core guides Center, then all inner edges, then all wide edges,
side-first E/W/NE/NW/SE/SW/N/S; dedicated completion needs19 scans. Completion
requires >=16 accepted plus9/9 full, or the28-patch safety cap. At the cap, the
GUI **does not fake full zones or turn dark ridges green**: the header states
Enrollment limit reached, with a clear partial-coverage warning.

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
three-phase transitions, percentages/partial rings/truthful cap, malformed
telemetry, all retry tokens/status persistence, storage/FP3 roundtrip and all
four headless modes. All four PNGs were visually inspected. `ldd` resolves
`work/elanpress/build-rust-nix/libfprint/libfprint-2.so`, not system libfprint.
Rust/upstream shared libraries are not sanitizer-instrumented. No physical USB,
interactive display, system auth change, installation or git commit. Live edge
accuracy, cancellation/LED and Wayland interaction still require manual acceptance;
this is not authentication-readiness evidence.
