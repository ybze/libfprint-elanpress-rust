/* SPDX-License-Identifier: LGPL-2.1-or-later
 * Offline white-box regression tests of the authoritative adapter. Every USB
 * submission is replaced before inclusion; no USB context/device is created.
 * Uses libfprint's real SSM/timers and the real Rust core.
 */
#include "drivers_api.h"

static void mock_submit (FpiUsbTransfer *, guint, GCancellable *, FpiUsbTransferCallback, gpointer);
static gboolean mock_submit_sync (FpiUsbTransfer *, guint, GError **);
static gboolean mock_cancelled (FpDevice *);
static GCancellable *mock_cancellable (FpDevice *);
static void mock_finger_status (FpDevice *, FpFingerStatusFlags);
static gint64 mock_time (void);
static void mock_enroll_progress (FpDevice *, gint, FpPrint *, GError *);
#define fpi_device_enroll_progress mock_enroll_progress
#define fpi_usb_transfer_submit mock_submit
#define fpi_usb_transfer_submit_sync mock_submit_sync
#define fpi_device_action_is_cancelled mock_cancelled
#define fpi_device_get_cancellable mock_cancellable
#define fpi_device_report_finger_status mock_finger_status
#define g_get_monotonic_time mock_time
#include "elanpress.c"

static guint last_progress;
static void
mock_enroll_progress (FpDevice *dev, gint pct, FpPrint *print, GError *error)
{
  (void) dev;
  g_assert_no_error (error);
  g_assert_cmpint (pct, >=, (gint) last_progress);
  g_assert_cmpint (pct, <=, 100);
  last_progress = pct;
  g_assert_nonnull (print);
  g_object_ref_sink (print);
  g_autoptr(GVariant) data = NULL;
  g_object_get (print, "fpi-data", &data, NULL);
  g_assert_true (g_variant_is_of_type (data, G_VARIANT_TYPE ("(uuuyddd(ddddddddd))")));
  g_autoptr(GVariant) target = g_variant_get_child_value (data, 2);
  g_assert_cmpuint (g_variant_get_uint32 (target), ==, 0);
  g_object_unref (print);
}

enum scenario { STEADY, MAX_FRAMES, MAX_TIME, SHORT_LIFT, EARLY_LIFT, CAL_STALL,
                CAL_ERROR, CAL_BAD_STATUS, BAD_FRAME, CANCELLED, ZERO_DELTA, OLD_FW,
                TWO_FRAME_LIFT, CLEAR_FLICKER, REFRESH, NO_REFRESH };
static enum scenario scenario;
static gint64 clock_us;
static guint polls, off_polls, cal_polls, commands, led_commands;
static gboolean cancelled, finished, saw_present;
static gboolean opening;
static guint8 sensor_width, sensor_height;
static GError *capture_error;
static GCancellable *cancellable;

static FpFingerStatusFlags statuses[16];
static guint n_statuses, cycle_completions;
static gboolean test_cycle;
static gint64
mock_time (void)
{
  return clock_us;
}

static gboolean
mock_cancelled (FpDevice *dev)
{
  (void) dev;
  return cancelled;
}

static GCancellable *
mock_cancellable (FpDevice *dev)
{
  (void) dev;
  return cancellable;
}

static void
mock_finger_status (FpDevice *dev, FpFingerStatusFlags status)
{
  FpiDeviceElanPress *self = FPI_DEVICE_ELANPRESS (dev);
  if (status & FP_FINGER_STATUS_NEEDED)
    g_assert_true (self->prepared); /* Not before CAP_BG_READ! */
  if (!n_statuses || statuses[n_statuses - 1] != status) {
    g_assert_cmpuint (n_statuses, <, G_N_ELEMENTS (statuses));
    statuses[n_statuses++] = status;
  }
  if (status & FP_FINGER_STATUS_PRESENT)
    saw_present = TRUE;
}

