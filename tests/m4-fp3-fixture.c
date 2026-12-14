/* SPDX-License-Identifier: LGPL-2.1-or-later
 * Synthetic FP3 dictionary generator. No FpContext, GTK, devices or real data.
 */
#include "storage_helper.h"
#include "fp-print-private.h"
#include <sys/stat.h>

int
main (int argc, char **argv)
{
  if (argc != 2)
    return 2;
  umask (0077);
  g_autoptr(GError) error = NULL;
  for (FpFinger finger = FP_FINGER_RIGHT_MIDDLE; finger <= FP_FINGER_RIGHT_LITTLE; finger += 2) {
    guint8 synthetic[128] = {1, 2, 3};
    g_autoptr(FpPrint) print = g_object_ref_sink (g_object_new (FP_TYPE_PRINT,
        "driver", "elanpress", "device-id", "0", "fpi-type", FPI_PRINT_RAW,
        "fpi-data", g_variant_new_fixed_array (G_VARIANT_TYPE_BYTE, synthetic, sizeof synthetic, 1), NULL));
    fp_print_set_finger (print, finger);
    fp_print_set_username (print, "synthetic");
    if (!gui_storage_save (argv[1], print, finger, &error)) {
      g_printerr ("Fixture: %s\n", error->message);
      return 1;
    }
  }
  return 0;
}
