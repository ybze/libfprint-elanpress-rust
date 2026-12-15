/* SPDX-License-Identifier: LGPL-2.1-or-later
 * Hardware/display-free tests against real FpPrint/FpImage/GVariant objects.
 * Only the test fixture uses private libfprint headers; never constructs devices.
 */
#define _GNU_SOURCE
#include "gui_state.h"
#include "storage_helper.h"
#include "demo.h"
#include "elanpress-helpers.h"
#include "fp-print-private.h"
#include <glib/gstdio.h>
#include <sys/stat.h>
#include <unistd.h>
#include <math.h>
#include <string.h>

static gboolean pretend_root;
uid_t __real_geteuid (void);
uid_t __wrap_geteuid (void);
uid_t
__wrap_geteuid (void)
{
  return pretend_root ? 0 : __real_geteuid ();
}

static void
check_progress (void)
{
  GuiState s;
  gui_state_init (&s, NULL, 0);
  g_assert_cmpuint (s.target_stages, ==, 0);
  g_assert_cmpint (s.phase, ==, GUI_PHASE_PREPARING);
  g_assert_cmpstr (s.detail, ==, "Keep your finger off the sensor for a moment.");
  g_assert_cmpstr (s.finger_name, ==, "right-middle");
  g_autoptr(FpPrint) print = gui_demo_progress (8);
  gui_state_apply_progress_print (&s, 7, print);
  g_assert_cmpuint (s.accepted_stages, ==, 8); /* telemetry authoritative */
  g_assert_cmpuint (s.target_stages, ==, 0);
  g_assert_cmpint (s.next_guidance, >=, GUI_GUIDANCE_UP);
  g_assert_cmpint (s.next_guidance, <=, GUI_GUIDANCE_UP_LEFT);
  for (guint i = 1; i < 9; i += 2)
    g_assert_cmpfloat (s.sector_fill[s.next_guidance], <=, s.sector_fill[i]);
  g_assert_true (s.has_last_pose);
  g_assert_cmpfloat (s.last_x, ==, 0);
  g_assert_cmpfloat (s.last_y, ==, 0);
  g_assert_cmpfloat (s.last_angle_deg, ==, 0);
  g_assert_cmpint (s.finger_prompt, ==, GUI_FINGER_LIFT);
  g_assert_cmpstr (s.headline, ==, "Now try another angle");
  g_assert_cmpstr (s.detail, ==, "Shift or tilt your finger toward the highlighted edge.");
  g_assert_cmpint (s.feedback_us, >, 0);
  gsize len;
  const guchar *pixels = fp_image_get_data (fp_print_get_image (print), &len);
  g_assert_cmpmem (s.coverage_grid, sizeof s.coverage_grid, pixels, len);
  g_assert_cmpuint (s.coverage_grid[24 * 80 + 40], >, 0);
  g_assert_cmpuint (s.coverage_grid[0], ==, 0);
  g_autoptr(GVariant) data = NULL, sectors = NULL;
  g_object_get (print, "fpi-data", &data, NULL);
  g_assert_true (g_variant_is_of_type (data, G_VARIANT_TYPE ("(uuuyddd(ddddddddd))")));
  sectors = g_variant_get_child_value (data, 7);
  for (guint i = 0; i < 9; i++) {
    double fill;
    g_variant_get_child (sectors, i, "d", &fill);
    g_assert_cmpfloat (s.sector_fill[i], ==, fill);
  }
  g_object_set (print, "fpi-data", g_variant_new_string ("malformed"), NULL);
  gui_state_apply_progress_print (&s, -1, print);
  g_assert_cmpuint (s.accepted_stages, ==, 8); /* percentage is never a patch count */
  g_object_set (print, "fpi-data", g_variant_new ("(uuuyddd(ddddddddd))", 0u, 90u, 15u, 255,
                NAN, INFINITY, 400., NAN, -1., 2., 0., 0., 0., 0., 0., 0.), NULL);
  gui_state_apply_progress_print (&s, 90, print);
  g_assert_false (s.has_last_pose);
  g_assert_cmpuint (s.accepted_stages, ==, 15);
  g_assert_cmpfloat (s.sector_fill[0], ==, 0);
  g_assert_cmpfloat (s.sector_fill[1], ==, 0);
  g_assert_cmpfloat (s.sector_fill[2], ==, 1);
  g_clear_object (&print->image);
  print->image = fp_image_new (10, 10);
  gui_state_apply_progress_print (&s, 2, print); /* wrong dimensions ignored */
  gui_state_apply_progress_print (&s, 2, NULL);
  g_assert_cmpuint (s.accepted_stages, ==, 2);
  g_assert_cmpstr (gui_guidance_label ((GuiGuidance) -1), ==, "Center");
  gui_demo_state (&s, "left-index", 17);
  g_assert_cmpint (s.phase, ==, GUI_PHASE_ENROLL_COMPLETE);
  g_assert_cmpint (s.next_guidance, ==, GUI_GUIDANCE_COMPLETE);
  g_assert_cmpstr (s.headline, ==, "All set!");
  g_assert_cmpstr (s.detail, ==, "Your fingerprint is ready. Click Test Verify below to try it.");
}

