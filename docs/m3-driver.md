# Thin C libfprint adapter (M3)

Authoritative C/helpers/tests: `driver/elanpress/`. Disposable staging/build:
`scripts/build-libfprint-isolated.sh`, `work/elanpress/build-rust-nix`.
Enabled hardware ID: `04f3:0c4d` (`150×52`) only.

## Build and offline verification

Prerequisite checkout at `157f5d68a5a9abe610a0841165fcd814ba4c3b3d` in
`work/elanpress`. Script refuses unexpected bases/unrelated tracked modifications,
restores only managed Meson files, applies `meson-integration.patch`, copies
canonical C/headers and builds offline. Only elanpress enabled; docs/introspection/
installed-tests/udev rules/hwdb disabled. Nothing installed; flake.lock unchanged.

```sh
nix develop --offline -c cargo test --workspace --offline
nix develop --offline -c cargo clippy --workspace --all-targets --offline -- -D warnings
nix develop --offline -c cargo fmt --check
./scripts/build-libfprint-isolated.sh
./scripts/build-gui-isolated.sh
```

- **64 workspace tests** (42 core), clippy/fmt, strict debug/release C FFI,
  regenerated cbindgen header byte comparison pass. C ABI **v2**, enum/signatures/
  `ElanpressEnrollReport` / `ElanpressVerifyReport` layouts unchanged. Only generated
  coverage constants/comments change. Zero crates.io dependencies.
- **Zero warnings in elanpress.c**, strict `-Wall -Wextra -Werror` test builds.
- **3/3 libfprint unit suites**: fpi-assembling, fpi-ssm, fpi-device. Hardware tests
  disabled. Integration fixture constructs FpContext without enumeration/get_devices.
- `tests/test-libfprint-driver.c`: isolated .so load, zero-background touch,
  EPTPL001/FP3 v2 roundtrip, genuine verify, missing/v1/wrong-dimension/corrupt
  rejection, exact retry/guidance/telemetry, monotonic **17-patch coverage**
  completion, fixed-target 24/28 exports (28 patches = 246,506 bytes).
- `driver/elanpress/test-adapter.c`: production SSM with transport-only mocks;
  dimensions/odd-index, calibration ordering/skip/stall/error, burst endings,
  cancellation, malformed ADC, lift/readiness/flicker/background refresh,
  progress image ownership, 99-before/100-on-completion including cap 24.
  Production verify-summary log test checks every real v2 field.
- Both integration and adapter pass normal and **ASan/UBSan/leak** runs.
  Rust/upstream libraries themselves are uninstrumented.
- `nm -D` and `dlsym`: **zero exported `elanpress_*` Rust ABI symbols**.
- GUI strict build, normal/sanitized suites, and four headless previews pass (`m3-gui.md`).

## Protocol, timing and ownership

Open checks core ABI >= 2 before claiming USB. `00 0c` dimensions on EP `0x83`
use odd/odd + 1; only `150×52` is supported. `40 19` reads BE16 firmware.
Commands go to OUT `0x01`, images come from IN `0x82` (15,600 bytes); no pre-scan.

For firmware >= `0x0138`, preparation reads pre-LED `00 09` frame and `40 24`
mean (`hi * 0xff + lo`). Mean difference > 500 starts `40 23` calibration: 50 ms
polls, 100 maximum, requiring `01 → 03`. Stall/status/transport warnings continue;
cancellation aborts. `40 31` enables LED, `00 09` captures the active background.
**`NEEDED` is signaled only after the active background.** After 50 idle clear
lower-mean frames, refresh background; touch/equal/brighter resets the counter.
Zero backgrounds are supported; touch detection uses 1200 delta / 12%. Each
frame is rotated and checked for 14-bit range.

Burst timestamps are relative to the first touched frame. Extra polling is 5 ms,
maximum 26 frames / 650 ms; three clear frames end capture at >= 80 ms. Two
touched frames suffice for a clean 100 ms lift; `TOO_SHORT` triggers only for
< 2 frames or < 70 ms. At >= 8 frames, >= 200 ms, and >= 3 steady frames with
mean diff <= 110, capture finishes early. Ten clear frames gate the next press.
`NEEDED|PRESENT` = HOLD, `PRESENT` = LIFT, `NEEDED` = PLACE.

Verify/identify predecode all templates before capture; identify selects highest
**matched** candidate. Unusable quality allows three internal retries then one
retry report/completion, respecting libfprint's once-per-action result_reported.
Session/template/bursts/background freed on completion/cancel/close/finalize;
pending transfers own buffers and check cancellation.

## Two-phase coverage and telemetry

