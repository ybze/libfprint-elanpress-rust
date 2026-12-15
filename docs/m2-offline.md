# M2 offline engine: M2-B evaluation

## Result and acceptance status

**Observed periodic-ridge false accepts and the fusion CPU bottleneck are fixed;
M2 is not fully accepted and M3 remains paused.** At the unchanged `score > 0.70`,
both frame ablations have zero accepts among real C impostors in either gallery,
cropped-gallery C, horizontally mirrored B, vertically flipped B and 180-degree
rotated B. However, A LOO is 14/15, swapped-gallery A is 14/15 and cropped-gallery
B is 9/10. Full-gallery B remains 10/10. These genuine rejects are not hidden by
lowering the threshold or excluding presses.

Historical M2-B baseline: fusion preprocessing is **3.119 ms/press**, or **3.307 including gallery FFT**,
versus M2-A's 83.091 including FFT. Sequential matching is 105.380 ms/probe and
four-worker matching 40.076, versus 117.152 and 46.425. Timing depends on load.

Numerical-only reports, mode 0600: `private/m2-diagnose.txt`, `private/m2-eval.txt`,
`private/m2-verification.txt`. The evaluation includes every per-probe winner,
pose, overlap, coarse and aligned phase evidence, fine-detail/tangent correlation,
local inflation and component ablations. M2-A reports are retained locally as
`private/m2-a-{eval,diagnose}.txt`. No biometric images/templates are exported.
No USB, `work/`, system authentication, C ABI or checked-in header changes; no
commit. Existing unrelated working-tree changes are preserved.


## Current ±56° rotation regression

The current matcher expands only the coarse rotation sweep to **−56..56° by8°
(15 angles)**, with adjacent±4° samples around the top coarse angles and unchanged
0.5° hierarchical refinement. No weights, contact/overlap/detail/uniqueness or
anti-impostor checks change; authorization remains **strict score >0.70**.
Synthetic **+50° and−50°** fingerprints match above0.70; mismatched/mirrored
patterns stay below0.55 in the new regression.

The rerun `private/m2-eval.txt` (0600), both nearest200ms and steady5 fusion:

| Capture | B vs A | Real C vs A | Real C vs swapped B | Mirror/VFlip/Rot180 B | A LOO / swapped A | Cropped B |
|---|---|---|---|---|---|---|
| 200ms | 10/10 | 0/10 | 0/10 | 0/30 | 14/15 /14/15 | 9/10 |
| Fusion | 10/10 | 0/10 | 0/10 | 0/30 | 14/15 /14/15 | 9/10 |

Four-worker14/15-patch gallery latency including shared probe rotations:
**41.907ms** mean(200ms), **41.973ms** mean(fusion); sequential102.011/105.232ms.
Preprocessing-only2.777/2.972ms. Fusion B minimum0.832118571, real C maximum
0.501182139 (A-gallery)/0.561402917 (swapped). Synthetic maxima: mirror
0.631410897, VFlip0.452459365, Rot1800.379183620. Nearest200ms mirror maximum
0.666203380 remains below threshold. These are inspected development observations,
not population FAR or independent blind validation.

`mosaic-eval` also passes B10/10 and0/40 negatives. Its **17-patch A-only latency
fixture** (A15+2 repeats, not new coverage) gives four-worker genuine mean/median/max
**61.605/58.744/72.565ms**,149,673 bytes; all-group maximum86.218ms(MirrorB).
Historical A enrollment correctly remains partial at11 accepted/65%; synthetic
public feeds demonstrate17-unit completion and cap24 has a separate regression.
See `m3-mosaic.md`. C ABI remains v2, zero crates.io dependencies. **64 workspace
tests**, clippy/fmt, generated header comparison, strict C debug/release and
isolated driver/GUI normal+ASan/UBSan tests pass. No hardware/system changes.

The sections/tables below retain the historical M2-B ablation baseline; use the
current private report and this section for the widened search's exact metrics.

## Reproduction and protocol

```sh
umask 077
nix develop --offline --command cargo run --release --offline -p elanpress-bench -- diagnose private/raw-dataset > private/m2-diagnose.txt
nix develop --offline --command cargo run --release --offline -p elanpress-bench -- eval private/raw-dataset > private/m2-eval.txt
chmod 600 private/m2-{diagnose,eval}.txt
```

