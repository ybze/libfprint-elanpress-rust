# M3-2: isolated libfprint Rust adapter

Authoritative C/helpers/tests: `driver/elanpress/`. Reproducible disposable staging
and build: `scripts/build-libfprint-isolated.sh`, `work/elanpress/build-rust-nix`.
Hardware identity04f3:0c4d,150×52 only. **No physical hardware was accessed.**

## Build and offline verification

Prerequisite `work/elanpress` checkout at
`157f5d68a5a9abe610a0841165fcd814ba4c3b3d`. The script refuses unexpected bases
or unrelated tracked modifications, restores only managed Meson files, applies
`meson-integration.patch`, copies authoritative C/headers, and builds offline.
It configures only elanpress, disables docs/introspection/installed-tests/udev
rules/hwdb, and never installs. `flake.lock` is unchanged.

```sh
nix develop --offline -c cargo test --workspace --offline
nix develop --offline -c cargo clippy --workspace --all-targets --offline -- -D warnings
nix develop --offline -c cargo fmt --check
./scripts/build-libfprint-isolated.sh
./scripts/build-gui-isolated.sh
```

Validation includes **62 workspace tests**, strict debug/release C FFI tests,
cbindgen regenerated-header byte comparison, clippy and fmt. C ABI remains **v2**:
no report/signature/enum/layout changes, only coverage constants/documentation.
The workspace still has **zero crates.io dependencies**; matcher anti-impostor
checks and strict **score >0.70** are unchanged.

- **Zero warnings in elanpress.c**, built `-Wall -Wextra -Werror`.
- **3/3 libfprint unit suites**: fpi-assembling, fpi-ssm, fpi-device. Upstream
  introspection-based hardware tests are disabled; separate offline tests run.
  The previously documented NBIS unused-variable warning is unrelated.
- `tests/test-libfprint-driver.c`: explicit isolated .so load and FpContext
  construction **without enumerate/get_devices**; synthetic Rust EPTPL001/FP3 v2
  roundtrip, genuine verify, missing/v1/wrong-dimension/corrupt rejection,
  guidance/telemetry, monotonic coverage-driven completion and fixed-target
  **24 and28-patch** export/decode. A28-patch template is **246,506 bytes**.
- `driver/elanpress/test-adapter.c`: production adapter with transport-only mocks,
  real SSM/timers/Rust; dimensions/odd-index, firmware/calibration ordering,
  skip/stall/status/transport failures, all burst end rules, lift gating,
  malformed ADC, cancellation, progress-image ownership, numerical log fields,
  readiness/lift transitions, two-frame flicker tolerance and idle background
  refresh. Progress mapper handles growing/stalled/regressing telemetry,99%
  before completion and100% for both full coverage and the28-patch cap.
- Both integration and adapter tests pass plain and **ASan/UBSan with leak
  detection** (Rust/upstream libraries uninstrumented).
- `nm -D --defined-only` and dlsym checks: **zero exported elanpress_* Rust ABI
  symbols**, including buffer_free. Only the local adapter replaces upstream
  matcher code; Rust is statically linked with math/threads/dl.
- GUI strict build,6/6 state suites plain/sanitized and four synthetic previews
  pass; details in `m3-gui.md`.

## Protocol, timing and ownership

Open checks core ABI>=2 before claiming USB. `00 0c` dimensions on83 use odd/odd
+1; only150×52 is supported. `40 19` reads BE16 firmware. Commands OUT01, images
IN82 (15600bytes); no pre-scan. These protocol paths were not changed.

For firmware>=0138, preparation reads a pre-LED `00 09` frame and `40 24` mean
(encoded `hi*0xff+lo`). Mean difference>500 alone starts `40 23` calibration:
50ms polls,100 maximum, requiring01→03. Stall/status/transport warnings continue
capture; cancellation aborts. `40 31` then enables LED, `00 09` captures active
background. **NEEDED only follows this active background**, never preparation.
After50 idle clear frames with lower means, background refreshes; touch/equal/
brighter frames reset the counter. Zero backgrounds remain supported with
unchanged1200delta/12% touch thresholds. Each frame is rotated and checked14-bit.

