/* Smoke test linking a C consumer directly against libelanpress_core.a. */
#include "elanpress_core.h"

#include <assert.h>
#include <math.h>
#include <stdio.h>

int
main (void)
{
  assert (elanpress_core_api_version () == ELANPRESS_CORE_API_VERSION);

  /* 3x2 column-major little-endian: col0={10,20}, col1={30,40}, col2={50,60} */
  const uint8_t raw[12] = {
    10, 0, 20, 0,
    30, 0, 40, 0,
    50, 0, 60, 0,
  };
  uint16_t out[6] = { 0 };
  assert (elanpress_core_rotate_frame (raw, sizeof (raw), 3, 2, out, 6) == ELANPRESS_STATUS_OK);
  assert (out[0] == 10 && out[1] == 30 && out[2] == 50);
  assert (out[3] == 20 && out[4] == 40 && out[5] == 60);

  /* Invalid arguments must fail cleanly without aborting. */
  assert (elanpress_core_rotate_frame (NULL, sizeof (raw), 3, 2, out, 6) == ELANPRESS_STATUS_INVALID_ARG);
  assert (elanpress_core_rotate_frame (raw, sizeof (raw) - 2, 3, 2, out, 6) == ELANPRESS_STATUS_INVALID_ARG);

  uint16_t bg[4] = { 1000, 1000, 1000, 1000 };
  uint16_t touched[4] = { 4000, 4000, 1000, 1000 };
  TouchStats stats = { 0 };
  assert (elanpress_core_measure_touch (touched, bg, 4, 1200, 0.25f, &stats) == ELANPRESS_STATUS_OK);
  assert (stats.has_touch);
  assert (fabsf (stats.coverage - 0.5f) < 1e-5f);
  assert (fabsf (stats.mean_delta - 1500.0f) < 1e-3f);

  float diff = -1.0f;
  assert (elanpress_core_frame_diff (touched, bg, 4, &diff) == ELANPRESS_STATUS_OK);
  assert (fabsf (diff - 1500.0f) < 1e-3f);

  puts ("PASS: C FFI smoke test linked against libelanpress_core.a");
  return 0;
}