The public benchmark uses anonymized session directory names `A`, `B` and `C`.
The original dataset is private and is not distributed.

- A (reference finger, calibrated): 15 presses / 432 frames; IDs 1..15.
- B (same finger, separate uncalibrated session): 10 presses / 309 frames; IDs 16..25.
- C (different finger): 10 presses / 221 frames; IDs 26..35.
- Empty sessions are ignored. Unexpected session names/counts are rejected,
  not silently relabeled. Files sort by name. No session/press identity enters
  the core algorithm, weights, masks or thresholds.
- Both nearest-200ms (ties earlier) and steady-5 fusion run **all** experiments:
  A LOO, B/C against A, A/C against swapped B, C LOO, central 90x28 A-gallery
  crop (<=2520px), horizontal/vertical reflection and 180-degree rotation of B
  against full A. Doubled orientations transform with each synthetic image.
- Every gallery patch is compared, without early acceptance. Actual query patches
  are excluded in LOO. AA pair summaries use 105 unordered pairs, lower-index
  reference; AB/AC/BC use A/A/B as reference. Matching is asymmetric.
- Quantiles use sorted index `floor((n-1)*p)` (lower median). AUC gives ties half
  credit. EER interpolates the empirical ROC crossing. Zero is rejection/no
  supported positive evidence, not necessarily measured anti-correlation.
- TAR@empirical0FAR accepts strictly above the largest observed negative; it is
  retrospective analysis, **not threshold calibration**. All three sessions
  are development data. The historical `B holdout` report label does not make
  B an untouched statistical holdout after these iterations.

## Fast steady-frame selection (`preprocess.rs`)

The selector no longer calls ridge extraction on every frame. It makes cheap raw
passes: tile-averaged two-pixel second-difference energy estimates activity and
contact, invariant to a constant DC offset and suppressing slow shading. A tile
needs >=4 valid samples and energy >80^2 ADC^2. Samples are every two pixels in
8x8 tiles, excluding clipped centers and the border. Eligibility is 120..600ms,
activity >=80% of the sequence peak and >5% active tiles.

Adjacent raw mean-absolute differences are cached once. Prefix sums give O(1)
change updates per contiguous candidate window; merit divides this change by
activity and raw contrast. K is up to five in the benchmark, with the existing
short-run/single-frame fallback. Exactly the selected raw frames are averaged,
then **one** DoG/local normalization/structure-tensor extraction is run. All 35
recordings select K=5. Overall complexity is O(frames*pixels), not O(1) for the
entire press; the expensive ridge extraction is O(pixels) once, independent of
frame count. Selection+fusion alone costs **0.246 ms/press**.

Ridge extraction remains DoG sigma 0.8/3px, local mean sigma 5px, RMS sigma 3px,
clipping +/-3, energy/contact support and a 3px border exclusion. Only a flat,
nonclipped background (AC standard deviation <300 ADC) contributes its
`background - Gaussian(2)` calibration component. Zero/nonuniform backgrounds
are ignored, not subtracted wholesale. No absolute DC touch threshold is used.

## Two-dimensional verification (`matcher.rs`)

Coarse half-resolution BLPOC remains a **pose proposer**, never identity proof.
Probe rotations are immutable and shared across the gallery. An 8-degree sweep
now spans **−56..56° (15 angles)**, followed by adjacent4° samples around the four strongest coarse angles;
three peaks/angle and four distinct pose basins are retained. Refinement reaches
0.5px/0.5deg, using stride 4 initially and stride 3 finally, resetting the objective
at each resolution. Two best refined candidates undergo verification; exact
repeated poses are not recomputed.

Verification still requires >=1800 overlapping pixels, >=35% of the smaller
contact mask and >=6 supported 16x16 blocks (>=112 pixels/block). Warp and global
NCC/orientation accumulation now share a pass. Local shifts are **+/-1px**, not
+/-2, with the existing squared displacement penalty and adjacent-block coherence.
A single bilinearly interpolated displacement field, chosen by these ridge
blocks, applies to every detail channel. There is no independent frequency/detail
shift search and no discontinuous per-tile image stitching. Both local NCC and
`local-global` inflation remain visible in the report.

### Signals and score

