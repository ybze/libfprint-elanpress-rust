/* SPDX-License-Identifier: LGPL-2.1-or-later */
#include "storage_helper.h"
#include <string.h>

/* Read-only companion for root imports: never constructs GTK or FpContext,
 * never opens devices, and never writes data. Argument 2 is a single hex digit.
 */
int
main (int argc, char **argv)
{
  if (argc != 3 || strlen (argv[2]) != 1 || !strchr ("123456789a", argv[2][0])) {
    g_printerr ("Usage: elanpress-fp3-validate FILE FINGER_HEX (1..a)\n");
    return 2;
  }
  FpFinger finger = argv[2][0] == 'a' ? 10 : argv[2][0] - '0';
  g_autoptr(GError) error = NULL;
  if (!gui_fp3_validate_file (argv[1], finger, &error)) {
    g_printerr ("Invalid FP3: %s\n", error->message);
    return 1;
  }
  return 0;
}