static void
check_coverage (void)
{
  GuiState s;
  gui_state_init (&s, NULL, 100);
  g_assert_true (gui_state_coverage_driven (&s));
  g_assert_cmpuint (s.target_stages, ==, 0);
  g_assert_cmpuint (gui_state_coverage_percent (&s), ==, 0);
  gui_state_apply_finger_status (&s, FP_FINGER_STATUS_NEEDED);
  g_assert_cmpstr (s.headline, ==, "Touch the fingerprint sensor");
  g_assert_cmpstr (s.detail, ==, "Rest the center of your finger naturally, then lift.");
  g_autoptr(FpPrint) first = gui_demo_progress (1);
  gui_state_apply_progress_print (&s, 6, first);
  g_assert_cmpfloat (gui_state_progress_fraction (&s), <, .06);
  s.progress_us = g_get_monotonic_time () - 175000;
  g_assert_cmpfloat_with_epsilon (gui_state_progress_fraction (&s), .03, .002);
  s.progress_us = g_get_monotonic_time () - 350000;
  g_assert_cmpfloat_with_epsilon (gui_state_progress_fraction (&s), .06, .00001);
  static const guint expected[] = {6, 12, 18, 24, 29, 35, 41, 47, 53, 59, 65, 71, 76, 82, 88, 94, 100};
  static const guint cues[] = {0, 0, 0, 0, 3, 7, 1, 5, 3, 7, 1, 5, 3, 7, 1, 5, 9};
  guint previous = 0;
  for (guint stage = 1; stage <= 17; stage++) {
    gui_demo_state (&s, NULL, stage);
    guint pct = gui_state_coverage_percent (&s);
    g_assert_cmpuint (pct, >, previous);
    g_assert_cmpuint (pct, ==, expected[stage - 1]);
    g_assert_cmpuint (s.next_guidance, ==, cues[stage - 1]);
    g_assert_cmpuint (gui_state_coverage_step (&s), ==, stage < 5 ? 1 : 2);
    if (stage < 5) {
      g_assert_cmpstr (s.headline, ==, "Lift and touch again");
      g_assert_cmpstr (s.detail, ==, "Rest the center of your finger naturally, then lift.");
    } else if (stage == 5) {
      g_assert_cmpstr (s.headline, ==, "Now try another angle");
      g_assert_cmpstr (s.detail, ==, "Shift or tilt your finger toward the highlighted edge.");
    }
    previous = pct;
  }
  g_assert_cmpuint (previous, ==, 100);
  g_assert_cmpuint (gui_state_lit_zones (&s), ==, 5);
  g_assert_cmpuint (s.accepted_stages, ==, 17);
  /* Derived diagonals carry no independent progress or full-region credit. */
  s.phase = GUI_PHASE_ENROLLING;
  s.sector_fill[2] = s.sector_fill[4] = s.sector_fill[6] = s.sector_fill[8] = 0;
  g_assert_cmpuint (gui_state_coverage_percent (&s), ==, 99);
  g_assert_cmpuint (gui_state_lit_zones (&s), ==, 5);
  s.sector_fill[3] = .5;
  g_assert_cmpuint (gui_state_lit_zones (&s), ==, 4);
  g_assert_cmpuint (gui_state_coverage_percent (&s), ==, 91);
  s.accepted_stages = 24;
  gui_state_enroll_complete (&s);
  g_assert_cmpuint (gui_state_coverage_percent (&s), ==, 100);
  g_assert_cmpuint (gui_state_lit_zones (&s), ==, 4); /* cap never invents lit areas */
  g_assert_nonnull (strstr (s.detail, "Enrollment limit reached"));
}


