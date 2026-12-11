/* SPDX-License-Identifier: LGPL-2.1-or-later */
#include "demo.h"
/* Only this fixture knows the pinned libfprint's private image attachment API.
 * Production state/storage/render modules use public libfprint accessors only.
 */
#include "fp-print-private.h"
#include <math.h>

FpPrint *
gui_demo_progress (guint stage)
{
  static const double poses[12][3] = {
    {0, 0, 0}, {-4, -2, -4}, {3, 2, 6}, {8, -30, 7}, {30, -22, 11},
    {45, 4, 8}, {22, 22, 4}, {-12, 31, -12}, {-40, 35, -7}, {-60, 5, 3},
    {-55, -42, -5}, {55, -38, 9}
  };
  guint covered[9] = {0}, total[9] = {0};
  double fill[9];
  stage = CLAMP (stage, 1, 12);
  FpImage *image = fp_image_new (80, 48);
  for (guint y = 0; y < 48; y++)
    for (guint x = 0; x < 80; x++) {
      double px = (x + .5) * 4 - 160, py = (y + .5) * 4 - 96;
      guint count = 0;
      for (guint k = 0; k < stage; k++) {
        double a = poses[k][2] * G_PI / 180, dx = px - poses[k][0], dy = py - poses[k][1];
        double u = cos (a) * dx + sin (a) * dy, v = -sin (a) * dx + cos (a) * dy;
        if (u * u / (45 * 45) + v * v / (18 * 18) < 1)
          count++;
      }
      guint zone = fabs (px) < 40 && fabs (py) < 20 ? 0 :
                   1 + ((guint) floor ((atan2 (px, -py) + 2 * G_PI + G_PI / 8) / (G_PI / 4)) % 8);
      if (px * px / (120 * 120) + py * py / (72 * 72) <= 1) {
        total[zone]++;
        covered[zone] += count > 0;
      }
      image->data[y * 80 + x] = count ? MIN (255, 64 + 48 * count) : 0;
    }
  for (guint i = 0; i < 9; i++)
    fill[i] = (double) covered[i] / MAX (1, total[i]);
  guint guidance = GUI_GUIDANCE_UP;
  for (guint i = 2; i < 9; i++)
    if (fill[i] < fill[guidance])
      guidance = i;
  const double *last = poses[stage - 1];
  GVariant *telemetry = g_variant_new ("(uuuyddd(ddddddddd))", stage == 12 ? 1u : 0u, stage, 12u,
                                      (guchar) (stage == 12 ? GUI_GUIDANCE_COMPLETE :
                                                stage < 3 ? GUI_GUIDANCE_CENTER : guidance),
                                      last[0], last[1], last[2], fill[0], fill[1], fill[2], fill[3],
                                      fill[4], fill[5], fill[6], fill[7], fill[8]);
  FpPrint *print = g_object_ref_sink (g_object_new (FP_TYPE_PRINT, "driver", "elanpress",
                                                "device-id", "synthetic-no-usb", "fpi-type", FPI_PRINT_RAW,
                                                "fpi-data", telemetry, NULL));
  print->image = image; /* Transfer constructor reference to print. */
  return print;
}

void
gui_demo_state (GuiState *s, const char *finger_name, guint stage)
{
  g_autoptr(FpPrint) print = gui_demo_progress (stage);
  gui_state_init (s, finger_name, 12);
  gui_state_apply_progress_print (s, stage, print);
  if (stage >= 12) {
    s->phase = GUI_PHASE_ENROLL_COMPLETE;
    s->finger_prompt = GUI_FINGER_NONE;
    g_strlcpy (s->headline, "All set! Fingerprint enrolled", sizeof s->headline);
    g_strlcpy (s->detail, "Click Test Verify below to try unlocking", sizeof s->detail);
  }
}