1. **Aligned full-resolution phase correlation:** original 150x52 pixels, tapered
   over common interior support, packed into a **256x64** complex FFT. Two real
   spectra are recovered by Hermitian symmetry. Band 0.08..0.33 cycles/original
   pixel retains wavelengths down to about 3px, unlike the half-resolution coarse
   representation. The phase amplitude is evaluated **at the refined zero-lag
   pose**, not at another potentially periodic maximum. Fourier summation and
   Parseval yield exactly that POC sample and its sidelobe RMS without an inverse
   FFT. Aligned PSR excludes the origin only; coarse PSR excludes a 5x5 region.
   The two PSR definitions/resolutions must not be compared numerically as if
   interchangeable. `aligned_peak` denotes this aligned amplitude, not a search
   over the whole correlation surface. A regression compares the analytical
   value/PSR with an explicit inverse FFT.
2. **Anisotropic uniqueness:** on the rigidly warped overlap, shift along the
   dominant ridge tangent by +/-6/10/14px and across its normal by +/-8/9/10px.
   Each center/offpeak NCC pair uses exactly the same supported subset, sampled
   on a 2px grid. Require >=900px-equivalent support; insufficient support is
   absence of uniqueness evidence, not perfect uniqueness. Take the worst margin
   in each direction. These shifts are spatial and non-circular. They are not
   measured on the elastically corrected image.
3. **Fine 2D detail:** spectral NCC in 0.18..0.33 cycles/pixel (about 3..5.6px),
   combined with correlation of the derivative along the dominant ridge tangent.
   The latter removes ideal parallel stripes even when their spacing and
   high-frequency ridge harmonics agree. Neighboring mask support is mandatory.
   No claim is made that this sensor resolves or explicitly extracts pores or
   minutiae. The signals measure texture distinctiveness, not anatomical labels.
4. **Area confidence:** `A = sqrt(n/(n+512))`. This smooth evidence discount uses
   eight 8x8 ridge-scale neighborhoods as an engineering uncertainty scale. It
   is not a claim that pixels/neighborhoods are statistically independent.

With positive NCCs, tight-local baseline `B` retains the M2-A weighted NCC,
strong-block, orientation and displacement-coherence formula. Define:

```text
P = min(clamp(aligned_amplitude / (0.5*pi*(0.33^2-0.08^2))), clamp(aligned_PSR/8))
U = clamp(min(tangent_margin, period_margin)/0.1)
F = sqrt(positive_high_band_NCC * positive_tangent_derivative_NCC)
R = max(U, F)
score = A * (B * P * R * F)^(1/4)
```

Clamps are to [0,1]. Half the ideal retained-band impulse provides the phase-lock
scale; PSR 8 is a conservative contrast requirement. A 0.1 NCC drop defines the
uniqueness scale. These round constants and the 512px discount are **engineering
heuristics, not fitted identity probabilities**. Strong consistent 2D detail may
disambiguate a secondary ridge-period peak (`R`); pure stripes have neither kind
of evidence. The factors are correlated; the geometric combination is not a
likelihood product or an independence claim.

