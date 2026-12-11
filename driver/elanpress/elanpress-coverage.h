/* SPDX-License-Identifier: LGPL-2.1-or-later
 * Pure coverage math shared by adapter, GUI and offline tests. No device API.
 * Thresholds/min/max come from Rust's generated ABI header; double promotion
 * of float thresholds matches sector_fill's f32 -> GVariant double transport.
 */
#pragma once
#include "elanpress_core.h"
#include <math.h>

static inline int
elanpress_zone_lit (unsigned zone, double fill, unsigned accepted)
{
  return isfinite (fill) && (zone != 0 || accepted >= 2) &&
         fill >= (double) (float) (zone == 0 ? CENTER_LIT_FILL : OUTER_LIT_FILL);
}

static inline unsigned
elanpress_lit_zones (const double fill[9], unsigned accepted)
{
  unsigned lit = 0;
  for (unsigned i = 0; i < 9; i++)
    lit += elanpress_zone_lit (i, fill[i], accepted);
  return lit;
}

static inline unsigned
elanpress_coverage_percent_values (const double fill[9], unsigned accepted, int completed)
{
  if (completed)
    return 100;
  double sum = 0;
  for (unsigned i = 0; i < 9; i++) {
    double threshold = (double) (float) (i == 0 ? CENTER_LIT_FILL : OUTER_LIT_FILL);
    sum += isfinite (fill[i]) ? fmin (1., fmax (0., fill[i] / threshold)) : 0.;
  }
  double pct = floor (85. * sum / 9. + 15. * fmin (1., (double) accepted / COVERAGE_MIN_PATCHES));
  return (unsigned) fmin (99., fmax (0., pct));
}

static inline unsigned
elanpress_coverage_percent (const ElanpressEnrollReport *r)
{
  double fill[9];
  for (unsigned i = 0; i < 9; i++)
    fill[i] = r->sector_fill[i];
  return elanpress_coverage_percent_values (fill, r->accepted_patches,
                                           r->outcome == ELANPRESS_ENROLL_OUTCOME_COMPLETED);
}