Enrollment uses `elanpress_enroll_new(width, height, 0)`. Five natural center
presses then three progressive scans per Top/Right/Bottom/Left: **17 units**,
cap **24**. Phase 1 rejects only nearly pixel-identical repeats: `patches >= 2`,
connected, `score > 0.90`, `novel < 0.03`, `min_angle < 6°`, `min_distance < 6 px`.
Guidance stays Center until full. Phase 2 rejects connected `score > 0.82` with
`min_distance < 18 px` **and** `min_angle < 12°`; this prevents repeated center
contacts from receiving edge credit even with new projected support. Other
quality-passing contacts accept immediately, including disconnected outer edges.
`RetryNeedOverlap` remains ABI-compatible but is never emitted. Connected
displacement into an unfinished cardinal has priority; otherwise advance the
guided cardinal. Every accepted press adds one unit.

Least-filled cardinal tie order Right/Left/Top/Bottom makes three symmetric passes.
Quality/retry floors and verification **strict score > 0.70** / matcher anti-impostor
checks are unchanged. Nominal disconnected placement is UI-only, not geometry proof.

Final raw print `(qqqay) = (2, 150, 52, EPTPL001 bytes)` is unchanged; v1 is not
migrated. `GVariant` copies exported bytes, then frees via the Rust buffer API
only. Progress image is 80×48 grayscale: `0 → 0`, else `min(255, 64 + 48 * c)`.
Telemetry is **`(uuuyddd(ddddddddd))`**: outcome, actual accepted patches, target,
guidance, `x`/`y`/`angle`, and nine fills. `target = 0` means coverage mode;
`accepted <= 24` (not a percentage). Center (0) = `0 / 0.2 / 0.4 / 0.6 / 0.8 / 1`;
cardinals (1/3/5/7) = `0 / 1/3 / 2/3 / 1`; diagonals (2/4/6/8) = `min(adjacent cardinals)`,
with no independent progress weight.

`elanpress-coverage.h` matches Rust exactly:
`round(100 * (5 * center + 3 * (top + right + bottom + left)) / 17)`, capped at
99 until `Completed` and 100 afterwards. Sequence:
`6, 12, 18, 24, 29, 35, 41, 47, 53, 59, 65, 71, 76, 82, 88, 94, 100`.
Class stages = 100, production mapper `MAX(previous, MAX(1, pct))`; retries reuse
percent. Fixed C targets 1..28 remain backward-compatible (including 1..24).
The GUI does not display any counts.

Retry errors pass a `NULL` print. Duplicate text is:
**“Already scanned — shift further or tilt finger toward the highlighted area
[guidance=<token> reason=duplicate]”**. Other reasons: low contact, blurry,
too short. The GUI strips the tag and keeps the explanation/amber target across
lift. Disconnected enrollment trusts user identity: present the same finger
throughout enrollment.

## Clean verification diagnostics

Enrollment retains action/stage/outcome/score/novelty/contact/**clarity**/frames/
duration_ms, using the existing enrollment quality field. Verification has **no
clarity field in ABI v2** and no longer feeds NAN to that enrollment formatter.
Its dedicated production formatter logs only:

`press action=verify matched=... score=... quality_ok=... overlap_pixels=... consistent_neighbors=... best_patch_index=... contact=... frames=... duration_ms=...`

Diagnostic report comes from the highest-score candidate, including on no-match;
matched/quality flags reflect the whole action. Capture/core errors log explicit
errors without fabricated biometric metrics. No pixels/templates logged, no nan
placeholders or ABI extension. `G_LOG_DOMAIN=libfprint`; debug stdout and stderr
must both redirect under `private/` with `umask 077`. No logging by default.

## Offline accuracy boundary

`private/m3-mosaic-eval.txt` and exported template (`0600`). Historical unguided
A15 yields **11 accepted / 65%**, four duplicate retries, zero stalled accepts,
and **remains incomplete** (15 historical presses cannot supply 17 units).
Template: 96,855 bytes; B 10/10, C 0/10, and synthetic 0/30; score gap
`0.177475572`. Four-worker B mean/median/max: **39.074 / 38.459 / 46.990 ms**.

A-only 17-patch size fixture (A15 plus two repeats, **no new coverage evidence**):
149,673 bytes, B 10/10, negatives 0/40; four-worker B **61.605 / 58.744 / 72.565 ms**.
Synthetic public feeds finish 17 units / 100%; cap 24 is tested independently.
M2 eval also rejects C 0/10 in both gallery directions and synthetic 0/30 in both
frame ablations. B never enters a template. These inspected development data do
not establish population FAR or independent multi-user validation.