Background reading: Ito et al., *A Fingerprint Matching Algorithm Using
Phase-Only Correlation*, IEICE E87-A(3), 2004,
[DOI 10.1587/e87-a_3_682](https://doi.org/10.1587/e87-a_3_682).
BLPOC/effective-region alignment motivates the phase component, but the paper
does not validate these particular small-sensor features or operating scales.
Shared masks can still create misleading phase evidence: **full resolution alone
is not sufficient**, as the actual ablations below demonstrate.

### Score-only component ablations

Reports retain separate maxima across verified poses and gallery patches for
`tight`, `+phase`, `+unique`, `+fine`, `+area`, `combined`, and leave-one-out
`no-phase/no-unique/no-fine/no-area`. Additions use geometric baseline/component
means (area multiplies); removal sets a confidence to one without rescaling the
fourth-root exponent. Removing fine also removes its alternative in `R`.
These are score ablations on the same candidate pool, not separately retrained
search pipelines. They run on **both** frame ablations and all stress negatives.

Fusion examples, at >0.70:

| Score variant | Swapped C max / accepts | Mirrored B max / accepts |
|---|---:|---:|
| Tight local only | 0.671462715 / 0 | 0.832487285 / 7 |
| +phase only | 0.763573229 / 1 | 0.912407398 / 5 |
| +unique only | 0.675091803 / 0 | 0.876873016 / 5 |
| +fine only | 0.495858133 / 0 | 0.592799783 / 0 |
| +area only | 0.596577585 / 0 | 0.752983391 / 5 |
| Combined | 0.561505377 / 0 | 0.631326079 / 0 |
| No phase | 0.599183321 / 0 | 0.702069938 / 1 |
| No uniqueness | 0.601584256 / 0 | 0.695252120 / 0 |
| No fine | 0.701460779 / 1 | 0.791739047 / 5 |
| No area | 0.616348267 / 0 | 0.671449482 / 0 |

Thus fine/tangent detail supplies the most important rejection evidence; phase
helps the combination but can make things worse alone. Uniqueness and area
increase caution/margin, without independently eliminating mirrors. None is
presented as a universal discriminator or a free genuine-acceptance improvement.

`compare_at_pose` also audits the **frozen M2-A C31/B17 pose** (-48.5,26.5,-34.5)
without candidate search. Fusion still has overlap=1846, global NCC=0.730907,
local=0.849927, full-res phase amplitude=0.151952 and PSR=35.546, yet scores
**0.538514018**, versus M2-A 0.785934627. The verifier therefore rejects the old
failure even if search proposes it again; this is not merely search avoidance.
The fixed-frame ablation fails support at that frozen fusion-specific pose.

## Exact gallery results and safety limits

Threshold is strictly >0.70. Values below are not rounded before classification.

| Capture / experiment | Genuine accepts | C accepts | min genuine | max C | all-genuine gap |
|---|---:|---:|---:|---:|---:|
| 200ms A LOO | 14/15 | 0/10 | 0.423512340 | 0.553011477 | -0.129499137 |
| 200ms B vs A | 10/10 | 0/10 | 0.846266627 | 0.553011477 | 0.293255150 |
| 200ms A vs swapped B | 14/15 | 0/10 | 0.541313887 | 0.558074832 | -0.016760945 |
| 200ms cropped A / B vs C | 9/10 | 0/10 | 0.580413520 | 0.493978888 | 0.086434633 |
| Fusion A LOO | 14/15 | 0/10 | 0.392297119 | 0.500742674 | -0.108445555 |
| Fusion B vs A | 10/10 | 0/10 | 0.832118809 | 0.500742674 | 0.331376135 |
| Fusion A vs swapped B | 14/15 | 0/10 | 0.497472972 | 0.561505377 | -0.064032406 |
| Fusion cropped A / B vs C | 9/10 | 0/10 | 0.574534655 | 0.437796682 | 0.136737972 |

A14 is rejected in both full-gallery experiments; B24 is rejected against the
cropped gallery. No press is removed from these denominators. For required A
verification, empirical0FAR TAR is now 24/25, not M2-A fusion's 25/25. Pooled
A-gallery AUC/EER are 0.988/0.04 (200ms), 0.980/0.04 (fusion). Swapped AUC/EER
remain 0.993333/0.066667 for both. B-vs-A and cropped B-vs-C AUC=1/EER=0, but that
does **not** imply all genuine pass at the fixed threshold.

Fusion B-vs-C gap widens **0.276851177 -> 0.331376135**. B-vs-mirror gap widens
**0.057927370 -> 0.200792730**. Among accepted A-gallery genuine probes, the
minimum rises **0.701559603 -> 0.756253898**; the largest fusion negative across
all real/synthetic stress sets is 0.631326079, leaving 0.124927819 accepted-score
separation. This is **conditional on acceptance**. The all-genuine A gap becomes
negative: the universal safety-margin objective has **not** been achieved.
This is a security/usability tradeoff, not a claim of complete M2-B success.

### Synthetic negatives against full A

| Capture / transform | min | lower median | max | accepts / 10 | gap below genuine B minimum |
|---|---:|---:|---:|---:|---:|
| 200ms horizontal mirror | 0.418776423 | 0.515334487 | 0.666027009 | 0 | 0.180239618 |
| 200ms vertical flip | 0.213300973 | 0.289270103 | 0.360278755 | 0 | 0.485987872 |
| 200ms rotate 180 | 0.243687257 | 0.319821179 | 0.398145229 | 0 | 0.448121399 |
| Fusion horizontal mirror | 0.357888013 | 0.559477329 | 0.631326079 | 0 | 0.200792730 |
| Fusion vertical flip | 0.204820126 | 0.268640876 | 0.452430576 | 0 | 0.379688233 |
| Fusion rotate 180 | 0.245377541 | 0.323403090 | 0.402116060 | 0 | 0.430002749 |

M2-A fusion mirror max was 0.832487285, with 7/10 accepts; swapped real C max
was 0.785934627, with 1/10 accepts. Their M2-B maxima are 0.631326079 and
0.561505377, both 0/10. Synthetic transformations are not independent fingers
and must never be pooled into an operational population FAR estimate.

C genuine LOO is still poor: 200ms min/median/p90/max =
0 / 0 / 0.342959732 / 0.856261849; fusion =
0 / 0.167396113 / 0.562952340 / 0.873877108. Contact<1800 quality rejects A/B/C
are 0/0/3 (200ms), 0/0/2 (fusion). Additional zero scores can fail pose/block
support or have no positive 2D evidence. C is not merely unusable negative data:
some C pairs match strongly, while low common coverage harms genuine utility.

## Pairwise results (all M2-A experiments retained)

| Capture / pair (count) | min | lower median | p90 | max |
|---|---:|---:|---:|---:|
| 200ms AA (105) | 0 | 0.394869387 | 0.874133945 | 0.916254163 |
| 200ms AB (150) | 0 | 0.452696085 | 0.881799579 | 0.907239258 |
| 200ms AC (150) | 0 | 0.023796206 | 0.328642756 | 0.553011477 |
| 200ms BC (100) | 0 | 0.067023769 | 0.316510439 | 0.558074832 |
| Fusion AA (105) | 0 | 0.392297119 | 0.865319669 | 0.908615410 |
| Fusion AB (150) | 0 | 0.444871694 | 0.870569766 | 0.898314893 |
| Fusion AC (150) | 0 | 0.091533460 | 0.316233307 | 0.500742674 |
| Fusion BC (100) | 0 | 0.097982585 | 0.319361717 | 0.561505377 |

Pooled AA+AB versus AC+BC: 200ms AUC=0.927984, EER=0.149020,
TAR@empirical0FAR=91/255, TAR/FAR@0.70=82/255 and 0/250. Fusion AUC=0.915851,
EER=0.164000, TAR@empirical0FAR=89/255, TAR/FAR@0.70=84/255 and 0/250.
There is still **no pairwise score gap**; many genuine patches lack sufficient
common distinctive contact. Fusion improves some template-level margins but is
not universally better than fixed-time capture or M2-A pair discrimination.
Every original AA-vs-AC, AB-vs-AC, AB-vs-BC and pooled ROC is in the report.

## Raw signal diagnosis

The original diagnosis remains reproducible: B background is genuinely all zero,
not wholesale ridge inversion. C background is strongly nonuniform/clipped;
whole-background subtraction worsens its row-striping proxy 78.937 -> 143.108
ADC. Background std A/B/C = 119.348 / 0 / 1149.927 ADC. Touched zero fractions
are 5.6895% / 5.8193% / 25.8253%, with no 16383 saturation. The cause of the zero
background cannot be identified from these recordings alone.

| Session | temporal pair noise median / p95 ADC | ridge wavelength median / range px | fused mean contact / contrast / coherence |
|---|---|---|---|
| A | 20.640 / 568.346 | 9.143 / 8..9.846 | 0.724385 / 532.803 / 0.882465 |
| B | 56.503 / 201.966 | 8.533 / 8..9.846 | 0.799449 / 971.988 / 0.899713 |
| C | 42.433 / 328.764 | 8.533 / 7.111..11.636 | 0.392385 / 633.259 / 0.829208 |

Selected-window residual medians are 22.869 / 70.030 / 51.045 ADC. Alternating
split ridge-band noise fixed/fused means are 17.825/3.576, 25.345/7.516 and
19.393/7.560 ADC, SNR-proxy gains 13.427 / 9.630 / 8.035 dB. These include time
selection, motion, correlated samples and duplicates, **not true independent
SNR gains**. Identical adjacent frames occur 4/417, 7/299 and 16/211 times.
Wavelength uses masked normalized signal/Hann FFT256x128 radial power, not an
anatomical ground truth. `diagnose` intentionally extracts every frame for signal
statistics; it is not the production fusion preprocessing timing path.

## Latency, determinism and verification

| Capture | M2-A prep incl. FFT | M2-B prep incl. FFT | preprocessing only | sequential ms/probe | four-worker ms/probe |
|---|---:|---:|---:|---:|---:|
| 200ms | 3.195 | 2.998 | 2.822 | 95.947 (was 121.540) | 37.125 (was 47.657) |
| Fusion | 83.091 | 3.307 | 3.119 | 105.380 (was 117.152) | 40.076 (was 46.425) |

Fusion raw selection+averaging is 0.246ms, ridge extraction 2.873ms. Four-worker
A/B/C means are 43.387 / 46.366 / 28.820ms; maximum=59.6832ms, median=41.59108ms.
Sequential A/B genuine means remain 113.707 / 118.410ms: not every genuine probe
meets a 100ms single-thread target. All timings include shared probe-rotation
preparation and all 14/15 A-gallery comparisons; preprocessing is separate.
They exclude additional scientific stress experiments. They are **not** USB-to-
unlock latencies: acquisition of the complete recorded sequence still takes time.

Temporary release timers over 3955 supported pair comparisons measured mean
coarse/refine/verify = 4.682/2.630/4.713ms before hot-loop work and
2.963/2.228/2.493ms afterward (load-sensitive, different scoring iterations).
Timers were removed from the matcher. Optimizations: paired Hermitian inverse
FFTs for two coarse angles, packed real forward FFT for detail, Parseval instead
of detail inverse, reusable coarse FFT column scratch, angle pruning, resolution-
appropriate refinement, one warp/global pass and repeated-pose avoidance. Full
256x128 detail padding was explored before retaining 256x64 for aligned zero-lag
verification; spatial sidelobes do not use circular FFT shifts. No unsafe code,
external Rust dependencies, persistent thread pool or global mutable caches.

Sequential and four-worker scores **and every component ablation are bit-identical**
for every required A-gallery probe in both ablations. Scoped workers preserve
input order; cached frame/probe representations are immutable.

All commands passed inside `nix develop --offline`:

- `cargo test --workspace --offline`: **46 tests** (24 core, 20 capture unit,
  one capture offline CLI, one benchmark), plus doc tests.
- Regressions include existing FFT/pose/FPN/noise/selection/FFI tests, packed
  forward spectra/two inverse surfaces, analytical phase/PSR vs inverse FFT,
  rich shifted 2D patterns vs mirrors, self-correlating pure stripe rejection,
  monotone area confidence, raw selector DC/flat-frame/contiguity/malformed input,
  invalid audit poses, and sequential/parallel component identity.
- `cargo clippy --workspace --all-targets --offline -- -D warnings`.
- `cargo fmt --check`; `cargo build --workspace --release --offline`.
- `cbindgen --config crates/elanpress-core/cbindgen.toml --crate elanpress-core
  --output private/elanpress-core-generated.h`, then byte-identical `cmp` against
  `crates/elanpress-core/include/elanpress_core.h`.
- `cc -std=c11 -Wall -Wextra -Werror -I crates/elanpress-core/include
  tests/test-core-ffi.c target/release/libelanpress_core.a -ldl -lpthread -lm
  -o private/test-core-ffi`, then run the smoke test.
- Required release `diagnose` and `eval`; private directory mode 0700 and both
  numerical reports mode 0600.

## Operating point and remaining acceptance work

Retain the pre-existing **strict >0.70** research operating point; do not lower it
to rescue A14/B24 or choose a threshold from the largest observed impostor. With
the new score, 0.70 requires substantial balanced NCC/phase/detail evidence after
area discount. This explains the design intent, **not statistical calibration**:
there is no honest deployment-threshold derivation from three inspected sessions
and one impostor identity. Even the fixed-frame mirror maximum is only 0.033973
below the threshold, so future adversaries may still exceed it.

The next work is genuine coverage/distortion robustness without weakening
anti-periodic detail checks, then **independent multi-finger, multi-session
validation with frozen algorithm and threshold before any deployment**. Required
A-gallery genuine rejection and cropped-gallery rejection remain unresolved;
all-genuine score separation is not established. Neither 0/10 nor 0/250 correlated
press/pair observations establish population FAR, presentation-attack resistance
or secure enrollment. No M3/system integration is justified yet.