static void
check_system_guidance (void)
{
  GuiState s;
  gui_state_init (&s, "right-middle", 0);
  gui_state_apply_finger_status (&s, FP_FINGER_STATUS_NEEDED);
  /* The first edge actually landed on the left, not the default right.
   * The UI must use sectors and next target, never a local scan schedule. */
  double fill[9] = { [0] = 1., [7] = 1. / 3. };
  gui_state_apply_coverage (&s, 6, GUI_GUIDANCE_RIGHT, fill);
  g_assert_cmpmem (s.sector_fill, sizeof s.sector_fill, fill, sizeof fill);
  g_assert_cmpint (s.next_guidance, ==, GUI_GUIDANCE_RIGHT);
  g_assert_cmpstr (s.headline, ==, "Now try another angle");
  g_assert_false (s.has_last_pose);
  g_assert_cmpuint (gui_state_coverage_percent (&s), ==, 35);
  gui_state_apply_retry (&s, GUI_GUIDANCE_DOWN, "duplicate");
  gui_state_apply_finger_status (&s, FP_FINGER_STATUS_NEEDED);
  g_assert_cmpuint (s.accepted_stages, ==, 6);
  g_assert_cmpint (s.next_guidance, ==, GUI_GUIDANCE_DOWN);
  g_assert_cmpint (s.retry_reason, ==, GUI_RETRY_DUPLICATE);
  g_assert_cmpstr (s.headline, ==, "Move your finger slightly");
  for (guint i = 0; i < G_N_ELEMENTS (fill); i++)
    fill[i] = 1.;
  gui_state_apply_coverage (&s, 17, GUI_GUIDANCE_COMPLETE, fill);
  g_assert_false (s.retry_active);
  g_assert_cmpint (s.phase, ==, GUI_PHASE_ENROLLING);
  g_assert_cmpuint (gui_state_coverage_percent (&s), ==, 99);
  gui_state_enroll_complete (&s); /* Only after enroll-completed. */
  g_assert_cmpuint (gui_state_coverage_percent (&s), ==, 100);
}

