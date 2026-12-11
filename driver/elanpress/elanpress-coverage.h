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
  (void) accepted;
  return isfinite (fill) &&
         fill >= (double) (float) (zone == 0 ? CENTER_LIT_FILL : OUTER_LIT_FILL);
}

static inline unsigned
elanpress_lit_zones (const double fill[9], unsigned accepted)
{
  unsigned lit = 0;
  for (unsigned i = 0; i < 9; i += i == 0 ? 1 : 2)
    lit += elanpress_zone_lit (i, fill[i], accepted);
  return lit;
}

static inline unsigned
elanpress_coverage_percent_values (const double fill[9], unsigned accepted, int completed)
{
  if (completed)
    return 100;
  (void) accepted;
  double units = 0;
  for (unsigned i = 0; i < 9; i += i == 0 ? 1 : 2)
    units += (isfinite (fill[i]) ? fmin (1., fmax (0., fill[i])) : 0.) * (i == 0 ? 4 : 2);
  double pct = round (100. * units / 12.);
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
