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

- Rust: **56 tests passed**, clippy `-D warnings` and formatting passed.
- Fresh isolated build passed; **zero warnings in `elanpress.c`**, compiled with
  `-Wall -Wextra -Werror`. One unchanged upstream NBIS warning remains in
  `nbis/mindtct/remove.c:1377` (`removed` set but unused).
- All three unit suites passed: `fpi-assembling`, `fpi-ssm`, `fpi-device`.
- `tests/test-libfprint-driver.c` compiled with `-Wall -Wextra -Werror` and passed:
  explicit local `.so` load, `FP_DRIVERS_ALLOWLIST=elanpress`, context construction
  **without enumerate/get_devices**, real synthetic Rust `EPTPL001` export,
  `FP3` serialization/deserialization with identical v2 payload, positive verify,
  guidance/telemetry, and rejection of missing/v1/wrong-dimension/corrupt blobs.
- `nm -D --defined-only`: **zero exported `elanpress_*` symbols**, including the
  core/enrollment/template/buffer APIs. `dlsym` checks also pass.
- `driver/elanpress/test-adapter.c` compiles the production adapter with mocked
  USB submissions, real SSM/timers and Rust: dimensions/odd-index fix, firmware,
  calibration ordering/skip/100-poll stall/status/transport errors, all burst end
  rules, ten-clear-frame lift gating, malformed ADC frames, in-burst cancellation,
  and progress-image ownership pass. An additional ASan/UBSan + leak-detection
  run of this adapter test passed (upstream shared library/Rust uninstrumented).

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
Zero background is supported: synthetic ~6000 ADC frames give **100% touch
coverage** against zero using the unchanged 1200 delta / 12% coverage defaults.

Touched frames and relative monotonic timestamps (first = 0) form one burst:
5 ms extra polling, maximum 22 polls / 550 ms; two clear frames finish (fewer
than three touched frames → TOO_SHORT); ≥12 frames, ≥300 ms and four consecutive
steady touched frames (mean absolute diff ≤80) finish early. Only touched frames
are fed to Rust. Ten consecutive clear frames gate the next press, including
internal quality retries and subsequent actions. No low-score retry sampling.
Verify/identify pre-decode every stored template before starting USB capture;
identify chooses the highest-scoring **matched** candidate. Quality-only retries
are internal (three extra presses); exhausted unusable input reports one retry
error, then completes. libfprint's `result_reported` permits **one** match report
per action, not one report per internal attempt.

Enrollment requires Rust **Completed** at 15 accepted patches before storing
`(qqqay)` = `(2, 150, 52, EPTPL001 bytes)` as `FPI_PRINT_RAW`; v1 is not migrated.
Exported bytes are copied into GVariant and freed only with the Rust buffer API.
Progress accepts a floating `FpPrint` with an 80×48 grayscale coverage image
(`0→0`, otherwise `min(255,64+48*c)`) and raw telemetry
`(uuuyddd(ddddddddd))`: outcome, accepted, target, guidance byte, pose x/y/angle,
9 sector fills. This revision's constructor is `fp_print_new` (there is no
`fpi_print_new`). `fp_print_get_image()` and ordinary `fpi-data` property access
work; retry progress passes **NULL print + retry error**, never both. Retry text
ends in `[guidance=<token>]` for M3-3. Final templates and progress telemetry are
distinct payloads. Session/template handles, bursts and backgrounds are freed
on completion/cancel/close/finalize; pending transfers own their USB buffers and
check cancellation before using cleared action resources.

This is isolated integration, **not authentication readiness or hardware/TAR/FAR
acceptance**. M3-1/M2 coverage limitations still apply; no claim of production
10/10 reliability is made. No `/usr`/`/etc`, fprintd, PAM or physical USB access,
and no git commit, are part of this milestone.
