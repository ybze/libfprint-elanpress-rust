/* SPDX-License-Identifier: LGPL-2.1-or-later
 * Strict hardware-free ABI/storage/helper test. Never enumerate or open devices.
 * The build script checks nm -D too; Rust is statically linked here solely to
 * generate a genuine synthetic EPTPL001 blob and exercise the shared helpers.
 */
#include <dlfcn.h>
#include <math.h>
#include <string.h>
#include "fprint.h"
#include "elanpress-helpers.h"

static guint16 frames[5 * ELANPRESS_PIXELS];
static const guint32 times[] = {160, 180, 200, 220, 240};

static void
synthetic_frames (void)
{
  for (guint y = 0; y < ELANPRESS_HEIGHT; y++)
    for (guint x = 0; x < ELANPRESS_WIDTH; x++)
      {
        float u = x - 74.5f, v = y - 25.5f;
        float bump = 0.6f * expf (-((u + 27) * (u + 27) + (v - 6) * (v - 6)) / 150)
          - 0.4f * expf (-((u - 38) * (u - 38) + (v + 8) * (v + 8)) / 100);
        float phase = u / 9 + 0.0017f * v * v + 0.0008f * u * v + bump;
        frames[y * ELANPRESS_WIDTH + x] = (guint16) lroundf (6000 + 500 * sinf (6.28318530718f * phase)
          + 110 * sinf (u * 1.4f + v * 0.7f) * cosf (u * 0.04f + v * 0.12f));
      }
  for (guint k = 1; k < 5; k++)
    memcpy (frames + k * ELANPRESS_PIXELS, frames, ELANPRESS_PIXELS * sizeof (guint16));
}

static FpPrint *
synthetic_print (GVariant *data)
{
  return g_object_ref_sink (g_object_new (FP_TYPE_PRINT, "driver", "elanpress",
                                          "device-id", "synthetic-no-usb",
                                          "fpi-type", FPI_PRINT_RAW, "fpi-data", data, NULL));
}

static void
assert_invalid (GVariant *data)
{
  g_autoptr(FpPrint) print = synthetic_print (data);
  g_autoptr(GError) error = NULL;
  g_assert_null (elanpress_load_template (print, &error));
  g_assert_error (error, FP_DEVICE_ERROR, FP_DEVICE_ERROR_DATA_INVALID);
  g_assert_nonnull (error->message);
}

static void
check_guidance (void)
{
  const gchar *tokens[] = {"center", "up", "up-right", "right", "down-right",
                           "down", "down-left", "left", "up-left"};
  for (guint i = 0; i < G_N_ELEMENTS (tokens); i++)
    {
      ElanpressEnrollReport report = { .outcome = ELANPRESS_ENROLL_OUTCOME_RETRY_MOVE_FINGER,
                                      .next_guidance = i };
      g_autofree gchar *message = elanpress_retry_message (&report);
      g_autofree gchar *tag = g_strdup_printf ("[guidance=%s reason=duplicate]", tokens[i]);
      g_assert_cmpstr (elanpress_guidance_token (i), ==, tokens[i]);
      g_assert_true (g_str_has_suffix (message, tag));
      g_assert_true (g_str_has_prefix (message, "Already scanned — shift further or tilt finger toward the highlighted area"));
    }
  g_assert_cmpstr (elanpress_guidance_token (ELANPRESS_GUIDANCE_COMPLETE), ==, "center");
  g_assert_cmpstr (elanpress_guidance_token ((ElanpressGuidance) -1), ==, "center");
  ElanpressEnrollReport report = { .outcome = ELANPRESS_ENROLL_OUTCOME_RETRY_QUALITY,
                                  .next_guidance = ELANPRESS_GUIDANCE_UP, .contact_fraction = 0.22f };
  g_autofree gchar *quality = elanpress_retry_message (&report);
  g_assert_cmpstr (quality, ==, "Press a bit firmer on the sensor [guidance=center reason=low-contact]");
  report.contact_fraction = 0.23f;
  g_autofree gchar *blurry = elanpress_retry_message (&report);
  g_assert_cmpstr (blurry, ==, "Hold finger still for a moment [guidance=center reason=blurry]");
  report.outcome = ELANPRESS_ENROLL_OUTCOME_RETRY_NEED_OVERLAP;
  g_autofree gchar *overlap = elanpress_retry_message (&report);
  g_assert_cmpstr (overlap, ==, "Too far from scanned area — press closer to the glowing zone [guidance=center reason=no-overlap]");
  g_assert_cmpuint (elanpress_grid_gray (0), ==, 0);
  g_assert_cmpuint (elanpress_grid_gray (1), ==, 112);
  g_assert_cmpuint (elanpress_grid_gray (3), ==, 208);
  g_assert_cmpuint (elanpress_grid_gray (4), ==, 255);
  g_assert_cmpuint (elanpress_grid_gray (255), ==, 255);
}

