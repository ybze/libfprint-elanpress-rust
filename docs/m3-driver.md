# M3-2: isolated libfprint Rust adapter

Authoritative transport/helpers/tests: `driver/elanpress/`. Reproducible staging,
Meson patching, build and tests: `scripts/build-libfprint-isolated.sh`.
`work/` remains disposable and gitignored. Supported hardware identity is
`04f3:0c4d`, **150×52 only**; this milestone did not test physical hardware.

## Build and verification

Prerequisite: `work/elanpress` is a libfprint checkout at
`157f5d68a5a9abe610a0841165fcd814ba4c3b3d`. The script refuses another base or
unrelated tracked modifications, restores only the two managed Meson files,
applies `driver/elanpress/meson-integration.patch`, and copies the authoritative
C/headers. Re-running is supported; removing only `work/elanpress/build-rust-nix`
first gives a from-scratch Meson build.

```sh
nix develop --offline -c cargo test --workspace --offline
nix develop --offline -c cargo clippy --workspace --all-targets --offline -- -D warnings
nix develop --offline -c cargo fmt --check
nix develop --offline -c ./scripts/build-libfprint-isolated.sh
```

The script also enters `nix develop --offline` itself when needed. It builds
`target/release/libelanpress_core.a` offline, configures only `elanpress` with
`-Delanpress_core_root=$PWD`, disables documentation, introspection, installed
tests and udev rules/hwdb, and compiles into `work/elanpress/build-rust-nix`.
There is **no install step**, device enumeration, authentication integration or
Rust dependency addition. Rust's strict matching threshold remains **>0.70**.
The existing `libfprint.ver` hides all Rust entry points; only `elanpress.c`
replaces the old SIFT/matcher sources. Static linking includes math, threads, dl.

Verified inside the offline Nix shell:

- Rust: **62 tests passed**, clippy `-D warnings` and formatting passed.
- Isolated rebuild passed; **zero warnings in `elanpress.c`**, compiled with
  `-Wall -Wextra -Werror`. Meson notes that upstream introspection-based driver
  tests are skipped; our hardware-free driver/adapter tests below run explicitly.
  A full upstream build also has the previously documented unrelated NBIS
  `removed`-unused warning; no adapter warnings are suppressed.
- All three unit suites passed: `fpi-assembling`, `fpi-ssm`, `fpi-device`.
- `tests/test-libfprint-driver.c` compiled with `-Wall -Wextra -Werror` and passed:
  explicit local `.so` load, `FP_DRIVERS_ALLOWLIST=elanpress`, context construction
  **without enumerate/get_devices**, real synthetic Rust `EPTPL001` export,
  `FP3` serialization/deserialization with identical v2 payload, positive verify,
  guidance/telemetry, coverage-driven completion with monotonic percentages, valid
  fixed-target **24-patch / 211,294-byte** export/decode, and rejection of missing/v1/wrong-dimension/corrupt blobs.
- `nm -D --defined-only`: **zero exported `elanpress_*` symbols**, including the
  core/enrollment/template/buffer APIs. `dlsym` checks also pass.
- `driver/elanpress/test-adapter.c` compiles the production adapter with mocked
  USB submissions, real SSM/timers and Rust: dimensions/odd-index fix, firmware,
  calibration ordering/skip/100-poll stall/status/transport errors, all burst end
  rules, ten-clear-frame lift gating, malformed ADC frames, in-burst cancellation,
  and progress-image ownership pass. The production progress mapper is tested
  against growing, stalled and regressing telemetry, 99% before completion,
  100% for both 9/9-lit and safety-cap completion, and class stage count 100.
  Both integration and adapter tests run
  normally and under ASan/UBSan with
  leak detection (upstream shared library/Rust uninstrumented). The adapter
  asserts readiness only after active background capture, exact deduplicated
  `NONE → NEEDED → NEEDED|PRESENT → PRESENT → NEEDED` lift transitions,
  100 ms two-frame clean lifts, numerical summary domain/fields, two-clear-frame flicker tolerance and 50-frame darker-only
  idle background refresh. The integration fixture releases all GVariant refs.

## Protocol and ownership

Open checks C ABI ≥2 before claiming USB, reads `00 0c` dimensions (4 bytes on
`83`, odd/odd +1), rejects anything but 150×52, then reads `40 19` firmware (BE16).
Commands use OUT `01`; images use IN `82` (15600 bytes); no pre-scan is used.

For firmware ≥0138, prepare reads a **pre-LED** `00 09` frame and `40 24` mean
(the verified firmware encoding is `hi * 0xff + lo`). Only a mean difference
**>500** starts `40 23` calibration: 50 ms polls, at most 100, requiring `01→03`.
Stalls/status or calibration-transfer errors warn and continue, never fail the
press solely for calibration. Cancellation still aborts. Then `40 31` enables
LED and `00 09` captures the active background. Preparation is reused across
presses within an action; every frame is rotated by Rust and checked as 14-bit.
**NEEDED is emitted only after active background capture**, never during prepare.
Fifty consecutive idle clear frames whose means are strictly below the current
background refresh it; touch/equal/brighter frames reset this counter.
Zero background is supported: synthetic ~6000 ADC frames give **100% touch
coverage** against zero using the unchanged 1200 delta / 12% coverage defaults.