static void
check_retry (void)
{
  static const char *const tokens[] = {"center", "up", "up-right", "right", "down-right", "down", "down-left", "left", "up-left"};
  GuiState s;
  gui_state_init (&s, "left-thumb", 15);
  gui_state_apply_finger_status (&s, FP_FINGER_STATUS_NEEDED);
  g_assert_cmpint (s.retry_reason, ==, GUI_RETRY_NONE);
  g_assert_cmpint (s.retry_us, ==, 0);
  for (guint i = 0; i < G_N_ELEMENTS (tokens); i++) {
    g_autofree char *message = g_strdup_printf ("Move a little [guidance=%s reason=duplicate]  ", tokens[i]);
    gui_state_apply_retry_message (&s, message);
    g_assert_cmpint (s.next_guidance, ==, (GuiGuidance) i);
    g_assert_cmpstr (s.headline, ==, "Move your finger slightly");
    g_assert_cmpstr (s.detail, ==, "That area is already captured — shift further toward the highlighted edge.");
    g_assert_cmpint (s.retry_reason, ==, GUI_RETRY_DUPLICATE);
    g_assert_cmpint (s.retry_us, >, 0);
    g_assert_cmpint (s.progress_us, ==, 0); /* A retry never emits an accepted pulse. */
    g_assert_true (s.retry_active);
    g_assert_cmpint (s.finger_prompt, ==, GUI_FINGER_PLACE);
    g_assert_cmpuint (s.retry_count, ==, i + 1);
  }
  static const struct {
    const char *token, *headline, *detail;
    GuiRetryReason reason;
  } cases[] = {
    {"duplicate", "Move your finger slightly", "That area is already captured — shift further toward the highlighted edge.", GUI_RETRY_DUPLICATE},
    {"low-contact", "Press a bit firmer", "Cover more of the sensor surface with your fingertip.", GUI_RETRY_LOW_CONTACT},
    {"too-short", "Hold a moment longer", "Rest your finger steady for about half a second.", GUI_RETRY_TOO_SHORT},
    {"blurry", "Hold your finger still", "Keep your finger steady until prompted to lift.", GUI_RETRY_BLURRY},
    {"unknown", "Try again", "Fallback explanation", GUI_RETRY_OTHER},
    {"duplicate-extra", "Try again", "Fallback explanation", GUI_RETRY_OTHER}
  };
  for (guint i = 0; i < G_N_ELEMENTS (cases); i++) {
    g_autofree char *message = g_strdup_printf ("Fallback explanation [guidance=right reason=%s]", cases[i].token);
    gui_state_apply_retry_message (&s, message);
    g_assert_cmpint (s.retry_reason, ==, cases[i].reason);
    g_assert_cmpstr (s.headline, ==, cases[i].headline);
    g_assert_cmpstr (s.detail, ==, cases[i].detail);
    gui_state_apply_finger_status (&s, FP_FINGER_STATUS_NEEDED);
    g_assert_cmpstr (s.headline, ==, cases[i].headline); /* Survives lift. */
  }
  gui_state_apply_retry_message (&s, "Legacy message [guidance=up]");
  g_assert_cmpint (s.next_guidance, ==, GUI_GUIDANCE_UP);
  g_assert_cmpint (s.retry_reason, ==, GUI_RETRY_OTHER);
  g_assert_cmpstr (s.headline, ==, "Try again");
  g_assert_cmpstr (s.detail, ==, "Legacy message");
  const char *bad[] = {NULL, "", "Press steadily", "Try [guidance=unknown]", "Try [guidance=up", "Try [guidance=up] extra", "[guidance=]", "\xff"};
  for (guint i = 0; i < G_N_ELEMENTS (bad); i++) {
    s.next_guidance = GUI_GUIDANCE_LEFT;
    gui_state_apply_retry_message (&s, bad[i]);
    g_assert_cmpint (s.next_guidance, ==, GUI_GUIDANCE_LEFT);
    g_assert_cmpint (s.retry_reason, ==, GUI_RETRY_OTHER);
    g_assert_cmpstr (s.headline, ==, "Try again");
    g_assert_true (g_utf8_validate (s.detail, -1, NULL));
    g_assert_cmpuint (strlen (s.detail), >, 0);
  }
  gui_state_apply_retry_message (&s, "Try [guidance=unknown]");
  g_assert_cmpstr (s.detail, ==, "Try");
  char long_message[2048];
  memset (long_message, 'x', sizeof long_message - 1);
  long_message[sizeof long_message - 1] = 0;
  gui_state_apply_retry_message (&s, long_message);
  g_assert_cmpuint (strlen (s.detail), ==, 255);
  g_autofree char *multibyte = g_strnfill (260, 'x');
  memcpy (multibyte + 254, "\xc3\xa9", 2);
  gui_state_apply_retry_message (&s, multibyte);
  g_assert_true (g_utf8_validate (s.detail, -1, NULL));
  g_assert_cmpuint (strlen (s.detail), ==, 254);
}

static void
check_finger (void)
{
  GuiState s;
  gui_state_init (&s, NULL, 15);
  g_assert_cmpint (s.phase, ==, GUI_PHASE_PREPARING);
  gui_state_apply_finger_status (&s, FP_FINGER_STATUS_NONE);
  g_assert_cmpint (s.phase, ==, GUI_PHASE_PREPARING);
  gui_state_apply_finger_status (&s, FP_FINGER_STATUS_NEEDED);
  g_assert_cmpint (s.finger_prompt, ==, GUI_FINGER_PLACE);
  g_assert_cmpint (s.phase, ==, GUI_PHASE_ENROLLING);
  g_assert_cmpstr (s.headline, ==, "Touch the fingerprint sensor");
  g_assert_cmpstr (s.detail, ==, "Rest the center of your finger naturally, then lift.");
  gui_state_apply_finger_status (&s, FP_FINGER_STATUS_NEEDED | FP_FINGER_STATUS_PRESENT);
  g_assert_cmpint (s.finger_prompt, ==, GUI_FINGER_HOLD);
  gui_state_apply_finger_status (&s, FP_FINGER_STATUS_PRESENT);
  g_assert_cmpint (s.finger_prompt, ==, GUI_FINGER_LIFT);
  gui_state_apply_retry_message (&s, "Too far [guidance=center reason=no-overlap]");
  g_assert_cmpint (s.finger_prompt, ==, GUI_FINGER_LIFT); /* Rejected while still down. */
  gint64 feedback = s.feedback_us;
  g_assert_true (s.retry_border);
  gui_state_apply_finger_status (&s, FP_FINGER_STATUS_NEEDED);
  g_assert_cmpint (s.finger_prompt, ==, GUI_FINGER_PLACE);
  g_assert_false (s.retry_border);
  g_assert_true (s.retry_active);
  g_assert_cmpstr (s.detail, ==, "Too far");
  gui_state_apply_finger_status (&s, FP_FINGER_STATUS_NEEDED | FP_FINGER_STATUS_PRESENT);
  g_assert_cmpstr (s.detail, ==, "Too far");
  g_assert_cmpint (s.feedback_us, ==, feedback);
  gui_state_apply_progress_print (&s, 2, NULL);
  g_assert_false (s.retry_active);
  g_assert_cmpuint (s.retry_count, ==, 1);
  g_assert_cmpint (s.retry_reason, ==, GUI_RETRY_NONE);
  g_assert_cmpstr (s.headline, ==, "Lift and touch again");
  gui_state_apply_finger_status (&s, FP_FINGER_STATUS_NONE);
  g_assert_cmpint (s.finger_prompt, ==, GUI_FINGER_NONE);
  gui_state_begin_prepare (&s, TRUE);
  g_assert_cmpstr (s.headline, ==, "Touch the sensor to test");
  g_assert_cmpstr (s.detail, ==, "Rest your enrolled finger on the sensor.");
  gui_state_apply_finger_status (&s, FP_FINGER_STATUS_NEEDED);
  g_assert_cmpint (s.finger_prompt, ==, GUI_FINGER_PLACE);
  g_assert_cmpint (s.phase, ==, GUI_PHASE_VERIFYING);
  g_assert_cmpstr (s.headline, ==, "Touch the sensor to test");
  s.phase = GUI_PHASE_ENROLL_COMPLETE;
  gui_state_apply_finger_status (&s, FP_FINGER_STATUS_PRESENT);
  g_assert_cmpint (s.finger_prompt, ==, GUI_FINGER_NONE);
}

