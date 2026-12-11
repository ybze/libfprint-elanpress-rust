/* SPDX-License-Identifier: LGPL-2.1-or-later */
#pragma once
#include "fprint.h"

/* Run from repository root. Absolute paths must be beneath $PWD/private/ too.
 * No root override. All operations repeat descriptor-relative validation.
 */
gboolean gui_storage_validate (const char *path, GError **error);
gboolean gui_storage_save (const char *path, FpPrint *print, FpFinger finger, GError **error);
FpPrint *gui_storage_load (const char *path, const char *driver, const char *device_id,
                           FpFinger finger, GError **error);
