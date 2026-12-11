/* SPDX-License-Identifier: LGPL-2.1-or-later */
#include "demo.h"
/* Synthetic contact stamps only; never reads hardware or biometric files. */
#include "fp-print-private.h"
#include <math.h>

FpPrint *
gui_demo_progress (guint stage)
{
  static const double poses[10][3] = {
    {0, 0, 0}, {3, 2, 6}, {75, 0, 0}, {-75, 0, 0}, {55, -34, 0},
    {-55, -34, 0}, {55, 34, 0}, {-55, 34, 0}, {0, -42, 0}, {0, 42, 0}
  };
  guint covered[9] = {0}, total[9] = {0};
  double fill[9];
  stage = CLAMP (stage, 1, 10);
  FpImage *image = fp_image_new (80, 48);
  for (guint y = 0; y < 48; y++)
    for (guint x = 0; x < 80; x++) {
      double px = (x + .5) * 4 - 160, py = (y + .5) * 4 - 96;
      guint count = 0;
      for (guint k = 0; k < stage; k++) {
        double a = poses[k][2] * G_PI / 180, dx = px - poses[k][0], dy = py - poses[k][1];
        double u = cos (a) * dx + sin (a) * dy, v = -sin (a) * dx + cos (a) * dy;
        if (u * u / (45 * 45) + v * v / (22 * 22) < 1)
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
  static const guint order[] = {3, 7, 2, 8, 4, 6, 1, 5};
  guint guidance = GUI_GUIDANCE_COMPLETE;
  if (!elanpress_zone_lit (0, fill[0], stage))
    guidance = GUI_GUIDANCE_CENTER;
  else if (stage < 10 || elanpress_lit_zones (fill, stage) < 9) {
    double least = 2.;
    gboolean unlit = elanpress_lit_zones (fill, stage) < 9;
    for (guint j = 0; j < G_N_ELEMENTS (order); j++) {
      guint i = order[j];
      if ((!unlit || !elanpress_zone_lit (i, fill[i], stage)) && fill[i] < least) {
        least = fill[i];
        guidance = i;
      }
    }
  }
  gboolean complete = guidance == GUI_GUIDANCE_COMPLETE;
  const double *last = poses[stage - 1];
  GVariant *telemetry = g_variant_new ("(uuuyddd(ddddddddd))", complete ? 1u : 0u, stage, 0u,
                                      (guchar) guidance, last[0], last[1], last[2],
                                      fill[0], fill[1], fill[2], fill[3], fill[4],
                                      fill[5], fill[6], fill[7], fill[8]);
  FpPrint *print = g_object_ref_sink (g_object_new (FP_TYPE_PRINT, "driver", "elanpress",
                                                "device-id", "synthetic-no-usb", "fpi-type", FPI_PRINT_RAW,
                                                "fpi-data", telemetry, NULL));
  print->image = image;
  return print;
}

void
gui_demo_state (GuiState *s, const char *finger_name, guint stage)
{
  g_autoptr(FpPrint) print = gui_demo_progress (stage);
  gui_state_init (s, finger_name, 0);
  gui_state_apply_progress_print (s, 0, print);
  if (s->next_guidance == GUI_GUIDANCE_COMPLETE)
    gui_state_enroll_complete (s);
}