static FpPrint *
template_print (void)
{
  guint16 frames[5 * 150 * 52], background[150 * 52] = {0};
  guint32 times[] = {160, 180, 200, 220, 240};
  guint8 grid[80 * 48], *blob = NULL;
  uintptr_t len = 0;
  ElanpressEnrollReport report = {0};
  for (guint y = 0; y < 52; y++)
    for (guint x = 0; x < 150; x++) {
      float u = x - 74.5f, v = y - 25.5f;
      float phase = u / 9 + .0017f * v * v + .0008f * u * v;
      frames[y * 150 + x] = (guint16) lroundf (6000 + 500 * sinf (6.2831853f * phase)
                                              + 110 * sinf (u * 1.4f + v * .7f) * cosf (u * .04f + v * .12f));
    }
  for (guint k = 1; k < 5; k++)
    memcpy (frames + k * 150 * 52, frames, 150 * 52 * sizeof (guint16));
  ElanpressEnrollSession *session = elanpress_enroll_new (150, 52, 1);
  g_assert_nonnull (session);
  g_assert_cmpint (elanpress_enroll_feed_frames (session, frames, times, 5, background,
                                                &report, grid, sizeof grid), ==, ELANPRESS_STATUS_OK);
  g_assert_cmpint (elanpress_enroll_export_template (session, &blob, &len), ==, ELANPRESS_STATUS_OK);
  FpPrint *print = g_object_ref_sink (g_object_new (FP_TYPE_PRINT, "driver", "elanpress", "device-id", "synthetic-no-usb",
                                                "fpi-type", FPI_PRINT_RAW, "fpi-data", elanpress_pack_template (blob, len), NULL));
  fp_print_set_finger (print, FP_FINGER_RIGHT_MIDDLE);
  elanpress_buffer_free (blob, len);
  elanpress_enroll_free (session);
  return print;
}

static void
reject_path (const char *path)
{
  g_autoptr(GError) error = NULL;
  g_assert_false (gui_storage_validate (path, &error));
  g_assert_nonnull (error);
}