/* Distinct synthetic ridge fields exercise disconnected edge placements; this
 * is a geometry/ABI fixture, never a security or enrollment-identity test. */
static void
coverage_frames (guint press)
{
  double a = press * 1.13, sn = sin (a), cs = cos (a);
  for (guint y = 0; y < 52; y++)
    for (guint x = 0; x < 150; x++) {
      double xx = x - 74.5, yy = y - 25.5;
      double u = cs * xx + sn * yy, v = -sn * xx + cs * yy;
      double phase = u / (6. + .17 * press) + .0017 * v * v + .0008 * u * v;
      frames[y * 150 + x] = (guint16) lround (6000 + 500 * sin (2 * G_PI * phase)
        + 110 * sin (u * 1.4 + v * .7) * cos (u * .04 + v * .12));
    }
  for (guint k = 1; k < 5; k++)
    memcpy (frames + k * ELANPRESS_PIXELS, frames, ELANPRESS_PIXELS * sizeof (guint16));
}

static void
check_coverage_enrollment (guint target)
{
  ElanpressEnrollSession *session = elanpress_enroll_new (150, 52, target);
  ElanpressEnrollReport r = {0};
  guint pct = 0, accepted = 0;
  g_assert_nonnull (session);
  for (guint press = 0; press < 80; press++) {
    coverage_frames (press);
    g_assert_cmpint (elanpress_enroll_feed_frames (session, frames, times, 5, NULL,
                     &r, NULL, 0), ==, ELANPRESS_STATUS_OK);
    guint next = elanpress_coverage_percent (&r);
    g_assert_cmpuint (next, >=, pct);
    if (target == 0 && r.accepted_patches > accepted)
      g_assert_cmpuint (next, >, pct);
    accepted = r.accepted_patches;
    pct = next;
    g_assert_cmpuint (r.target_patches, ==, target);
    g_assert_cmpuint (r.accepted_patches, <=, 28);
    if (r.outcome == ELANPRESS_ENROLL_OUTCOME_COMPLETED)
      break;
    g_assert_cmpuint (pct, <=, 99);
  }
  g_assert_cmpint (r.outcome, ==, ELANPRESS_ENROLL_OUTCOME_COMPLETED);
  g_assert_cmpuint (pct, ==, 100);
  g_assert_cmpuint (r.accepted_patches, >=, 12);
  if (target == 0) {
    double fill[9];
    for (guint i = 0; i < 9; i++) fill[i] = r.sector_fill[i];
    g_assert_cmpuint (r.accepted_patches, ==, 17);
    g_assert_cmpuint (elanpress_lit_zones (fill, r.accepted_patches), ==, 5);
  } else
    g_assert_cmpuint (r.accepted_patches, ==, target);
  guint8 *blob = NULL;
  uintptr_t len = 0;
  g_assert_cmpint (elanpress_enroll_export_template (session, &blob, &len), ==, ELANPRESS_STATUS_OK);
  g_assert_cmpuint (len, ==, 22 + 8803 * r.accepted_patches);
  ElanpressTemplate *tpl = NULL;
  g_assert_cmpint (elanpress_template_from_bytes (blob, len, &tpl), ==, ELANPRESS_STATUS_OK);
  g_assert_cmpuint (elanpress_template_patch_count (tpl), ==, r.accepted_patches);
  g_print ("PASS: target=%u patches=%u bytes=%zu coverage=%u%%\n", target, r.accepted_patches, (size_t) len, pct);
  elanpress_template_free (tpl);
  elanpress_buffer_free (blob, len);
  elanpress_enroll_free (session);
}


