/* SPDX-License-Identifier: LGPL-2.1-or-later
 * Shared with the strict, hardware-free C integration test. No USB calls.
 */
#pragma once
#include "elanpress.h"
#include "fpi-print.h"
#include "elanpress-coverage.h"

static inline const gchar *
elanpress_guidance_token (ElanpressGuidance guidance)
{
  static const gchar * const tokens[] = {
    "center", "up", "up-right", "right", "down-right", "down",
    "down-left", "left", "up-left"
  };
  return (guint) guidance < G_N_ELEMENTS (tokens) ? tokens[guidance] : "center";
}

static inline gchar *
elanpress_retry_message (const ElanpressEnrollReport *report)
{
  if (report->outcome == ELANPRESS_ENROLL_OUTCOME_RETRY_QUALITY)
    return g_strdup (report->contact_fraction < 0.23f ?
                     "Press a bit firmer on the sensor [guidance=center reason=low-contact]" :
                     "Hold finger still for a moment [guidance=center reason=blurry]");
  if (report->outcome == ELANPRESS_ENROLL_OUTCOME_RETRY_NEED_OVERLAP)
    return g_strdup ("Too far from scanned area — press closer to the glowing zone [guidance=center reason=no-overlap]");
  return g_strdup_printf ("Already scanned — shift further or tilt finger toward the highlighted area [guidance=%s reason=duplicate]",
                          elanpress_guidance_token (report->next_guidance));
}

/* GVariant copies the Rust bytes; caller still frees them with buffer_free. */
static inline GVariant *
elanpress_pack_template (const guint8 *blob, gsize len)
{
  return g_variant_new ("(qqq@ay)", (guint16) ELANPRESS_PRINT_VERSION,
                        (guint16) ELANPRESS_WIDTH, (guint16) ELANPRESS_HEIGHT,
                        g_variant_new_fixed_array (G_VARIANT_TYPE_BYTE, blob, len, 1));
}

static inline ElanpressTemplate *
elanpress_load_template (FpPrint *print, GError **error)
{
  g_autoptr(GVariant) data = NULL;
  g_autoptr(GVariant) bytes = NULL;
  guint16 version, width, height;
  gsize len;
  const guint8 *blob;
  ElanpressTemplate *tpl = NULL;

  if (print)
    g_object_get (print, "fpi-data", &data, NULL);
  if (!data || !g_variant_is_of_type (data, G_VARIANT_TYPE ("(qqqay)")))
    {
      g_set_error_literal (error, FP_DEVICE_ERROR, FP_DEVICE_ERROR_DATA_INVALID,
                           "Expected an elanpress v2 (qqqay) template; re-enroll old prints");
      return NULL;
    }
  g_variant_get (data, "(qqq@ay)", &version, &width, &height, &bytes);
  if (version != ELANPRESS_PRINT_VERSION || width != ELANPRESS_WIDTH || height != ELANPRESS_HEIGHT)
    {
      g_set_error (error, FP_DEVICE_ERROR, FP_DEVICE_ERROR_DATA_INVALID,
                   "Unsupported elanpress print v%u %ux%u; re-enroll for v2 150x52",
                   version, width, height);
      return NULL;
    }
  blob = g_variant_get_fixed_array (bytes, &len, 1);
  if (elanpress_template_from_bytes (blob, len, &tpl) != ELANPRESS_STATUS_OK)
    g_set_error_literal (error, FP_DEVICE_ERROR, FP_DEVICE_ERROR_DATA_INVALID,
                         "Corrupt elanpress EPTPL001 template (format, size or checksum)");
  return tpl;
}

static inline GVariant *
elanpress_progress_data (const ElanpressEnrollReport *r)
{
  return g_variant_new ("(uuuyddd(ddddddddd))",
                        (guint32) r->outcome, r->accepted_patches, r->target_patches,
                        (guchar) r->next_guidance,
                        (double) r->canvas_x, (double) r->canvas_y, (double) r->canvas_angle_deg,
                        (double) r->sector_fill[0], (double) r->sector_fill[1],
                        (double) r->sector_fill[2], (double) r->sector_fill[3],
                        (double) r->sector_fill[4], (double) r->sector_fill[5],
                        (double) r->sector_fill[6], (double) r->sector_fill[7],
                        (double) r->sector_fill[8]);
}

static inline guint8
elanpress_grid_gray (guint8 count)
{
  return count == 0 ? 0 : MIN (255, 64 + (guint) count * 48);
}