static void
check_storage (void)
{
  g_autoptr(GError) error = NULL;
  const char *bad[] = {NULL, "", "test.variant", "/tmp/test.variant", "private", "private/../escape", "private/a/../../escape",
                       "private/./file", "./private/file", "private//file", "private/file/", "private-other/file"};
  for (guint i = 0; i < G_N_ELEMENTS (bad); i++)
    reject_path (bad[i]);
  pretend_root = TRUE;
  reject_path ("private/should-not-create/file");
  pretend_root = FALSE;
  g_assert_true (gui_storage_validate ("private/gui-tests-placeholder", &error));
  g_assert_no_error (error);
  g_autofree char *dir = g_mkdtemp (g_strdup ("private/gui-tests-XXXXXX"));
  g_assert_nonnull (dir);
  g_autofree char *path = g_build_filename (dir, "nested", "storage.variant", NULL);
  g_autofree char *parent = g_path_get_dirname (path);
  g_assert_true (gui_storage_validate (path, &error));
  g_assert_no_error (error);
  struct stat st, before;
  g_assert_cmpint (stat (parent, &st), ==, 0);
  g_assert_cmpuint (st.st_mode & 0777, ==, 0700);
  g_autoptr(FpPrint) print = template_print ();
  g_assert_true (gui_storage_save (path, print, FP_FINGER_RIGHT_MIDDLE, &error));
  g_assert_no_error (error);
  g_assert_cmpint (stat (path, &before), ==, 0);
  g_assert_cmpuint (before.st_mode & 0777, ==, 0600);
  g_assert_true (gui_storage_save (path, print, FP_FINGER_LEFT_INDEX, &error));
  g_assert_no_error (error);
  g_assert_cmpint (stat (path, &st), ==, 0);
  g_assert_cmpuint (before.st_ino, !=, st.st_ino); /* atomic replacement */
  g_autoptr(FpPrint) loaded = gui_storage_load (path, "elanpress", "synthetic-no-usb", FP_FINGER_RIGHT_MIDDLE, &error);
  g_assert_no_error (error);
  g_assert_nonnull (loaded);
  g_assert_true (fp_print_equal (print, loaded));
  ElanpressTemplate *tpl = elanpress_load_template (loaded, &error);
  g_assert_no_error (error);
  g_assert_nonnull (tpl);
  elanpress_template_free (tpl);
  /* Exact examples/storage.c reader, not our own helper, proves compatibility. */
  g_autofree char *contents = NULL;
  gsize length;
  g_assert_true (g_file_get_contents (path, &contents, &length, &error));
  g_autoptr(GVariant) variant = g_variant_ref_sink (g_variant_new_from_data (G_VARIANT_TYPE_VARDICT, contents, length, FALSE, NULL, NULL));
  g_autoptr(GVariantDict) dict = g_variant_dict_new (variant);
  g_autoptr(GVariant) entry = g_variant_dict_lookup_value (dict, "elanpress/synthetic-no-usb/8", G_VARIANT_TYPE ("ay"));
  g_assert_nonnull (entry);
  const guint8 *bytes = g_variant_get_fixed_array (entry, &length, 1);
  g_assert_cmpmem (bytes, 3, "FP3", 3);
  g_autoptr(FpPrint) example_loaded = fp_print_deserialize (bytes, length, &error);
  g_assert_no_error (error);
  g_assert_true (fp_print_equal (print, example_loaded));
  g_autoptr(GVariant) other_entry = g_variant_dict_lookup_value (dict, "elanpress/synthetic-no-usb/2", G_VARIANT_TYPE ("ay"));
  g_assert_nonnull (other_entry);
  g_autofree char *cwd = g_get_current_dir ();
  g_autofree char *absolute = g_build_filename (cwd, path, NULL);
  g_assert_true (gui_storage_validate (absolute, &error));
  g_assert_no_error (error);
  g_autofree char *linkpath = g_build_filename (dir, "link", NULL);
  g_assert_cmpint (symlink ("nested", linkpath), ==, 0);
  g_autofree char *through_link = g_build_filename (linkpath, "file", NULL);
  reject_path (through_link);
  g_assert_cmpint (unlink (linkpath), ==, 0);
  g_assert_cmpint (symlink ("nested/storage.variant", linkpath), ==, 0);
  reject_path (linkpath);
  g_assert_false (gui_storage_save (linkpath, print, FP_FINGER_RIGHT_MIDDLE, &error));
  g_assert_nonnull (error);
  g_clear_error (&error);
  g_assert_cmpint (unlink (linkpath), ==, 0);
  g_assert_cmpint (link (path, linkpath), ==, 0);
  reject_path (path);
  g_assert_cmpint (unlink (linkpath), ==, 0);
  g_assert_cmpint (chmod (path, 0644), ==, 0);
  reject_path (path);
  g_assert_cmpint (chmod (path, 0600), ==, 0);
  g_assert_true (g_file_set_contents (path, "not a dictionary", -1, &error));
  g_assert_false (gui_storage_save (path, print, FP_FINGER_RIGHT_MIDDLE, &error));
  g_assert_nonnull (error);
  g_clear_error (&error);
  g_assert_cmpint (unlink (path), ==, 0);
  g_assert_null (gui_storage_load (path, "elanpress", "synthetic-no-usb", FP_FINGER_RIGHT_MIDDLE, &error));
  g_assert_error (error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND);
  g_clear_error (&error);
  g_assert_cmpint (mkfifo (path, 0600), ==, 0);
  reject_path (path);
  g_assert_cmpint (unlink (path), ==, 0);
  g_assert_cmpint (rmdir (parent), ==, 0);
  g_assert_cmpint (rmdir (dir), ==, 0);
}

