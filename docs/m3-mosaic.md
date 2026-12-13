# M3-1: offline mosaic engine and C integration boundary

## Result

Implemented in pure Rust `std`, with **zero crates.io dependencies**. This is an
**offline core/ABI milestone**, not permission to deploy authentication or claim
population FAR. Enrollment ergonomics are shared with the isolated driver/GUI;
this revision accessed no physical USB or system authentication.

Latest numerical run (`private/m3-mosaic-eval.txt`, mode 0600):

- **Historical A1..A15 enrollment:** **11 accepted patches, 65%, center full**, four duplicate retries, no quality/overlap retries, **zero stalled accepts**. It correctly remains incomplete: 15 historical presses cannot supply 17 accepted units. Export `private/m3-mosaic.eptpl`: **96,855 bytes** (0600), encode **24.757 ms**, decode/precompute **23.984 ms**.
- Decoded partial template: **B 10/10**, **C/MirrorB/VFlipB/Rot180B 0/40** (each negative group0/10). Genuine range **0.808498085–0.898153543**, highest negative **0.631022513**, gap **0.177475572**. B four-worker mean/median/max **39.074/38.459/46.990 ms**; raw preprocessing + verify mean **42.522 ms**.
- **All 15 A presses** for codec fidelity: **132,067 bytes**, encode **32.903 ms**, decode **36.856 ms**; B10/10, negatives0/40. Maximum score delta **0.002961665**, all50/50 decisions identical to original float gallery.
- **17-patch A-only size/latency fixture:** A15 plus two repeated A patches (**not extra coverage or independent evidence**), **149,673 bytes**, encode **40.898 ms**, decode **39.697 ms**. B10/10, negatives0/40; four-worker B mean/median/max **61.605/58.744/72.565 ms**. All-group maximum **86.218 ms** (MirrorB); genuine verification meets the <80ms target in this run. **B never enters any template.** Timings depend on load.
- Synthetic independent textures test progression, not biometric accuracy: center completes at **5 units (29%)**, then three symmetric edge passes end at **9 (53%),13 (76%),17 (100%)**. Exact percentages **6,12,18,24,29,35,41,47,53,59,65,71,76,82,88,94,100**. Cap24 tested independently; fixed C targets1..28 and codec1..32 remain compatible.

**Only matcher rotation search expands**: coarse **−56..56° by8° (15 angles)**,
adjacent4° samples around top coarse angles, existing0.5° refinement unchanged.
Full2D BLPOC/fine detail/tangent/anisotropic uniqueness and **strict score >0.70**
are untouched; synthetic ±50° genuine/mismatch/mirror regression passes.
These inspected development sessions do not establish population FAR, independent
validation or production readiness. No physical sensor was accessed.

## Codec (`template.rs`)

All multibyte fields are little-endian; floats are IEEE binary32. No native Rust
layout is serialized. Exact length is `22 + patch_count * 8803` bytes.

| Offset | Field |
|---|---|
| 0..8 | ASCII `EPTPL001` |
| 8..10 | u16 version = 1 |
| 10..12 | u16 flags = 0; unknown flags rejected |
| 12..16 | u16 width = 150, u16 height = 52 (only supported dimensions) |
| 16..18 | u16 patch count, 1..32 |
| 18.. | fixed-length patches |
| last 4 | IEEE CRC32 of every preceding byte |

Each patch: three f32 canvas pose values `(x,y,angle_deg)`, then four f32 quality
values `(contact_fraction, ridge_contrast, coherence, clarity)`, then 7800 signed
ridge bytes, then 975 mask bytes. Quantizer is
`round(clamp(v / 3, -1, 1) * 127)`; -128 is invalid. Mask bit `i % 8` in byte
`i / 8` is row-major pixel i (LSB first). Stability is transient, not serialized.
Patch zero must have pose `(0,0,0)`. Nonfinite poses/quality, out-of-range bounded
quality summaries, bad headers/CRC, trailing/truncated data and >4 MiB are rejected
before gallery preparation. Fixed dimensions/counts bound allocations and CPU.
CRC detects corruption, **not malicious replacement**; protect blob provenance.
No encryption, identity labels, raw ADC pixels, orientation arrays or FFTs in blob.

Reconstruction restores f32 normalized ridges and contact, recomputes smoothed
structure-tensor doubled-angle orientation, and prepares half-resolution BLPOC
spectra. `FingerTemplate` retains the prepared gallery for subsequent verifies.

### Codec-stable matcher geometry

Simply rounding storage changed discrete pose/local-shift/offpeak sampling choices,
producing score jumps despite unchanged decisions. The shared matcher now derives
**geometry only** from an idempotent codec-canonical field: coarse FFT proposals,
rigid refinement, the single shared +/-1px displacement field and directional
sampling use the same geometry before/after serialization. The original f32 image
is retained for actual NCC, local evidence, phase, fine/tangent detail and area
scoring; original orientation still supplies orientation consistency. Decoded
orientation is reconstructed rather than saved. This is not a benchmark comparing
two already-quantized identity galleries, nor a claim of historical M2 bit identity.
No weights, support gates, detail channels or acceptance thresholds were removed.