static void
check_template_roundtrip (void)
{
  guint16 background[ELANPRESS_PIXELS] = {0};
  guint8 grid[ELANPRESS_GRID_SIZE];
  TouchStats touch = {0};
  ElanpressEnrollReport report = {0};
  ElanpressEnrollSession *session = elanpress_enroll_new (150, 52, 1);
  guint8 *blob = NULL;
  uintptr_t len = 0;
  synthetic_frames ();
  g_assert_nonnull (session);
  /* M1 zero background: ~6000 ADC finger still exceeds the 1200 delta. */
  g_assert_cmpint (elanpress_core_measure_touch (frames, background, ELANPRESS_PIXELS,
                                                DEFAULT_TOUCH_PIXEL_DELTA, DEFAULT_TOUCH_MIN_COVERAGE,
                                                &touch), ==, ELANPRESS_STATUS_OK);
  g_assert_true (touch.has_touch);
  g_assert_cmpfloat (touch.coverage, ==, 1.0f);
  g_assert_cmpint (elanpress_enroll_feed_frames (session, frames, times, 5, background,
                                                &report, grid, sizeof grid), ==, ELANPRESS_STATUS_OK);
  g_assert_cmpint (report.outcome, ==, ELANPRESS_ENROLL_OUTCOME_COMPLETED);
  g_assert_cmpint (elanpress_enroll_export_template (session, &blob, &len), ==, ELANPRESS_STATUS_OK);
  g_assert_cmpuint (len, >, 8);
  g_assert_cmpmem (blob, 8, "EPTPL001", 8);
  g_autoptr(GVariant) payload = g_variant_ref_sink (elanpress_pack_template (blob, len));
  elanpress_buffer_free (blob, len);
  elanpress_enroll_free (session);
  g_autoptr(FpPrint) print = synthetic_print (payload);
  g_autoptr(GError) error = NULL;
  ElanpressTemplate *tpl = elanpress_load_template (print, &error);
  g_assert_no_error (error);
  g_assert_nonnull (tpl);
  ElanpressVerifyReport verify = {0};
  g_assert_cmpint (elanpress_template_verify_frames (tpl, frames, times, 5, background, 4, &verify), ==, ELANPRESS_STATUS_OK);
  g_assert_true (verify.matched);
  g_assert_true (verify.quality_ok);
  g_assert_cmpfloat (verify.score, >, 0.70f);
  elanpress_template_free (tpl);

  g_autofree guint8 *serialized = NULL;
  gsize serialized_len = 0;
  g_assert_true (fp_print_serialize (print, &serialized, &serialized_len, &error));
  g_assert_no_error (error);
  g_assert_cmpuint (serialized_len, >, 3);
  g_assert_cmpmem (serialized, 3, "FP3", 3);
  g_autoptr(FpPrint) restored = fp_print_deserialize (serialized, serialized_len, &error);
  g_assert_no_error (error);
  g_assert_nonnull (restored);
  g_assert_cmpstr (fp_print_get_driver (restored), ==, "elanpress");
  g_autoptr(GVariant) restored_data = NULL;
  g_object_get (restored, "fpi-data", &restored_data, NULL);
  g_assert_true (g_variant_equal (payload, restored_data));
  tpl = elanpress_load_template (restored, &error);
  g_assert_no_error (error);
  g_assert_cmpuint (elanpress_template_patch_count (tpl), ==, 1);
  elanpress_template_free (tpl);

  g_autoptr(GVariant) telemetry = g_variant_ref_sink (elanpress_progress_data (&report));
  g_assert_true (g_variant_is_of_type (telemetry, G_VARIANT_TYPE ("(uuuyddd(ddddddddd))")));
  guint outcome, accepted, target;
  guchar guidance;
  double px, py, angle;
  g_autoptr(GVariant) sectors = NULL;
  g_variant_get (telemetry, "(uuuyddd@(ddddddddd))", &outcome, &accepted, &target,
                 &guidance, &px, &py, &angle, &sectors);
  g_assert_cmpuint (outcome, ==, report.outcome);
  g_assert_cmpuint (accepted, ==, 1);
  g_assert_cmpuint (target, ==, 1);
  g_assert_cmpuint (guidance, ==, ELANPRESS_GUIDANCE_COMPLETE);
  g_assert_cmpfloat (px, ==, report.canvas_x);
  g_assert_cmpfloat (py, ==, report.canvas_y);
  g_assert_cmpfloat (angle, ==, report.canvas_angle_deg);
  for (guint i = 0; i < 9; i++)
    {
      double fill;
      g_variant_get_child (sectors, i, "d", &fill);
      g_assert_cmpfloat (fill, ==, report.sector_fill[i]);
    }

  assert_invalid (NULL);
  assert_invalid (g_variant_new_string ("wrong type"));
  assert_invalid (g_variant_new ("(qqqaay)", 1, 150, 52, NULL));
  g_autoptr(GVariant) bytes = g_variant_get_child_value (payload, 3);
  /* @ sinks floating variants, but refs an already-owned child itself. */
  assert_invalid (g_variant_new ("(qqq@ay)", 1, 150, 52, bytes));
  assert_invalid (g_variant_new ("(qqq@ay)", 2, 52, 150, bytes));
  assert_invalid (g_variant_new ("(qqq@ay)", 2, 150, 51, bytes));
  gsize blob_len;
  const guint8 *original = g_variant_get_fixed_array (bytes, &blob_len, 1);
  g_autofree guint8 *corrupt = g_memdup2 (original, blob_len);
  corrupt[blob_len / 2] ^= 1;
  assert_invalid (elanpress_pack_template (corrupt, blob_len));
  assert_invalid (elanpress_pack_template (original, blob_len - 1));
  assert_invalid (elanpress_pack_template (NULL, 0));
}

