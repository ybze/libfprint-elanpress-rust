/* SPDX-License-Identifier: LGPL-2.1-or-later */
#pragma once
#include "fprint.h"

/* Repository builds remain private/-only. Installed builds additionally allow
 * absolute paths beneath the XDG application data directory outside the repo.
 * All operations repeat descriptor-relative validation; no root override.
 */
gboolean gui_storage_validate (const char *path, GError **error);
gboolean gui_storage_save (const char *path, FpPrint *print, FpFinger finger, GError **error);
FpPrint *gui_storage_load (const char *path, const char *driver, const char *device_id,
                           FpFinger finger, GError **error);
char *gui_storage_default_path (void);
FpPrint *gui_fp3_validate (const guint8 *data, gsize size, FpFinger finger, GError **error);
gboolean gui_fp3_validate_file (const char *path, FpFinger finger, GError **error);
gboolean gui_storage_export_fp3 (const char *path, FpFinger finger, const char *output,
                                 gsize *bytes_written, char **username, GError **error);
