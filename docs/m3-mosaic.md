# M3-1: offline mosaic engine and C integration boundary

## Result

Implemented in pure Rust `std`, with **zero crates.io dependencies**. This is an
**offline core/ABI milestone**, not permission to deploy authentication or claim
population FAR. Enrollment ergonomics are shared with the isolated driver/GUI;
this revision accessed no physical USB or system authentication.

Latest numerical run (`private/m3-mosaic-eval.txt`, mode 0600):

- Fifteen-patch codec: **132,067 bytes**, decode + all gallery precomputation
  **33.466 ms** (2.231 ms/patch); construction + encoding 33.359 ms.
- Maximum absolute **winning gallery score** difference, original f32 evidence
  versus decoded gallery: **0.002961665**, below 0.005. All **50/50 decisions
  identical**: B genuine 10/10; real C 0/10; mirror/vertical/180° negatives 0/30.
- Sequential A enrollment: **9 accepted from 15 presses**, target **12** (previously
  8 accepted, target 15). **3 duplicate + 3 connectivity retries, 0 quality retries**.
  The gain is only one scan, not a demonstrated large improvement; **9/12 is not
  completed**. Coverage **1267/3840 cells (32.995%)**. Injected quality-passing C28
  is rejected
  by connectivity at **0.324548423**, without changing coverage or accepted count.
- Serialized connected nine-patch `EPTPL001` template: **79,249 bytes**; construction +
  serialization **21.703 ms**, deserialize + precompute **20.733 ms**.
- Connected-template B TAR **9/10** (B22 rejects); real C FAR **0/10**; each of
  mirrored B, vertically flipped B and 180° B **0/10**. These are development
  observations, not independent identities or deployment FAR estimates.
- Four-worker B verification mean **32.052 ms**; raw steady selection + extraction
  + verification mean **36.467 ms**, excluding acquisition. Timings are load-sensitive.
- Genuine consistent-neighbor counts, sorted: `[0,2,2,4,5,5,5,6,6,7]`; real C all
  zero. Mirror negatives have eight zeros, one one and one two; other transforms all zero.
  Thus consistency is useful diagnostic evidence, **not an authorization bonus**.

A's existing sequence is not guided center-outward acquisition. Missing connected
coverage still loses one B press. More independent guided data is needed before
hardware integration; the earlier A14/cropped-gallery limitations remain.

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
contact >=2200 **and** fraction >=0.28, coherence >=0.55, contrast >=100,
connectivity **strictly >0.70**, novelty >=**0.06** (config floor 0.05). Quality and
connectivity floors remain strict. The first **three** connected quality-passing
scans reinforce the core; only near-identical repeats are rejected there
(novelty <0.02 AND angle difference <3° AND pose distance <4 px to an existing scan).
Expansion accepts spatial novelty OR minimum angle difference to **all** existing
patches >=10°; neither bypasses connectivity. Rust target/max are configurable
through 32; C target remains 1..20 with unchanged signatures.

The first quality-passing press anchors at zero. Every later accepted patch must
match an existing patch above the connectivity gate. Masks are projected into an
80x48 grid, 4 px/cell, x in [-160,160), y in [-96,96). Novelty is newly covered
cells divided by that press's projected in-canvas cells. Retries never stamp masks
or enter the gallery. Reports, including C `canvas_*`, retain the last **accepted**
pose on every retry (zero before the anchor), never a failed match pose.
Completion requires accepted count >= target; further feeds
do not modify the template. Partial nonempty export supports offline diagnosis;
a driver must require `Completed` before persisting a normal enrollment.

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
Guidance prefers Center until three patches, then the least-filled adjacent
uncovered zone, with a 0.10 N/S fill penalty and deterministic E/W/diagonal ties
to build a wide connected base before extreme N/S.
The step result overrides guidance to Center for quality/overlap retries (press
firmly / return to scanned territory); `snapshot()` gives the long-term outward
coverage plan. **Guidance is the target uncovered area on the finger map, NOT a
physical finger-slide command**; physical motion may be inverted. Render target
zones rather than motion arrows.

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

The C test covers anchor, duplicate/quality/impostor retries, a shifted+rotated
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

**57 tests passed**: 35 core, 20 capture unit, one capture offline CLI, one bench,
plus doc tests. CRC vectors, truncations, correctly CRC-sealed semantic corruption,
bounded hostile bytes, roundtrip/idempotence, canonical geometry fidelity, pose
sign/composition, cell translation/guidance, three-scan reinforcement, angular
expansion, retry pose retention, gates, immutable completion and
contradictory-pose consistency are covered. Clippy/fmt/header comparison and both
C profiles pass. Additional C ASan/UBSan run with leak detection passed
(`private/m3-sanitizers.txt`); Rust code was not sanitizer-instrumented, so this
is not a formal proof of arbitrary-caller memory safety. Full verification log:
`private/m3-verification.txt` (0600). No images or template blobs were written.
