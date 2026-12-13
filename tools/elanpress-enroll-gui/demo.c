/* SPDX-License-Identifier: LGPL-2.1-or-later */
#include "demo.h"
/* Synthetic telemetry only; never reads hardware or biometric files. */
#include "fp-print-private.h"
#include <math.h>

FpPrint *
gui_demo_progress (guint stage)
{
  static const guint order[] = {3, 7, 1, 5};
  double fill[9] = {0};
  stage = CLAMP (stage, 1, 17);
  fill[0] = MIN (stage, 5u) / 5.;
  for (guint k = 5; k < stage; k++)
    fill[order[(k - 5) % 4]] += 1. / 3.;
  for (guint i = 2; i < 9; i += 2)
    fill[i] = MIN (fill[i - 1], fill[i == 8 ? 1 : i + 1]);
  guint guidance = stage < 5 ? GUI_GUIDANCE_CENTER : stage == 17 ? GUI_GUIDANCE_COMPLETE : order[(stage - 5) % 4];
  FpImage *image = fp_image_new (80, 48);
  for (guint y = 0; y < 48; y++)
    for (guint x = 0; x < 80; x++) {
      double px = (x + .5) * 4 - 160, py = (y + .5) * 4 - 96;
      double radius = hypot (px / 130., py / 80.);
      guint zone = radius < .3 ? 0 :
                   1 + 2 * ((guint) floor ((atan2 (px / 130., -py / 80.) + 2 * G_PI + G_PI / 4) / (G_PI / 2)) % 4);
      image->data[y * 80 + x] = radius <= 1 && fill[zone] >= (radius < .68 ? .49 : .99) ? 160 : 0;
    }
  GVariant *telemetry = g_variant_new ("(uuuyddd(ddddddddd))", stage == 17 ? 1u : 0u, stage, 0u,
                                      (guchar) guidance, 0., 0., 0.,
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
  s->progress_us = 0; /* Static previews show the settled bar. */
  s->retry_us = 0; /* Static previews never capture the retry micro-shake. */
}