Touched frames and relative monotonic timestamps (first = 0) form one burst:
5 ms extra polling, maximum **26 polls / 650 ms**; three clear frames finish
when elapsed **>=80 ms**. Two touched frames suffice for a clean ~100 ms tap;
TOO_SHORT is used only for **<2 frames or <70 ms**. **>=8 frames, >=200 ms,
>=3 consecutive steady frames**, mean absolute diff **<=110**, finish early.
Only touched frames
are fed to Rust. Ten consecutive clear frames gate the next press, including
internal quality retries and subsequent actions. Capture reports NEEDED|PRESENT
(HOLD STILL); the lift wait reports **PRESENT only**, then ten clear frames change
it to **NEEDED** (PLACE FINGER). This guarantees a flag change and notification,
not a repeated NEEDED that leaves the GUI stuck on LIFT. No low-score retry sampling.
Verify/identify pre-decode every stored template before starting USB capture;
identify chooses the highest-scoring **matched** candidate. Quality-only retries
are internal (three extra presses); exhausted unusable input reports one retry
error, then completes. libfprint's `result_reported` permits **one** match report
per action, not one report per internal attempt.

Enrollment calls `elanpress_enroll_new(width, height, 0)`: Rust **Completed** at
**>=10 accepted patches plus 9/9 lit zones**, or the **24-patch safety ceiling**, before storing
`(qqqay)` = `(2, 150, 52, EPTPL001 bytes)` as `FPI_PRINT_RAW`; v1 is not migrated.
Exported bytes are copied into GVariant and freed only with the Rust buffer API.
Progress accepts a floating `FpPrint` with an 80×48 grayscale coverage image
(`0→0`, otherwise `min(255,64+48*c)`) and raw telemetry
`(uuuyddd(ddddddddd))`: outcome, accepted, target, guidance byte, pose x/y/angle,
9 sector fills. **target=0** identifies coverage-driven mode while accepted is
always the actual stored patch count (at most 24). `nr_enroll_stages=100` and
`completed_stages` is **PercentComplete**, not a patch count. The shared pure
`elanpress_coverage_percent()` helper uses 85% zone-threshold fill + 15% minimum
patch reinforcement, floors to an integer, and caps at 99 until Completed (100).
Accepted progress applies `MAX(previous, MAX(1, pct))`; every retry reuses the
previous percentage, never its accepted-patch count. The GVariant signature is
unchanged. `work/elanpress/libfprint/fpi-device.c` was inspected: the setter only
requires `enroll_stages > 0`, with **no upper-bound check**; enroll-progress forwards
the integer to its callback without requiring single-step increments. Thus 100
percentage stages fit the standard libfprint/fprintd progress contract.

This revision's constructor is `fp_print_new` (there is no
`fpi_print_new`). `fp_print_get_image()` and ordinary `fpi-data` property access
work; retry progress passes **NULL print + retry error**, never both. Retry text
ends in `[guidance=<token> reason=<reason>]` for M3-3 (legacy tags still parse).
Quality distinguishes contact <0.23 from blur. Friendly reasons:

- `Press a bit firmer on the sensor [guidance=center reason=low-contact]`
- `Hold finger still for a moment [guidance=center reason=blurry]`
- `Same exact spot — shift slightly or tilt finger [guidance=<token> reason=duplicate]`
- `Too quick — rest finger briefly (~0.3s) [guidance=center reason=too-short]`

`RetryNeedOverlap` text/enum remain compatible but the guided core no longer emits
that outcome. Enrollment accepts quality-passing disconnected regions using
nominal guided placement (see `m3-mosaic.md`); verification is unchanged.

Every enroll/verify press emits an `fp_dbg` summary with `action`, `stage`, `outcome`,
`score`, `novelty`, `contact`, `frames`, `duration_ms`. Verification novelty is 0
(not applicable), score is the maximum diagnostic score even on no-match; capture
errors use outcome -1, core errors -2 and unavailable metrics 0. No raw pixels.
The adapter explicitly sets `G_LOG_DOMAIN="libfprint"` (overriding upstream's
component suffix), so `G_MESSAGES_DEBUG=libfprint` includes these summaries.
Keep redirected live logs beneath `private/` with mode 0600; the launcher uses
umask 077. GLib `g_debug` writes to **stdout**, so capture both streams, e.g.
`G_MESSAGES_DEBUG=libfprint ./scripts/run-enroll-gui.sh --finger right-middle > private/gui-enroll/live-debug.log 2>&1`
(manual opt-in only). No logs are enabled by default. Offline build/test log:
`private/coverage-driver-build.txt` (0600).

Final templates and progress telemetry are
distinct payloads. Session/template handles, bursts and backgrounds are freed
on completion/cancel/close/finalize; pending transfers own their USB buffers and
check cancellation before using cleared action resources.

This is isolated integration, **not authentication readiness or hardware/TAR/FAR
acceptance**. The current A/B development run completes at A11 with 10 patches, 9/9 lit, 100%, B 10/10 and negatives 0/40; no claim of production
10/10 reliability is made. No `/usr`/`/etc`, fprintd, PAM or physical USB access,
and no git commit, are part of this milestone.