Broader M2 regression (`private/m2-eval.txt`,0600) reran **both** frame
ablations, swapped/cropped galleries and all transforms with the wider search.
Full combined scores have zero false accepts in every required negative group. A LOO and
swapped A remain 14/15, full B 10/10 and cropped B 9/10; sequential/four-worker
scores and component ablations remain bit-identical. Diagnostic component-only
ablations still false-accept and are never used for authorization.

## Windows Hello five-region enrollment (`mosaic.rs`)

`ProcessedFrame` aliases `RidgeImage`; `process_record`/`feed_raw_sequence` share steady-five-frame fusion. Quality floors remain **1800 pixels AND contact >=0.23, coherence >=0.50, contrast >=80**. Clarity remains diagnostic. Only the matcher rotation range changes; security threshold and all anti-impostor checks are untouched.

The five regions match Microsoft's `WINBIO_EXTENDED_ENROLLMENT_STATUS.Fingerprint` fields: **Center, TopEdge, RightEdge, BottomEdge, LeftEdge**. The scan quotas/guidance here are our policy, not a claim about Microsoft's internal enrollment algorithm.

C target **0** selects two-phase coverage-driven **17 units/max24**. Explicit C targets **1..=28** retain fixed-count completion and legacy four-center/two-edge fills; Rust default remains target12 (max24), explicit Rust fixed targets allow up to32. EPTPL001, report layouts, signatures, enum values and API version **2** are unchanged; regenerated header changes constants/comments only.

The 80×48, 4px/cell heatmap retains saturating contact counts but **does not determine completion**. One accepted press credits exactly one real region:

| Region | ABI slot | Units / fill |
|---|---|---|
| Center | 0 | 5: 0 / .20 / .40 / .60 / .80 / 1 |
| Top | 1 (N) | 3: 0 / .333 / .667 / 1 |
| Right | 3 (E) | 3: 0 / .333 / .667 / 1 |
| Bottom | 5 (S) | 3: 0 / .333 / .667 / 1 |
| Left | 7 (W) | 3: 0 / .333 / .667 / 1 |

Diagonal slots2/4/6/8 are **min(adjacent cardinals)**, not independent scans or percentage weights. Nine-float ABI/GVariant unchanged. GUI shows no numerical counts or percentages; internal full-region checks use only the five real slots at>=.99.

- **Phase1:** until Center has five units, credit Center regardless of connectivity/pose. RetryMoveFinger only when **patches>=2 AND connected AND score>.90 AND novel<.03 AND min_angle<6° AND min_distance<6px**. Natural variation is deliberately forgiving.
- **Phase2:** before crediting any edge, reject **connected AND score>.82 AND min_distance<18px AND min_angle<12°**, including re-pressing an enrolled center. Novelty is irrelevant to this gate: fresh projected support must not hide a near-duplicate. Retry leaves gallery/grid/fills unchanged.
- Otherwise **accept immediately**, even disconnected score0 outer edges. Never require overlap; RetryNeedOverlap is never emitted. If connected and **|x|>=18 OR |y|>=12**, classify the dominant cardinal by **|x|/18 vs |y|/12** (horizontal ties), and credit it if below3 units.
- Otherwise credit the **currently guided unfinished cardinal**; an accepted press always advances exactly one real unit. Angle changes, low scores and already-full landed regions must not silently stall progress.
- Center guidance until full; then least-filled cardinal, stable ties **Right, Left, Top, Bottom**, three symmetric depth passes. No diagonal coverage guidance. Legacy fixed-target mode retains its old duplicate gate and four-center cues.
- Disconnected nominal placements are only UI hints: Center `(0,0)`, Top/Bottom `(0,±42)`, Right/Left `(±75,0)`, second-edge coordinates ×**1.4**. A compact 32×16px elliptical hint is stamped; connected contacts retain their real full projection. A separate full projected support grid measures novelty.
- The recorded `private/gui-enroll/live-debug.log` has seven accepted matches around .876–.930 in the old12-patch run. Its novelty-dependent retry gate could still award edge credit to strong near-repeats. The new phase2 distance/angle gate blocks these regardless of novelty, while allowing real moves. Scores alone do not establish anatomical location; independent guided hardware validation remains necessary.

Completion requires **center5 AND each cardinal3**, or **24 accepted patches**. Normal progression finishes with **17 accepted presses (5+3+3+3+3)**; retries do not count, completed feeds are immutable. The cap is defensive and not normally reachable through public feeds with guaranteed unit credit. Tests simulate deficient internal credits to exercise it.

Rust/driver/GUI percentage is **round(100*(5*Center+3*(Top+Right+Bottom+Left))/17)**, capped99 until Completed and100 afterwards. `snapshot.progress` stays raw grid occupancy. Cap completion never fabricates region fills; GUI warns if any remain dim.