Burst timestamps are relative to the first touched frame. Extra polling5ms,
maximum26frames/650ms; three clear frames end at>=80ms. Two touched frames suffice
for a clean100ms lift; TOO_SHORT only when<2frames or<70ms. At>=8frames,>=200ms,
>=3steady frames with mean diff<=110, capture finishes early. Ten clear frames
gate the next press. NEEDED|PRESENT=HOLD, PRESENT=LIFT, NEEDED=PLACE guarantees
real notifications. No low-score retry sampling is added.

Verify/identify predecode all templates before capture; identify picks the highest
**matched** candidate. Unusable quality permits three internal retries then one
retry report/completion, respecting libfprint's once-per-action result_reported.
Session/template handles, bursts and backgrounds are released on completion,
cancel/close/finalize. Pending transfers own their buffers and check cancellation.

## Two-ring coverage, percentages and diagnostics

Enrollment creates `elanpress_enroll_new(width,height,0)`. Rust requires **all9
zones full and>=16 accepted patches**, or **28 accepted patches at the safety
ceiling**, before driver persistence. Three core scans, eight dedicated inner
edges and eight dedicated wide rims normally require **19 scans**; one wide
150×52 stamp can no longer falsely light several zones. See `m3-mosaic.md`.

The final raw print remains `(qqqay)=(2,150,52,EPTPL001 bytes)`, v1 not migrated.
Copy exported bytes into GVariant and free only with the Rust buffer API.
Progress prints retain the80×48 grayscale grid (`0→0`, otherwise
`min(255,64+48*c)`) and unchanged **`(uuuyddd(ddddddddd))`** telemetry: outcome,
accepted count, target, guidance byte, x/y/angle, nine fills. Target0 identifies
coverage mode, accepted is always actual patches (<=28), **not percentage**.
Center fill is0/.34/.67/1, outer fills0/.5/1 (inner then wide ring).

`elanpress-coverage.h` shares **`floor(100*sum(fill)/9)`** with Rust/GUI,99% maximum
until Completed,100% afterwards. Full zones count at>=.99. Class stages remain
100; the production mapper uses `MAX(previous,MAX(1,pct))`. Retries reuse the
previous percentage. Libfprint allows arbitrary positive stage counts and
non-single-step increments; no GVariant or API change is needed.

Retry callbacks pass NULL print plus retry error. Messages keep
`[guidance=<token> reason=<reason>]`; legacy tags still parse. Friendly reasons
are low-contact (press firmer), blurry (hold still), duplicate (shift/tilt),
and too-short (~0.3s). RetryNeedOverlap stays ABI-compatible but is not emitted.
Disconnected quality-passing enrollment trusts the user's finger identity;
nominal placement never relaxes verification.

Each numerical fp_dbg press summary now logs **clarity alongside contact**,
plus action/stage/outcome/score/novelty/frames/duration_ms. Enrollment uses the
existing `quality_clarity` field; **verification clarity=nan (unavailable in v2)**,
not a fabricated measurement or ABI extension. Verification novelty=0; diagnostic
score is retained even on no-match. Capture errors use outcome-1, core errors-2,
and unavailable capture/core-error metrics0. No pixels/templates are logged.
`G_LOG_DOMAIN="libfprint"`, GLib debug stdout: redirect both streams under private/
with umask077, e.g. the manual command in `m3-gui.md`. No logging by default.

## Offline accuracy boundary

Current A15 unguided coverage run: **14 accepted,38%,2/9 full**, intentionally
unfinished; its partial diagnostic template verifies held-out B **10/10**, negatives
**0/40**. All-A15 and A-only20-patch stress templates also give B10/10 and0/40;
20-patch B four-worker mean65.169ms,176,082bytes. Synthetic full guidance finishes
at19scans/9zones/100%. B never enters any template. This is inspected development
data, not population FAR, independent blind validation, real guided edge accuracy
or authentication readiness. No /usr, /etc, fprintd, PAM, physical USB or git commit.