static gboolean
mock_submit_sync (FpiUsbTransfer *transfer, guint timeout, GError **error)
{
  (void) timeout;
  (void) error;
  g_assert_cmpuint (transfer->endpoint, ==, ELANPRESS_EP_CMD_OUT);
  g_assert_cmpmem (transfer->buffer, transfer->length, cmd_stop, sizeof cmd_stop);
  return TRUE;
}

static void
mock_submit (FpiUsbTransfer *t, guint timeout, GCancellable *cancel,
             FpiUsbTransferCallback callback, gpointer data)
{
  FpiDeviceElanPress *self = FPI_DEVICE_ELANPRESS (t->device);
  int state = fpi_ssm_get_cur_state (t->ssm);
  GError *error = NULL;
  (void) timeout;
  g_assert_true (cancel == cancellable);
  t->actual_length = t->length;
  if (opening)
    {
      if (t->endpoint == ELANPRESS_EP_CMD_OUT)
        {
          const guint8 *expected = state == OPEN_DIM_SEND ? cmd_dim : cmd_fw;
          g_assert_cmpmem (t->buffer, t->length, expected, 2);
        }
      else if (state == OPEN_DIM_READ)
        {
          t->buffer[0] = sensor_height;
          t->buffer[1] = t->buffer[3] = 0;
          t->buffer[2] = sensor_width;
        }
      else
        {
          t->buffer[0] = 0x01;
          t->buffer[1] = 0x87;
        }
      callback (t, t->device, data, NULL);
      fpi_usb_transfer_unref (t);
      return;
    }
  if (t->endpoint == ELANPRESS_EP_CMD_OUT)
    {
      commands++;
      g_assert_cmpint (t->length, ==, 2);
      if (state == CAP_LED_ON)
        led_commands++;
      if (state == CAP_CAL_REQUEST)
        g_assert_cmpuint (led_commands, ==, 0);
      if (scenario == CANCELLED && state == CAP_POLL_REQUEST && polls >= 2)
        {
          cancelled = TRUE;
          elanpress_cancel (t->device);
          error = g_error_new_literal (G_IO_ERROR, G_IO_ERROR_CANCELLED, "simulated cancellation");
        }
    }
  else if (t->endpoint == ELANPRESS_EP_CMD_IN)
    {
      if (state == CAP_MEAN_READ)
        {
          t->buffer[0] = scenario == ZERO_DELTA ? 3 : 7;
          t->buffer[1] = scenario == ZERO_DELTA ? 235 : 215; /* 1000 or 2000 */
        }
      else
        {
          cal_polls++;
          if (scenario == CAL_ERROR)
            error = g_error_new_literal (G_IO_ERROR, G_IO_ERROR_TIMED_OUT, "simulated calibration timeout");
          t->buffer[0] = scenario == CAL_BAD_STATUS ? 0x7f :
            (cal_polls == 1 || scenario == CAL_STALL ? 1 : 3);
        }
    }
  else
    {
      g_assert_cmpuint (t->endpoint, ==, ELANPRESS_EP_IMG_IN);
      g_assert_cmpint (t->length, ==, ELANPRESS_PIXELS * 2);
      guint16 value = state == CAP_PRE_READ ? 1000 :
        (scenario == REFRESH || scenario == NO_REFRESH ? 500 : 0);
      if (state == CAP_POLL_READ)
        {
          clock_us += scenario == MAX_TIME ? 60000 : 25000;
          if (self->wait_for_finger_off)
            {
              /* First two polls are still touched; then exactly ten clear. */
              value = off_polls++ < 2 ? 6000 : 0;
            }
          else
            {
              polls++;
              value = 6000;
              if (scenario == MAX_FRAMES || scenario == MAX_TIME)
                value += (polls % 2) * 200;
              if ((scenario == SHORT_LIFT && polls > 1) || (scenario == EARLY_LIFT && polls > 5) ||
                  (scenario == TWO_FRAME_LIFT && polls > 2))
                value = 0;
              if (scenario == CLEAR_FLICKER && (polls == 5 || polls == 6))
                value = 0; /* Two clear frames must NOT end a burst. */
              if (scenario == REFRESH || scenario == NO_REFRESH) {
                if (polls <= 50) {
                  g_assert_cmpuint (self->background[0], ==, 500);
                  value = scenario == REFRESH ? 400 : 500;
                } else {
                  g_assert_cmpuint (self->background[0], ==, scenario == REFRESH ? 400 : 500);
                }
              }
              if (scenario == BAD_FRAME)
                value = 0x4000;
            }
        }
      for (guint i = 0; i < ELANPRESS_PIXELS; i++)
        {
          t->buffer[2 * i] = value & 0xff;
          t->buffer[2 * i + 1] = value >> 8;
        }
    }
  callback (t, t->device, data, error);
  fpi_usb_transfer_unref (t);
}

