# M3-1: offline mosaic engine and C integration boundary

## Result

Implemented in pure Rust `std`, with **zero crates.io dependencies**. This is an
**offline core/ABI milestone**, not permission to deploy authentication or claim
population FAR. Enrollment ergonomics are shared with the isolated driver/GUI;
this revision accessed no physical USB or system authentication.

Latest numerical run (`private/m3-mosaic-eval.txt`, mode 0600):

- **A1..A15 coverage-driven enrollment:** 14 accepted, one duplicate retry, no quality/overlap retries; **38%, 2/9 full zones**, not completed. Coverage progresses as `3,7,11,11,11,16,22,22,27,27,33,33,33,38,38%`. The historical unguided session cannot supply 19 dedicated coverage units. Partial diagnostic template: **123,264 bytes**, encode **29.317 ms**, decode/precompute **29.781 ms**. Real driver persistence still requires Completed.
- Partial A-only enrollment verifies held-out **B 10/10**, **C/MirrorB/VFlipB/Rot180B 0/40**. Genuine range **0.831937850–0.898153543**, highest negative **0.631022513**, gap **0.200915337**. B four-worker mean/median/max **41.587/41.865/45.507 ms**; raw preprocessing + verify mean **50.163 ms**.
- **All 15 A presses** independently exported for codec/verification: **132,067 bytes**, encode **39.367 ms**, decode **34.334 ms**; B **10/10**, each negative group **0/10**, four-worker B mean **48.026 ms**. Winning score delta **0.002961665**, all **50/50 decisions identical** to original floating gallery.
- **20-patch A-only size/latency stress:** A15 plus five repeated A patches (no extra coverage or independent evidence), **176,082 bytes**, encode **47.913 ms**, decode/precompute **43.161 ms**. B **10/10**, negatives **0/40**; four-worker mean/median/max B **65.169/65.099/68.084 ms**. Negative group means C/MirrorB/VFlipB/Rot180B: **44.367/56.324/57.214/56.652 ms**. These load-sensitive timings were measured while rebuilding the isolated driver. **B never enters any template.**
- Independent synthetic textures exercise full guidance, not biometric accuracy: core completes at scan **3 (11%)**, every inner ring at **11 (55%)**, every wide rim at **19 (100%, 9/9)**. A single press advances exactly one zone. Safety cap exports **28 patches / 246,506 bytes** even with dark zones; fixed-target mode remains supported.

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

## Enrollment and two-ring coverage (`mosaic.rs`)

`ProcessedFrame` aliases `RidgeImage`; `process_record`/`feed_raw_sequence` share steady-five-frame fusion. Quality floors remain **1800 pixels AND contact >=0.23, coherence >=0.50, contrast >=80**. `private/m2-diagnose.txt` reports A/B/C mean coherence **0.882465/0.899713/0.829208**. Live RetryQuality contact 0.404/0.644 does not identify which other gate failed: coherence was not logged. There is insufficient curved-edge evidence to justify lowering it to 0.42; flat/invalid quality regressions remain in force. Clarity is now logged by enrollment without changing verification or the ABI.

C target **0** selects coverage-driven **min16/max28**. Explicit C targets **1..=28** complete at their fixed count (the prior 1..24 remain compatible); Rust legacy default stays target12/max20, with explicit fixed targets up to32. EPTPL001, report layouts, signatures, enum values and API version **2** are unchanged; only coverage constants/comments change in the regenerated header.

The 80×48, 4px/cell map retains saturating contact counts. **It no longer determines sector fill.** Explicit bounded `zone_units[9]` records one primary zone per accepted press:

- Center uses three units: **0 → .34 → .67 → 1**. Eight outer sectors N/NE/E/SE/S/SW/W/NW each use two units: **0 → .5 (inner-edge) → 1 (wide-edge)**. Full/"lit" means **>=.99**, not partial contact spill.
- Anchor credits Center. Connected scores **>0.70** compose real geometry from the best patch; during Phase1 a pose within `|x|<50, |y|<30` credits Center. Otherwise angular position credits only one sector, and only with **novelty >=.05 OR minimum angle difference >=10°**. A near-center new tilt may credit the guided *inner* ring, never a wide rim.
- Disconnected scores **<=0.70** credit only the guided zone. Inner nominal poses remain Center `(0,0)`, N/S `(0,±42)`, E/W `(±75,0)`, diagonals `(±55,±34)`; outer poses multiply coordinates by **1.4**. These are visual hints, not measured physical alignment. A compact 32×16px elliptical footprint is stamped there; connected contacts retain their full real projection. A separate full projected support grid measures novelty, so compact display stamps cannot make exact replays look novel.
- The existing exact immobile repeat gate is unchanged: **patches>=2 AND score>.86 AND novel<.04 AND min_angle<8° AND min_distance<8px**. Rejected feeds never mutate the gallery, grid or zone units. A6 replay checks retain this behavior even after nominal disconnected placement.

Guidance is **Phase1 Center until full; Phase2 all eight inner rings; Phase3 all eight wide rims**. Each outer phase selects the lowest eligible fill, ties **E,W,NE,NW,SE,SW,N,S**. Completion requires **>=16 patches AND 9/9 full zones**, or the **28 accepted-patch ceiling**. Honest dedicated completion takes **19 accepted scans (3+8+8)**. Retries do not count against the accepted-patch ceiling; further completed feeds are immutable. Legacy fixed mode keeps its three-center-tap guidance and quality-retry override.

PercentComplete is **`floor(100 * sum(sector_fill) / 9)`**, capped at **99** before Completed and **100** afterwards, including safety-cap completion. Rust, driver and GUI share these semantics; `snapshot.progress` remains raw grid occupancy, not enrollment completion or confidence. A capped enrollment must not invent full areas in its telemetry or GUI.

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

**62 workspace tests passed** (40 core, 20 capture unit, one offline capture CLI, one bench), plus doc tests. Coverage tests exercise connected/disconnected no-spill updates, three phases, 19-scan completion, near-center tilt restrictions, exact duplicate nonmutation, the 16-patch floor, 28-patch ceiling/codec, immutable completion, and legacy fixed mode. Existing quality, matcher anti-impostor, hostile codec, pose/sign and ownership tests remain enabled. Clippy `-D warnings`, fmt, regenerated-header byte comparison, strict debug/release C FFI smoke tests, isolated driver tests and GUI tests pass. C integration/state suites also run under ASan/UBSan with leak detection; Rust/upstream libraries are not sanitizer-instrumented. Numerical report remains `private/m3-mosaic-eval.txt` (0600). No physical USB, system authentication changes, biometric image/template export or git commit.
