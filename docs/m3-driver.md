# M3-2: isolated libfprint Rust adapter

Authoritative C/helpers/tests: `driver/elanpress/`. Disposable staging/build:
`scripts/build-libfprint-isolated.sh`, `work/elanpress/build-rust-nix`.
Hardware identity04f3:0c4d,150×52 only. **No physical hardware accessed.**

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
  completion, fixed-target24/28 exports (28 patches =246,506 bytes).
- `driver/elanpress/test-adapter.c`: production SSM with transport-only mocks;
  dimensions/odd-index, calibration ordering/skip/stall/error, burst endings,
  cancellation, malformed ADC, lift/readiness/flicker/background refresh,
  progress image ownership,99-before/100-on-completion including cap24.
  Production verify-summary log test checks every real v2 field.
- Both integration and adapter pass normal and **ASan/UBSan/leak** runs.
  Rust/upstream libraries themselves are uninstrumented.
- `nm -D` and dlsym: **zero exported elanpress_* Rust ABI symbols**.
- GUI strict build,6/6 suites normally/sanitized, four previews pass (`m3-gui.md`).

## Protocol, timing and ownership

Open checks core ABI>=2 before claiming USB. `00 0c` dimensions on83 use odd/odd
+1; only150×52 supported. `40 19` reads BE16 firmware. Commands OUT01, images IN82
(15600bytes); no pre-scan. No protocol/physical capture changes in this revision.

For firmware>=0138, preparation reads pre-LED `00 09` frame and `40 24` mean
(`hi*0xff+lo`). Mean difference>500 starts `40 23` calibration:50ms polls,100
maximum, requiring01→03. Stall/status/transport warnings continue; cancellation
aborts. `40 31` enables LED, `00 09` captures active background. **NEEDED only after
active background**. After50 idle clear lower-mean frames, refresh background;
touch/equal/brighter resets counter. Zero backgrounds supported; unchanged touch
1200delta/12%. Each frame rotated and checked14-bit.

Burst timestamps relative to first touched frame. Extra polling5ms,
maximum26frames/650ms; three clear frames end at>=80ms. Two touched frames suffice
for clean100ms lift; TOO_SHORT only<2frames or<70ms. At>=8frames,>=200ms,
>=3steady frames with mean diff<=110 capture finishes early. Ten clear frames
gate next press. NEEDED|PRESENT=HOLD, PRESENT=LIFT, NEEDED=PLACE. No low-score retry
sampling added.

Verify/identify predecode all templates before capture; identify selects highest
**matched** candidate. Unusable quality allows three internal retries then one
retry report/completion, respecting libfprint's once-per-action result_reported.
Session/template/bursts/background freed on completion/cancel/close/finalize;
pending transfers own buffers and check cancellation.

## Two-phase coverage and telemetry

Enrollment uses `elanpress_enroll_new(width,height,0)`. Five natural center presses
then three progressive scans per Top/Right/Bottom/Left: **17 units**, cap **24**.
Phase1 rejects only nearly pixel-identical repeats: patches>=2, connected,
score>.90, novel<.03, min angle<6°, min distance<6px. Guidance stays Center until
full. Phase2 rejects connected score>.82 with min distance<18px **and** min
angle<12°; this prevents repeated center contacts from receiving edge credit even
with new projected support. Other quality-passing contacts accept immediately,
including disconnected outer edges. RetryNeedOverlap remains ABI-compatible but
is never emitted. Connected displacement into an unfinished cardinal has priority;
otherwise advance the guided cardinal. Every accepted press adds one unit.

Least-filled cardinal tie order Right/Left/Top/Bottom makes three symmetric passes.
Quality/retry floors and verification **strict score >0.70** / matcher anti-impostor
checks are unchanged. Nominal disconnected placement is UI-only, not geometry proof.

Final raw print `(qqqay)=(2,150,52,EPTPL001 bytes)` unchanged; v1 not migrated.
GVariant copies exported bytes, then free with Rust buffer API only.
Progress image80×48 grayscale:0→0, else min(255,64+48*c).
Telemetry unchanged **`(uuuyddd(ddddddddd))`**: outcome, actual accepted patches,
target, guidance, x/y/angle, nine fills. Target0=coverage, accepted<=24, not percent.
Center0=0/.2/.4/.6/.8/1; cardinals1/3/5/7=0/one-third/two-thirds/1;
diagonals2/4/6/8=min(adjacent cardinals), no independent progress weight.

`elanpress-coverage.h` matches Rust exactly:
**round(100*(5*center+3*(top+right+bottom+left))/17)**, capped99 until Completed,
100 afterwards. Sequence6,12,18,24,29,35,41,47,53,59,65,71,76,82,88,94,100.
Class stages100, production mapper `MAX(previous,MAX(1,pct))`; retry reuses percent.
Fixed C targets1..28 remain backward-compatible (including requested1..24).
No report/layout/GVariant changes; GUI does not display any counts.

Retry errors pass NULL print. Duplicate text is exactly
**“Already scanned — shift further or tilt finger toward the highlighted area
[guidance=<token> reason=duplicate]”**. Other reasons: low contact, blurry,
too short. GUI strips the tag and keeps the explanation/amber target across lift.
Disconnected enrollment trusts user identity: same finger throughout trusted setup.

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
must both redirect under `private/` with umask077. No logging by default.

## Offline accuracy boundary

`private/m3-mosaic-eval.txt` and exported template0600. Historical unguided A15
now yields **11 accepted /65%**, four duplicate retries, zero stalled accepts,
**not complete** (15 historical presses cannot supply17 units). Template96,855
bytes; B10/10, C0/10 and synthetic0/30; score gap0.177475572. Four-worker B
mean/median/max **39.074/38.459/46.990ms**.

A-only17-patch size fixture (A15 plus two repeats, **no new coverage evidence**):
149,673 bytes, B10/10, negatives0/40; four-worker B **61.605/58.744/72.565ms**.
Synthetic public feeds finish17 units/100%; cap24 tested independently. M2 eval
also rejects C0/10 in both gallery directions and synthetic0/30 in both frame
ablations. B never enters a template. These inspected development data do not
establish population FAR, independent validation, guided live-edge accuracy or
authentication readiness. No /usr, /etc, PAM, fprintd, physical USB or git commit.