static void
capture_done (FpiSsm *ssm, FpDevice *dev, GError *error)
{
  (void) ssm;
  if (test_cycle && ++cycle_completions == 1) {
    g_assert_no_error (error);
    /* The same production transition used by enroll AND verify callbacks. */
    elanpress_wait_for_lift (FPI_DEVICE_ELANPRESS (dev));
    elanpress_capture_touch (FPI_DEVICE_ELANPRESS (dev), capture_done);
    return;
  }
  finished = TRUE;
  capture_error = error;
}

static void
run_capture (enum scenario which, gboolean wait_for_lift)
{
  g_autoptr(FpiDeviceElanPress) self = g_object_new (fpi_device_elanpress_get_type (), NULL);
  scenario = which;
  clock_us = 1000000;
  polls = off_polls = cal_polls = commands = led_commands = 0;
  cancelled = finished = saw_present = FALSE;
  capture_error = NULL;
  n_statuses = 1;
  statuses[0] = FP_FINGER_STATUS_NONE;
  cycle_completions = 0;
  self->frame_width = 150;
  self->frame_height = 52;
  self->fw_version = which == OLD_FW ? 0x0137 : 0x0187;
  self->wait_for_finger_off = wait_for_lift;
  if (which == CAL_STALL)
    g_test_expect_message ("libfprint", G_LOG_LEVEL_WARNING, "*calibration timed out after 100 polls*");
  if (which == CAL_ERROR)
    g_test_expect_message ("libfprint", G_LOG_LEVEL_WARNING, "*optional pre-LED calibration failed*");
  if (which == CAL_BAD_STATUS)
    g_test_expect_message ("libfprint", G_LOG_LEVEL_WARNING, "*calibration status 0x7f*");
  elanpress_capture_touch (self, capture_done);
  while (!finished)
    g_main_context_iteration (NULL, TRUE);
  g_test_assert_expected_messages ();
  g_assert_cmpuint (led_commands, ==, 1);
  if (which == ZERO_DELTA || which == OLD_FW)
    g_assert_cmpuint (cal_polls, ==, 0);
  else if (which == CAL_STALL)
    g_assert_cmpuint (cal_polls, ==, 100);
  else if (which == CAL_ERROR || which == CAL_BAD_STATUS)
    g_assert_cmpuint (cal_polls, ==, 1);
  else
    g_assert_cmpuint (cal_polls, ==, 2);
  if (which == SHORT_LIFT)
    g_assert_error (capture_error, FP_DEVICE_RETRY, FP_DEVICE_RETRY_TOO_SHORT);
  else if (which == BAD_FRAME)
    g_assert_error (capture_error, FP_DEVICE_ERROR, FP_DEVICE_ERROR_PROTO);
  else if (which == CANCELLED)
    {
      g_assert_error (capture_error, G_IO_ERROR, G_IO_ERROR_CANCELLED);
      g_assert_null (self->frames);
      g_assert_null (self->background);
    }
  else
    {
      g_assert_no_error (capture_error);
      g_assert_true (saw_present);
      g_assert_cmpuint (self->timestamps[0], ==, 0);
      if (which == MAX_FRAMES)
        g_assert_cmpuint (self->num_frames, ==, 26);
      else if (which == MAX_TIME)
        {
          g_assert_cmpuint (self->num_frames, ==, 12);
          g_assert_cmpuint (self->timestamps[11], >=, 650);
        }
      else if (which == EARLY_LIFT)
        g_assert_cmpuint (self->num_frames, ==, 5);
      else if (which == TWO_FRAME_LIFT)
        {
          g_assert_cmpuint (self->num_frames, ==, 2);
          g_assert_cmpuint ((clock_us - self->t0_us) / 1000, ==, 100);
        }
      else
        {
          g_assert_cmpuint (self->num_frames, ==, which == CLEAR_FLICKER ? 8 : 9);
          g_assert_cmpuint (self->timestamps[self->num_frames - 1], ==, which == CLEAR_FLICKER ? 225 : 200);
        }
      g_test_expect_message ("libfprint", G_LOG_LEVEL_DEBUG,
                             "*press action=enroll stage=3 outcome=0 score=0.900000 novelty=0.100000 contact=0.800000 clarity=0.750000 frames=* duration_ms=*");
      elanpress_press_summary (self, "enroll", 3, 0, .9f, .1f, .8f, .75f);
      g_test_assert_expected_messages ();
      if (wait_for_lift)
        g_assert_cmpuint (off_polls, ==, 12);
    }
  g_clear_error (&capture_error);
  /* finalize must free live enrollment/burst/background resources too. */
  self->enroll_session = elanpress_enroll_new (150, 52, 0);
  g_assert_nonnull (self->enroll_session);
  self->templates = g_ptr_array_new_with_free_func (elanpress_template_destroy);
}