int
main (int argc, char **argv)
{
  g_assert_cmpint (argc, ==, 2);
  g_assert_cmpstr (g_getenv ("FP_DRIVERS_ALLOWLIST"), ==, "elanpress");
  void *handle = dlopen (argv[1], RTLD_NOW | RTLD_LOCAL);
  g_assert_nonnull (handle);
  g_assert_nonnull (dlsym (handle, "fp_context_new"));
  g_assert_null (dlsym (handle, "elanpress_core_api_version"));
  g_assert_null (dlsym (handle, "elanpress_enroll_new"));
  g_assert_null (dlsym (handle, "elanpress_template_from_bytes"));
  g_assert_null (dlsym (handle, "elanpress_buffer_free"));
  /* Construct only: no enumerate/get_devices, USB device open, or event loop. */
  g_autoptr(FpContext) context = fp_context_new ();
  g_assert_nonnull (context);
  g_assert_cmpuint (elanpress_core_api_version (), >=, 2);
  check_guidance ();
  check_template_roundtrip ();
  check_coverage_enrollment (0);
  check_coverage_enrollment (24);
  check_coverage_enrollment (28);
  g_assert_cmpint (dlclose (handle), ==, 0);
  g_print ("PASS: isolated load/context, zero-background touch, EPTPL001/FP3 v2 roundtrip, guidance/telemetry, v1/corrupt rejection\n");
  return 0;
}