/* Store arbitrary metadata under the expected key to exercise strict export. */
static void
export_fixture (const char *path, const char *driver, const char *device, FpFinger metadata, FpFinger key_finger)
{
  guint8 payload[128] = {1, 2, 3}; /* synthetic only */
  g_autoptr(FpPrint) print = g_object_ref_sink (g_object_new (FP_TYPE_PRINT,
      "driver", driver, "device-id", device, "fpi-type", FPI_PRINT_RAW,
      "fpi-data", g_variant_new_fixed_array (G_VARIANT_TYPE_BYTE, payload, sizeof payload, 1), NULL));
  fp_print_set_finger (print, metadata);
  fp_print_set_username (print, "synthetic");
  g_autofree guint8 *bytes = NULL;
  gsize size;
  g_autoptr(GError) error = NULL;
  g_assert_true (fp_print_serialize (print, &bytes, &size, &error));
  g_assert_no_error (error);
  g_autofree char *key = g_strdup_printf ("elanpress/0/%x", key_finger);
  g_autoptr(GVariantDict) dict = g_variant_dict_new (NULL);
  g_variant_dict_insert_value (dict, key, g_variant_new_fixed_array (G_VARIANT_TYPE_BYTE, bytes, size, 1));
  g_autoptr(GVariant) value = g_variant_ref_sink (g_variant_dict_end (dict));
  g_assert_true (g_file_set_contents (path, g_variant_get_data (value), g_variant_get_size (value), &error));
  g_assert_no_error (error);
  g_assert_cmpint (chmod (path, 0600), ==, 0);
}