These remain **guided scan credits, not proof of anatomical coverage**. Fallback credits trust compliance with the cue. Historical unguided A now truthfully remains partial; synthetic completion proves progression only, not real four-edge capture or improved live-edge TAR. A fresh guided study is still necessary.

Enrollment trusts quality, **not identity**: the same finger must be presented throughout a trusted enrollment. Verification still compares all stored patches without a geometric score bonus. Guided disconnected coverage is illustrative, not a calibrated reconstruction.

Verification compares **all** patches. `matched` is always `best_score > 0.70`;
quality_ok reports the matcher contact-support gate (>=1800), not enrollment
quality. Implied probe poses are composed with every stored patch pose. Secondary
scores >=0.55 within 12 px and 8° of the winner count as consistent neighbors,
**including the winner**; RMS positional residual is also available in Rust.
There is no multi-patch score boost or lower-threshold acceptance.

## C ABI v2

`ffi.rs` and generated `include/elanpress_core.h` preserve all four M0 symbols,
signatures, defined-input semantics and status values (OK=0, INVALID_ARG=1).
Pre-slice alignment/length checks additionally reject invalid M0 inputs safely.
ABI version 2 advertises nine new functions: enrollment new/feed/export/free,
template decode/count/verify/free, and exported-buffer free. Reports and enums use
`repr(C)`; handles are opaque. Guidance enum values are 0..9 in the requested
order; enrollment outcomes are Accepted=0, Completed=1, RetryQuality=2,
RetryNeedOverlap=3, RetryMoveFinger=4.

- Frames are concatenated **row-major** u16 ADC frames, count 1..256, 7800 pixels
  each; timestamps are count nondecreasing u32 milliseconds since press onset.
  Use M0 rotation first if input is still ELAN column-major wire bytes.
- Optional background: NULL or 7800 u16. Optional grid: NULL or >=3840 writable
  bytes; invalid capacity is rejected **before consuming the press**.
- Callers must supply live, aligned, correctly sized allocations and obey the
  nonaliasing/lifetime contracts in the header. No C ABI can validate arbitrary
  dangling pointers, forged handles or double frees. Do not share a session
  concurrently. New fallible operations catch Rust unwinding; status must be checked.
- Decode/export failure clears ownership outputs to NULL/0. Other reports are
  meaningful only on OK. Free handles exactly once; NULL frees are allowed.
- Exported byte buffers are boxed Rust slices: use **only**
  `elanpress_buffer_free(ptr, exact_len)`, never C free/realloc. Copy into the
  `FpPrint` GVariant or arrange a destroy callback respecting that contract.
  A decoded handle owns its reconstruction independently of the source buffer.

The C test covers anchor, reinforcement, disconnected acceptance, quality retries, a shifted+rotated
neighbor, completion, heatmap/pose, corrupted and truncated blobs, independent
ownership, genuine/impostor/mirror verification, null/length/capacity errors and
all frees. This is the boundary for a thin driver/UI, not their implementation.

## Reproduction and validation

All commands ran inside `nix develop --offline`:

```sh
umask 077
cargo test --workspace --offline
cargo clippy --workspace --all-targets --offline -- -D warnings
cargo fmt --check
cbindgen --config crates/elanpress-core/cbindgen.toml --crate elanpress-core \
  --output private/elanpress-core-m3-generated.h
cmp private/elanpress-core-m3-generated.h crates/elanpress-core/include/elanpress_core.h
cargo build --workspace --offline
cc -std=c11 -Wall -Wextra -Werror -I crates/elanpress-core/include \
  tests/test-core-ffi.c target/debug/libelanpress_core.a -ldl -lpthread -lm \
  -o private/test-core-ffi-debug
private/test-core-ffi-debug
# Repeat build/link/run with --release and target/release/libelanpress_core.a.
cargo run --release --offline -p elanpress-bench -- mosaic-eval private/raw-dataset
cargo run --release --offline -p elanpress-bench -- eval private/raw-dataset \
  > private/m2-eval.txt
```

**64 workspace tests passed** (42 core,20 capture unit,one offline capture CLI,one bench), plus doc tests. Tests include ±50° genuine and strong mismatch/mirror rejection, five natural center feeds→edge transition, phase2 center-repeat rejection despite fresh support, real shift/tilt/disconnected acceptance, per-accept progress, three depth passes/diagonals/exact percentages,17-unit completion, cap24/codec, immutable completion and legacy fixed-target mode. Existing quality/anti-impostor/hostile codec/pose/ownership tests remain enabled. Clippy `-D warnings`, fmt, generated-header byte comparison, strict debug/release C FFI, driver3/3 and GUI6/6 suites pass, including normal+ASan/UBSan/leaks C runs. Rust/upstream libraries are not sanitizer-instrumented. Numerical reports/template stay in `private/`0600. No USB, system authentication changes, biometric export or git commit.
