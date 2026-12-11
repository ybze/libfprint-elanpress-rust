# M3-1: offline mosaic engine and C integration boundary

## Result

Implemented in pure Rust `std`, with **zero crates.io dependencies**. This is an
**offline core/ABI milestone**, not permission to deploy authentication or claim
population FAR. Enrollment ergonomics are shared with the isolated driver/GUI;
this revision accessed no physical USB or system authentication.

Latest numerical run (`private/m3-mosaic-eval.txt`, mode 0600):

- Sequential **A1..A15**: **12/12 Completed at A13**; **0 quality, 0 overlap,
  1 exact-duplicate retry** (A10). A14/A15 are non-mutating completed feeds.
  Coverage **1373/3840 cells (35.7552%)**; enrollment processing 572.476 ms total,
  excluding acquisition. Disconnected A6 is accepted at its guided nominal zone.
- Completed 12-patch **EPTPL001: 105,658 bytes**; construct/serialize **24.774 ms**,
  deserialize/precompute **25.396 ms**. All verification below uses the decoded
  completed template, not the separate fifteen-patch fidelity gallery.

| Probes | Accepted | Score range | Mean / median / max verify ms (4 workers) |
|---|---:|---|---|
| B genuine | **10/10** | 0.831937850–0.898153543 | 33.381 / 30.569 / 40.177 |
| C real impostor | **0/10** | 0–0.501089394 | 23.667 / 25.726 / 35.260 |
| MirrorB | **0/10** | 0.358275980–0.631022513 | 34.307 / 33.824 / 41.434 |
| VFlipB | **0/10** | 0.192238569–0.453682333 | 33.351 / 31.466 / 39.469 |
| Rot180B | **0/10** | 0.230105281–0.377870947 | 33.254 / 31.163 / 37.872 |

- **0/40 combined false accepts**; `min_genuine=0.831937850`,
  `max_impostor=0.631022513`, **gap=0.200915337**. Genuine margin above 0.70:
  0.131937850; negative margin below 0.70: 0.068977487.
- B raw steady selection/extraction + verification mean **35.162 ms** (no acquisition).
  Timings are load-sensitive. B diagnostic neighbor counts sorted:
  `[2,2,3,4,5,5,6,6,7,7]`; they do not authorize anything.
- Fifteen-patch codec fidelity: **132,067 bytes**, construct/encode 33.541 ms,
  decode/precompute 31.303 ms; maximum winning score delta **0.002961665**,
  **50/50 decisions identical**, B 10/10, negatives 0/40.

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

## Enrollment and coverage (`mosaic.rs`)

`ProcessedFrame` aliases the existing `RidgeImage`; `process_record` and
`feed_raw_sequence` share steady-five-frame fusion. Defaults: **target 12**, max 20,
contact **>=1800** AND fraction **>=0.23**, coherence **>=0.50**, contrast **>=80**.
Configuration validation uses those exact lower floors. Rust target/max remain
configurable through 32; C target remains 1..20 with unchanged signatures.

The first quality-passing press anchors at `(0,0,0)`. Subsequent clean presses
always compare against the gallery, but **do not require overlap**:

- **Score >0.70**: compose the true matcher pose relative to the winning parent.
  Reject only when **all** hold: at least two patches already exist, score **>0.86**,
  projected novelty **<0.04**, minimum angle difference **<8°**, and minimum center
  distance **<8 px**. The second press may reinforce even the identical anchor.
- **Score <=0.70**: accept immediately, stamp the mask at the current guidance
  zone's nominal canvas pose, and retain that patch in the gallery. Future presses
  overlapping it compose against that stored parent. Nominal `(x,y,0)` offsets:
  Center `(0,0)`, Up `(0,-42)`, UpRight `(55,-34)`, Right `(75,0)`,
  DownRight `(55,34)`, Down `(0,42)`, DownLeft `(-55,34)`, Left `(-75,0)`,
  UpLeft `(-55,-34)`. These are **visual placement hints, not measured alignment**.

`connect_score_min`, `min_novel_ratio` and `reinforcement_patches` remain accepted
Rust configuration fields for source compatibility, but do not restore the old
blocking gates; stitching and duplicate detection use the rules above. C ABI v2
and `RetryNeedOverlap` stay unchanged; guided enrollment no longer emits it.

Masks project into an 80×48 grid, 4 px/cell, x in [-160,160), y in [-96,96).
Novelty is newly covered cells divided by the press's in-canvas cells. Retries
never stamp masks or enter the gallery, and reports retain the last accepted pose
(zero before anchor). Completion requires accepted count >= target; further feeds
are immutable. Partial export remains diagnostic; drivers persist only Completed.

**Enrollment trusts quality, not finger identity.** A clean different finger can
also enroll; the caller/user must present the same finger throughout a trusted
enrollment. The old C28 injection/rejection expectation is intentionally removed
from the sequential A benchmark, not silently included in its genuine gallery.
Verification still rejects impostors against a genuinely enrolled gallery.

Coordinates are centered pixel units, x right, y down; positive angles clockwise.
Matcher relative pose maps probe into reference. Composition is
`canvas_translation = parent_translation + R(parent_angle)*relative_translation`,
`canvas_angle = parent_angle + relative_angle` (wrapped to [-180,180)). These are
estimated rigid poses, not calibrated physical finger dimensions or drift-free
bundle adjustment.

Cells contain saturating u8 patch counts. Sector order is Center,N,NE,E,SE,S,SW,W,NW;
center is |x|<40, |y|<20, outer cells use eight angular sectors. Fill ratios use the
cells inside a realistic centered ellipse (radii 120×72 px), not empty far-away
corners. `progress` still counts the full grid; stage progress is accepted/target.
Guidance is Center while accepted <3, then the **least-filled outer zone**
(`sector_fill[1..9]`, deterministic zone-order ties), without adjacency restrictions
or tip/pad penalties. At target, guidance is Complete. Quality retries suggest
Center; duplicate retries retain the outward target. Stage count and coverage are
separate: guided coverage is illustrative when patches are disconnected, not a
physical reconstruction. No physical slide arrows are implied.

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

**58 tests passed**: 36 core, 20 capture unit, one capture offline CLI, one bench,
plus doc tests. CRC vectors, truncations, correctly CRC-sealed semantic corruption,
bounded hostile bytes, roundtrip/idempotence, canonical geometry fidelity, pose
sign/composition, cell translation/guidance, three-scan reinforcement, exact duplicates, disconnected placement and subsequent
stitching, exact quality floors, retry pose retention, immutable completion and
contradictory-pose consistency are covered. Clippy/fmt/header comparison and both
C profiles pass. Additional C ASan/UBSan run with leak detection passed
(`private/m3-sanitizers.txt`); Rust code was not sanitizer-instrumented, so this
is not a formal proof of arbitrary-caller memory safety. Current logs: `private/hello-{rust-tests,core-checks,driver-build,gui-build}.txt`
(0600). No images or template blobs were written.