static void
check_export (void)
{
  g_autofree char *dir = g_mkdtemp (g_strdup ("private/gui-export-XXXXXX"));
  g_assert_nonnull (dir);
  g_autofree char *path = g_build_filename (dir, "prints.variant", NULL);
  g_autofree char *output = g_build_filename (dir, "export.fp3", NULL);
  g_autoptr(GError) error = NULL;
  for (FpFinger finger = FP_FINGER_RIGHT_MIDDLE; finger <= FP_FINGER_RIGHT_LITTLE; finger += 2) {
    export_fixture (path, "elanpress", "0", finger, finger);
    gsize bytes_written = 0, size = 0;
    g_autofree char *username = NULL, *bytes = NULL;
    g_assert_true (gui_storage_export_fp3 (path, finger, output, &bytes_written, &username, &error));
    g_assert_no_error (error);
    g_assert_cmpstr (username, ==, "synthetic");
    g_assert_true (g_file_get_contents (output, &bytes, &size, &error));
    g_assert_cmpuint (bytes_written, ==, size);
    g_assert_cmpmem (bytes, 3, "FP3", 3);
    g_autoptr(FpPrint) restored = gui_fp3_validate ((guint8 *) bytes, size, finger, &error);
    g_assert_no_error (error);
    g_assert_nonnull (restored);
    bytes[0] = 'X';
    g_assert_null (gui_fp3_validate ((guint8 *) bytes, size, finger, &error));
    g_assert_nonnull (error);
    g_clear_error (&error);
    struct stat st;
    g_assert_cmpint (stat (output, &st), ==, 0);
    g_assert_cmpuint (st.st_mode & 0777, ==, 0600);
    const char *name = finger == FP_FINGER_RIGHT_MIDDLE ? "right-middle" : "right-little";
    char *argv[] = {"target/gui/elanpress-enroll-gui", "--storage", path, "--finger", (char *) name,
                    "--export-fp3", output, NULL};
    g_autofree char *summary = NULL;
    int status;
    g_assert_true (g_spawn_sync (NULL, argv, NULL, 0, NULL, NULL, &summary, NULL, &status, &error));
    g_assert_true (g_spawn_check_wait_status (status, &error));
    g_assert_no_error (error);
    g_autofree char *expected = g_strdup_printf ("driver=elanpress device_id=0 finger_hex=%s username=synthetic bytes=%zu path=%s\n",
                                               finger == FP_FINGER_RIGHT_MIDDLE ? "8" : "a", size, output);
    g_assert_cmpstr (summary, ==, expected);
    g_assert_cmpint (unlink (output), ==, 0);
  }
  g_assert_false (gui_storage_export_fp3 (path, FP_FINGER_LEFT_INDEX, output, NULL, NULL, &error));
  g_assert_nonnull (error);
  g_clear_error (&error);
  const char *drivers[] = {"wrong", "elanpress", "elanpress"};
  const char *devices[] = {"0", "wrong", "0"};
  for (guint i = 0; i < 3; i++) {
    export_fixture (path, drivers[i], devices[i], i == 2 ? FP_FINGER_LEFT_THUMB : FP_FINGER_RIGHT_MIDDLE, FP_FINGER_RIGHT_MIDDLE);
    g_assert_false (gui_storage_export_fp3 (path, FP_FINGER_RIGHT_MIDDLE, output, NULL, NULL, &error));
    g_assert_nonnull (error);
    g_clear_error (&error);
  }
  export_fixture (path, "elanpress", "0", FP_FINGER_RIGHT_MIDDLE, FP_FINGER_RIGHT_MIDDLE);
  g_assert_cmpint (symlink ("prints.variant", output), ==, 0);
  g_assert_false (gui_storage_export_fp3 (path, FP_FINGER_RIGHT_MIDDLE, output, NULL, NULL, &error));
  g_assert_nonnull (error);
  g_clear_error (&error);
  g_assert_cmpint (unlink (output), ==, 0);
  g_assert_true (g_file_set_contents (path, "corrupted dictionary", -1, &error));
  g_assert_false (gui_storage_export_fp3 (path, FP_FINGER_RIGHT_MIDDLE, output, NULL, NULL, &error));
  g_assert_nonnull (error);
  g_clear_error (&error);
  g_assert_cmpint (unlink (path), ==, 0);
  g_assert_cmpint (rmdir (dir), ==, 0);
}

static void
check_png (void)
{
  g_autoptr(GError) error = NULL;
  g_auto(GStrv) env = g_get_environ ();
  env = g_environ_unsetenv (env, "DISPLAY");
  env = g_environ_unsetenv (env, "WAYLAND_DISPLAY");
  const char *modes[] = {"--demo-render", "--demo-render-outer", "--demo-render-retry", "--demo-render-complete"};
  for (guint i = 0; i < G_N_ELEMENTS (modes); i++) {
    const char *png = "target/gui/test-preview.png";
    char *argv[] = {"target/gui/elanpress-enroll-gui", (char *) modes[i], (char *) png, NULL};
    int status;
    g_assert_true (g_spawn_sync (NULL, argv, env, 0, NULL, NULL, NULL, NULL, &status, &error));
    g_assert_no_error (error);
    g_assert_true (g_spawn_check_wait_status (status, &error));
    g_assert_no_error (error);
    g_autofree char *bytes = NULL;
    gsize len;
    g_assert_true (g_file_get_contents (png, &bytes, &len, &error));
    g_assert_no_error (error);
    g_assert_cmpuint (len, >, 1024);
    g_assert_cmpmem (bytes, 8, "\x89PNG\r\n\x1a\n", 8);
    g_assert_cmpuint (GUINT32_FROM_BE (*(guint32 *) (bytes + 16)), ==, 520);
    g_assert_cmpuint (GUINT32_FROM_BE (*(guint32 *) (bytes + 20)), ==, 504);
    g_assert_cmpint (unlink (png), ==, 0);
  }
}

int
main (int argc, char **argv)
{
  umask (0077);
  g_test_init (&argc, &argv, NULL);
  g_test_add_func ("/gui/progress", check_progress);
  g_test_add_func ("/gui/coverage", check_coverage);
  g_test_add_func ("/gui/system-guidance", check_system_guidance);
  g_test_add_func ("/gui/retry", check_retry);
  g_test_add_func ("/gui/finger-status", check_finger);
  g_test_add_func ("/gui/storage", check_storage);
  g_test_add_func ("/gui/headless-png", check_png);
  g_test_add_func ("/gui/export-fp3", check_export);
  return g_test_run ();
}