static void
check_open_dimensions (guint8 width, guint8 height, gboolean supported)
{
  g_autoptr(FpiDeviceElanPress) self = g_object_new (fpi_device_elanpress_get_type (), NULL);
  opening = TRUE;
  cancelled = finished = FALSE;
  sensor_width = width;
  sensor_height = height;
  fpi_ssm_start (fpi_ssm_new (FP_DEVICE (self), open_run_state, OPEN_NUM_STATES), capture_done);
  g_assert_true (finished);
  if (supported)
    {
      g_assert_no_error (capture_error);
      g_assert_cmpuint (self->frame_width, ==, 150);
      g_assert_cmpuint (self->frame_height, ==, 52);
      g_assert_cmpuint (self->fw_version, ==, 0x0187);
    }
  else
    g_assert_error (capture_error, FP_DEVICE_ERROR, FP_DEVICE_ERROR_NOT_SUPPORTED);
  g_clear_error (&capture_error);
  opening = FALSE;
}

static void
image_destroyed (gpointer data, GObject *image)
{
  (void) image;
  *(gboolean *) data = TRUE;
}

int
main (int argc, char **argv)
{
  g_test_init (&argc, &argv, NULL);
  cancellable = g_cancellable_new ();
  check_open_dimensions (150, 52, TRUE);
  check_open_dimensions (149, 51, TRUE);
  check_open_dimensions (150, 54, FALSE);
  for (enum scenario i = STEADY; i <= NO_REFRESH; i++)
    run_capture (i, FALSE);
  run_capture (STEADY, TRUE);
  test_cycle = TRUE;
  run_capture (STEADY, FALSE);
  test_cycle = FALSE;
  const FpFingerStatusFlags expected[] = {
    FP_FINGER_STATUS_NONE, FP_FINGER_STATUS_NEEDED,
    FP_FINGER_STATUS_NEEDED | FP_FINGER_STATUS_PRESENT,
    FP_FINGER_STATUS_PRESENT, FP_FINGER_STATUS_NEEDED,
    FP_FINGER_STATUS_NEEDED | FP_FINGER_STATUS_PRESENT
  };
  g_assert_cmpuint (n_statuses, ==, G_N_ELEMENTS (expected));
  g_assert_cmpmem (statuses, n_statuses * sizeof statuses[0], expected, sizeof expected);
  g_assert_cmpuint (off_polls, ==, 12);
  g_autoptr(FpiDeviceElanPress) self = g_object_new (fpi_device_elanpress_get_type (), NULL);
  ElanpressEnrollReport report = { .outcome = ELANPRESS_ENROLL_OUTCOME_ACCEPTED,
                                  .accepted_patches = 1, .target_patches = 0 };
  g_assert_cmpint (FP_DEVICE_GET_CLASS (self)->nr_enroll_stages, ==, 100);
  guint8 grid[ELANPRESS_GRID_SIZE] = {0, 1, 4};
  FpPrint *progress = g_object_ref_sink (elanpress_progress_print (FP_DEVICE (self), &report, grid));
  FpImage *image = fp_print_get_image (progress);
  gboolean destroyed = FALSE;
  g_assert_nonnull (image);
  g_assert_cmpuint (fp_image_get_width (image), ==, 80);
  g_assert_cmpuint (fp_image_get_height (image), ==, 48);
  g_assert_cmpuint (image->data[0], ==, 0);
  g_assert_cmpuint (image->data[1], ==, 112);
  g_assert_cmpuint (image->data[2], ==, 255);
  g_object_weak_ref (G_OBJECT (image), image_destroyed, &destroyed);
  g_object_unref (progress);
  g_assert_true (destroyed);
  /* Drive the production stage mapper with growing, stalled and regressing
   * telemetry; monotonic protection and both completion causes must reach 100. */
  for (guint count = 1; count <= COVERAGE_MAX_PATCHES; count++) {
    report.accepted_patches = count;
    for (guint z = 0; z < 9; z++)
      report.sector_fill[z] = count % 2 ? .1f : .3f;
    report.outcome = count == COVERAGE_MAX_PATCHES ? ELANPRESS_ENROLL_OUTCOME_COMPLETED : ELANPRESS_ENROLL_OUTCOME_ACCEPTED;
    elanpress_report_enroll_progress (self, &report, grid);
    g_assert_cmpuint (self->enroll_stage, ==, last_progress);
    if (count < COVERAGE_MAX_PATCHES)
      g_assert_cmpuint (last_progress, <=, 99);
  }
  g_assert_cmpuint (last_progress, ==, 100);
  self->enroll_stage = last_progress = 0;
  report.accepted_patches = 17;
  report.sector_fill[0] = (float) CENTER_LIT_FILL;
  for (guint z = 1; z < 9; z++)
    report.sector_fill[z] = (float) OUTER_LIT_FILL;
  report.outcome = ELANPRESS_ENROLL_OUTCOME_ACCEPTED;
  elanpress_report_enroll_progress (self, &report, grid);
  g_assert_cmpuint (last_progress, ==, 99);
  report.outcome = ELANPRESS_ENROLL_OUTCOME_COMPLETED;
  elanpress_report_enroll_progress (self, &report, grid);
  g_assert_cmpuint (last_progress, ==, 100);
  /* Exercise the production log path, including every real v2 verify field. */
  ElanpressVerifyReport verify = { .matched = 1, .score = .875f, .quality_ok = 1,
                                  .overlap_pixels = 2345, .consistent_neighbors = 2,
                                  .best_patch_index = 3, .contact_fraction = .75f };
  self->num_frames = 8;
  self->t0_us = g_get_monotonic_time ();
  g_test_expect_message ("libfprint", G_LOG_LEVEL_DEBUG,
                         "*press action=verify matched=1 score=0.875000 quality_ok=1 overlap_pixels=2345 consistent_neighbors=2 best_patch_index=3 contact=0.750000 frames=8 duration_ms=*");
  elanpress_verify_summary (self, &verify, TRUE, TRUE);
  g_test_assert_expected_messages ();

  g_object_unref (cancellable);
  g_print ("PASS: real adapter SSM: steady/max-frames/max-time/lift, calibration order/skip/stall/error, malformed frames, cancellation, progress image ownership\n");
  return 0;
}
