# M3-1: offline mosaic engine and C integration boundary

## Result

Implemented in pure Rust `std`, with **zero crates.io dependencies**. This is an
**offline core/ABI milestone**, not permission to deploy authentication or claim
population FAR. Enrollment ergonomics are shared with the isolated driver/GUI;
this revision accessed no physical USB or system authentication.

Latest numerical run (`private/m3-mosaic-eval.txt`, mode 0600):

- **A1..A15 five-region enrollment:** **12 accepted patches, 100%, 5/5 regions**, first Completed at **A13**; one duplicate retry, no quality/overlap retries, **zero stalled accepts**. Every accepted press adds exactly one of twelve units. Further feeds are immutable. The exported `private/m3-mosaic.eptpl` is **105,658 bytes** (0600, `EPTPL001`), encode **25.155 ms**, decode/precompute **24.914 ms**.
- The exported/decoded 12-patch template verifies held-out **B 10/10**, **C/MirrorB/VFlipB/Rot180B 0/40** (each negative group 0/10). Genuine range **0.831937850–0.898153543**, highest negative **0.631022513**, gap **0.200915337**. B four-worker mean/median/max **36.113/36.343/39.992 ms**; raw preprocessing + verify mean **38.457 ms**.
- **All 15 A presses** independently exported for codec fidelity: **132,067 bytes**, encode **31.017 ms**, decode **31.484 ms**; B **10/10**, negatives **0/40**. Maximum score delta **0.002961665**, all **50/50 decisions identical** to the original floating gallery.
- **20-patch A-only size/latency stress:** A15 plus five repeated A patches (no extra coverage or independent evidence), **176,082 bytes**, encode **42.484 ms**, decode **41.187 ms**. B **10/10**, negatives **0/40**; B mean/median/max **56.188/56.399/64.273 ms**. **B never enters any template.** Timings are load-sensitive.
- Independent synthetic textures exercise coverage/guidance, not biometric accuracy: Center finishes at scan **4 (33%)**, all four mid-edges at **8 (67%)**, all four wider edges at **12 (100%, 5/5)**. Exact rounded percentages: **8,17,25,33,42,50,58,67,75,83,92,100**. Safety cap remains **20**; fixed-target C enrollment up to **28** and the 1..32-patch codec remain compatible.

**Matcher code and verification are unchanged**: full 2D BLPOC + fine detail +
tangent + anisotropic uniqueness, strictly `score > 0.70` against every patch.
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

Broader M2 regression (`private/m3-m2-regression.txt`, 0600) reran **both** frame
ablations, swapped/cropped galleries and all transforms. Full combined scores have
zero false accepts in every required real/synthetic negative group. A LOO and
swapped A remain 14/15, full B 10/10 and cropped B 9/10; sequential/four-worker
scores and component ablations remain bit-identical. Diagnostic component-only
ablations still false-accept and are never used for authorization.

## Windows Hello five-region enrollment (`mosaic.rs`)

`ProcessedFrame` aliases `RidgeImage`; `process_record`/`feed_raw_sequence` share steady-five-frame fusion. Quality floors remain **1800 pixels AND contact >=0.23, coherence >=0.50, contrast >=80**. Clarity is diagnostic, not a relaxed gate. No matcher code, security threshold or anti-impostor checks change.

The five regions match Microsoft's `WINBIO_EXTENDED_ENROLLMENT_STATUS.Fingerprint` fields: **Center, TopEdge, RightEdge, BottomEdge, LeftEdge**. The scan quotas/guidance here are our policy, not a claim about Microsoft's internal enrollment algorithm.

C target **0** selects coverage-driven **min12/max20**. Explicit C targets **1..=28** retain fixed-count completion; Rust default remains target12/max20, and explicit Rust fixed targets allow up to32. EPTPL001, report layouts, signatures, enum values and API version **2** are unchanged; regenerated headers change coverage constants/comments only.

The 80×48, 4px/cell heatmap retains saturating contact counts but **does not determine completion**. One accepted press credits exactly one real region:

| Region | ABI slot | Units / fill |
|---|---|---|
| Center | 0 | 4: 0 / .25 / .50 / .75 / 1 |
| Top | 1 (N) | 2: 0 / .50 / 1 |
| Right | 3 (E) | 2: 0 / .50 / 1 |
| Bottom | 5 (S) | 2: 0 / .50 / 1 |
| Left | 7 (W) | 2: 0 / .50 / 1 |

Diagonal slots 2/4/6/8 are **min(adjacent cardinals)**, not independent scans, targets or percentage weights. This preserves the nine-float ABI/GVariant layout. Full-region counters count only these **five** regions at >=.99.

- Until Center has four units, every quality-passing, nonduplicate press credits Center, regardless of connectivity or pose.
- Afterwards, a connected score **>0.70** retains the composed true geometric pose. If **|x|>=18 OR |y|>=12**, classify the dominant cardinal by normalized displacement **|x|/18 vs |y|/12** (ties horizontal; x right, y down). Credit that actual region if it has <2 units.
- Otherwise credit the **currently guided unfinished cardinal**, including disconnected presses, central angle/shift variation and a connected landing in an already-full region. There is **no second novelty gate that accepts a press without progress**. One scan never increments multiple real regions; derived diagonals may change smoothly too.
- Guidance is Center until full, then the least-filled cardinal with stable ties **Right, Left, Top, Bottom**. This naturally scans all four mid-edges before all four wider edges. Coverage-driven cues never emit diagonals. Legacy fixed-count mode retains its enum and quality-retry override, with four initial Center cues.
- Disconnected nominal placements are only UI hints: Center `(0,0)`, Top/Bottom `(0,±42)`, Right/Left `(±75,0)`, second-edge coordinates ×**1.4**. A compact 32×16px elliptical hint is stamped; connected contacts retain their real full projection. A separate full projected support grid measures novelty.
- The gentle exact-duplicate guard is unchanged: **patches>=2 AND connected AND score>.86 AND novel<.04 AND min_angle<8° AND min_distance<8px** returns RetryMoveFinger, without accepting or mutating gallery/grid/units. A6 replay checks exercise this even after disconnected nominal placement.

Completion requires **>=12 patches AND all five regions full**, or the **20-patch safety ceiling**. Normal progression always finishes with **12 accepted scans (4+2+2+2+2)**; retries do not count. Completed feeds are immutable. The ceiling is defensive, not normally reachable via public quality-passing feeds with guaranteed unit credit.

Rust/driver/GUI percentage is **round(100 * (4*Center + 2*(Top+Right+Bottom+Left)) / 12)**, capped **99** until Completed and **100** afterwards. `snapshot.progress` remains raw grid occupancy. A defensive capped completion never fabricates full region fills.

These are **guided scan credits, not proof of measured anatomical coverage**. In particular, fallback credits trust that the user follows the highlighted cue. Historical unguided A reaching 100% proves progression and held-out matching, not physical four-edge capture or improved edge TAR; a fresh guided real-sensor study remains necessary.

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
  > private/m3-m2-regression.txt
```

**62 workspace tests passed** (40 core, 20 capture unit, one offline capture CLI, one bench), plus doc tests. Coverage tests exercise connected/disconnected one-real-region updates, novel=0/full-landed-region fallback, cardinal geometric precedence/boundaries, derived diagonals, exact percentage/cue sequences, 12-scan completion, duplicate nonmutation, the 12-patch floor, 20-patch safety ceiling/codec, immutable completion and fixed-count mode. Existing quality, matcher anti-impostor, hostile codec, pose/sign and ownership tests remain enabled. Clippy `-D warnings`, fmt, regenerated-header byte comparison, strict debug/release C FFI, isolated driver and GUI checks pass. C integration/state tests also pass ASan/UBSan with leaks; Rust/upstream libraries are not sanitizer-instrumented. Numerical report and exported template remain under `private/` (0600). No physical USB, system authentication changes, biometric export outside `private/` or git commit.
