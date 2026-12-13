/* SPDX-License-Identifier: LGPL-2.1-or-later
 * ELAN press-type USB transport, based on Filip Spanne's 2026 elanpress driver.
 * No pre-scan, C image processing, SIFT, or C matching thresholds.
 */
#define FP_COMPONENT "elanpress"
#include "drivers_api.h"
#include "elanpress.h"
#include "elanpress-helpers.h"
#include "fp-print-private.h"
/* Keep G_MESSAGES_DEBUG=libfprint sufficient for all adapter diagnostics. */
#undef G_LOG_DOMAIN
#define G_LOG_DOMAIN "libfprint"

static const guint8 cmd_dim[] = {0x00, 0x0c};
static const guint8 cmd_fw[] = {0x40, 0x19};
static const guint8 cmd_image[] = {0x00, 0x09};
static const guint8 cmd_calib_mean[] = {0x40, 0x24};
static const guint8 cmd_calibrate[] = {0x40, 0x23};
static const guint8 cmd_led_on[] = {0x40, 0x31};
static const guint8 cmd_stop[] = {0x00, 0x0b};

struct _FpiDeviceElanPress
{
  FpDevice parent;
  guint16 frame_width, frame_height, fw_version;
  gboolean claimed, prepared, wait_for_finger_off, calib_busy;
  guint finger_off_frames, calib_attempts, num_frames, burst_polls;
  guint clear_frames, steady_frames, match_retries, enroll_stage, idle_clear_frames;
  gint64 t0_us;
  guint16 *background, *last_frame, *frames;
  guint32 *timestamps;
  ElanpressEnrollSession *enroll_session;
  GPtrArray *templates;
};

G_DEFINE_TYPE (FpiDeviceElanPress, fpi_device_elanpress, FP_TYPE_DEVICE);

static void
elanpress_reset_burst (FpiDeviceElanPress *self)
{
  g_clear_pointer (&self->last_frame, g_free);
  g_clear_pointer (&self->frames, g_free);
  g_clear_pointer (&self->timestamps, g_free);
  self->num_frames = self->burst_polls = self->clear_frames = self->steady_frames = 0;
  self->t0_us = 0;
}

static void
elanpress_cleanup (FpiDeviceElanPress *self)
{
  elanpress_reset_burst (self);
  g_clear_pointer (&self->enroll_session, elanpress_enroll_free);
  g_clear_pointer (&self->templates, g_ptr_array_unref);
  g_clear_pointer (&self->background, g_free);
  self->prepared = FALSE;
  self->idle_clear_frames = 0;
}

static void
elanpress_send_stop (FpDevice *dev)
{
  g_autoptr(FpiUsbTransfer) transfer = fpi_usb_transfer_new (dev);
  g_autoptr(GError) error = NULL;
  fpi_usb_transfer_fill_bulk_full (transfer, ELANPRESS_EP_CMD_OUT,
                                   (guint8 *) cmd_stop, sizeof cmd_stop, NULL);
  transfer->short_is_error = TRUE;
  if (!fpi_usb_transfer_submit_sync (transfer, ELANPRESS_CMD_TIMEOUT, &error))
    fp_warn ("failed to stop sensor: %s", error->message);
}

/* State transitions and optional-calibration recovery share this callback. */
enum capture_states {
  CAP_PRE_REQUEST, CAP_PRE_READ, CAP_MEAN_REQUEST, CAP_MEAN_READ,
  CAP_CAL_REQUEST, CAP_CAL_READ, CAP_LED_ON, CAP_BG_REQUEST, CAP_BG_READ,
  CAP_POLL_REQUEST, CAP_POLL_READ, CAP_DECIDE, CAP_NUM_STATES
};

static gboolean
elanpress_transfer_error (FpiUsbTransfer *transfer, FpDevice *dev, GError *error)
{
  if (fpi_device_action_is_cancelled (dev))
    {
      g_clear_error (&error);
      error = g_error_new_literal (G_IO_ERROR, G_IO_ERROR_CANCELLED, "Operation was cancelled");
    }
  if (!error)
    return FALSE;
  fpi_ssm_mark_failed (transfer->ssm, error);
  return TRUE;
}

static void
elanpress_prepare_cb (FpiUsbTransfer *transfer, FpDevice *dev,
                      gpointer user_data, GError *error)
{
  FpiDeviceElanPress *self = FPI_DEVICE_ELANPRESS (dev);
  int state = fpi_ssm_get_cur_state (transfer->ssm);
  (void) user_data;

  if (error && !fpi_device_action_is_cancelled (dev))
    {
      g_warning ("elanpress: optional pre-LED calibration failed: %s; continuing", error->message);
      g_error_free (error);
      fpi_ssm_jump_to_state (transfer->ssm, CAP_LED_ON);
      return;
    }
  if (elanpress_transfer_error (transfer, dev, error))
    return;
  if (state == CAP_MEAN_READ)
    {
      guint64 sum = 0;
      /* Firmware's verified 0xff multiplier is intentional, not BE16. */
      guint calib_mean = transfer->buffer[0] * 0xffu + transfer->buffer[1];
      for (guint i = 0; i < ELANPRESS_PIXELS; i++)
        sum += self->background[i];
      double bg_mean = (double) sum / ELANPRESS_PIXELS;
      fp_dbg ("pre-LED background %.0f, calibration mean %u", bg_mean, calib_mean);
      if (ABS (bg_mean - calib_mean) <= 500)
        {
          fpi_ssm_jump_to_state (transfer->ssm, CAP_LED_ON);
          return;
        }
    }
  else if (state == CAP_CAL_READ)
    {
      guint8 status = transfer->buffer[0];
      self->calib_attempts++;
      if (status == 0x01)
        self->calib_busy = TRUE;
      else if (status == 0x03 && self->calib_busy)
        {
          fpi_ssm_jump_to_state (transfer->ssm, CAP_LED_ON);
          return;
        }
      else if (status != 0x03)
        {
          g_warning ("elanpress: calibration status 0x%02x; continuing without calibration", status);
          fpi_ssm_jump_to_state (transfer->ssm, CAP_LED_ON);
          return;
        }
      if (self->calib_attempts >= 100)
        {
          g_warning ("elanpress: calibration timed out after 100 polls; continuing");
          fpi_ssm_jump_to_state (transfer->ssm, CAP_LED_ON);
          return;
        }
      fpi_ssm_jump_to_state_delayed (transfer->ssm, CAP_CAL_REQUEST, 50);
      return;
    }
  fpi_ssm_next_state (transfer->ssm);
}

static void
elanpress_send_cmd (FpiSsm *ssm, FpDevice *dev, const guint8 *cmd,
                    FpiUsbTransferCallback callback)
{
  FpiUsbTransfer *transfer = fpi_usb_transfer_new (dev);
  transfer->ssm = ssm;
  transfer->short_is_error = TRUE;
  fpi_usb_transfer_fill_bulk_full (transfer, ELANPRESS_EP_CMD_OUT, (guint8 *) cmd, 2, NULL);
  fpi_usb_transfer_submit (transfer, ELANPRESS_CMD_TIMEOUT,
                           fpi_device_get_cancellable (dev), callback, NULL);
}

static void
elanpress_read (FpiSsm *ssm, FpDevice *dev, guint8 ep, gsize len,
                FpiUsbTransferCallback callback)
{
  FpiUsbTransfer *transfer = fpi_usb_transfer_new (dev);
  transfer->ssm = ssm;
  transfer->short_is_error = TRUE;
  fpi_usb_transfer_fill_bulk (transfer, ep, len);
  fpi_usb_transfer_submit (transfer, ep == ELANPRESS_EP_IMG_IN ?
                           ELANPRESS_FRAME_TIMEOUT : ELANPRESS_CMD_TIMEOUT,
                           fpi_device_get_cancellable (dev), callback, NULL);
}

static void
elanpress_frame_cb (FpiUsbTransfer *transfer, FpDevice *dev,
                    gpointer user_data, GError *error)
{
  FpiDeviceElanPress *self = FPI_DEVICE_ELANPRESS (dev);
  g_autofree guint16 *frame = NULL;
  int state = fpi_ssm_get_cur_state (transfer->ssm);
  (void) user_data;
  if (elanpress_transfer_error (transfer, dev, error))
    return;
  frame = g_new (guint16, ELANPRESS_PIXELS);
  if (elanpress_core_rotate_frame (transfer->buffer, transfer->actual_length,
                                   self->frame_width, self->frame_height,
                                   frame, ELANPRESS_PIXELS) != ELANPRESS_STATUS_OK)
    goto malformed;
  for (guint i = 0; i < ELANPRESS_PIXELS; i++)
    if (frame[i] > 0x3fff)
      goto malformed;
  if (state == CAP_PRE_READ || state == CAP_BG_READ)
    {
      g_free (self->background);
      self->background = g_steal_pointer (&frame);
      if (state == CAP_BG_READ)
        self->prepared = TRUE;
    }
  else
    {
      g_free (self->last_frame);
      self->last_frame = g_steal_pointer (&frame);
    }
  fpi_ssm_next_state (transfer->ssm);
  return;
malformed:
  fpi_ssm_mark_failed (transfer->ssm,
                       fpi_device_error_new_msg (FP_DEVICE_ERROR_PROTO, "Malformed 14-bit ELAN frame"));
}

static void
elanpress_decide (FpiSsm *ssm, FpDevice *dev)
{
  FpiDeviceElanPress *self = FPI_DEVICE_ELANPRESS (dev);
  TouchStats stats = {0};
  guint32 elapsed_ms;
  if (elanpress_core_measure_touch (self->last_frame, self->background, ELANPRESS_PIXELS,
                                    DEFAULT_TOUCH_PIXEL_DELTA, DEFAULT_TOUCH_MIN_COVERAGE,
                                    &stats) != ELANPRESS_STATUS_OK)
    {
      fpi_ssm_mark_failed (ssm, fpi_device_error_new (FP_DEVICE_ERROR_PROTO));
      return;
    }
  /* Refresh only after 50 consecutive untouched, strictly darker frames.
   * Never adapt the background to a finger or a brighter transient. */
  if (!self->num_frames) {
    guint64 sum = 0, bg_sum = 0;
    for (guint i = 0; i < ELANPRESS_PIXELS; i++) {
      sum += self->last_frame[i];
      bg_sum += self->background[i];
    }
    if (!stats.has_touch && sum < bg_sum) {
      if (++self->idle_clear_frames >= 50) {
        memcpy (self->background, self->last_frame, ELANPRESS_PIXELS * sizeof (guint16));
        self->idle_clear_frames = 0;
      }
    } else
      self->idle_clear_frames = 0;
  }
  if (self->wait_for_finger_off)
    {
      if (stats.has_touch)
        self->finger_off_frames = 0;
      else if (++self->finger_off_frames >= ELANPRESS_FINGER_OFF_FRAMES)
        {
          self->wait_for_finger_off = FALSE;
          self->finger_off_frames = 0;
          fpi_device_report_finger_status (dev, FP_FINGER_STATUS_NEEDED);
        }
      goto poll;
    }
  if (!self->num_frames && !stats.has_touch)
    goto poll;
  if (!self->num_frames)
    {
      self->t0_us = g_get_monotonic_time ();
      elapsed_ms = 0;
      fpi_device_report_finger_status (dev, FP_FINGER_STATUS_NEEDED | FP_FINGER_STATUS_PRESENT);
    }
  else
    elapsed_ms = (g_get_monotonic_time () - self->t0_us) / 1000;
  self->burst_polls++;
  if (stats.has_touch)
    {
      float diff = 0;
      if (self->num_frames > 0 && self->clear_frames == 0 &&
          elanpress_core_frame_diff (self->last_frame,
                                     self->frames + (self->num_frames - 1) * ELANPRESS_PIXELS,
                                     ELANPRESS_PIXELS, &diff) == ELANPRESS_STATUS_OK && diff <= 110.0f)
        self->steady_frames++;
      else
        self->steady_frames = 1;
      self->clear_frames = 0;
      memcpy (self->frames + self->num_frames * ELANPRESS_PIXELS,
              self->last_frame, ELANPRESS_PIXELS * sizeof (guint16));
      self->timestamps[self->num_frames++] = elapsed_ms;
    }
  else
    {
      self->steady_frames = 0;
      self->clear_frames++;
    }
  if (self->burst_polls >= ELANPRESS_BURST_MAX_FRAMES || elapsed_ms >= ELANPRESS_BURST_MAX_MS ||
      (self->clear_frames >= 3 && elapsed_ms >= 80) ||
      (self->num_frames >= 8 && elapsed_ms >= 200 && self->steady_frames >= 3))
    {
      if (elapsed_ms < 70 || self->num_frames < 2)
        fpi_ssm_mark_failed (ssm, fpi_device_retry_new_msg (FP_DEVICE_RETRY_TOO_SHORT,
                                                          "Too quick — rest finger briefly (~0.3s) [guidance=center reason=too-short]"));
      else
        fpi_ssm_mark_completed (ssm);
      return;
    }
poll:
  g_clear_pointer (&self->last_frame, g_free);
  fpi_ssm_jump_to_state_delayed (ssm, CAP_POLL_REQUEST, ELANPRESS_BURST_POLL_MS);
}

static void
capture_run_state (FpiSsm *ssm, FpDevice *dev)
{
  FpiDeviceElanPress *self = FPI_DEVICE_ELANPRESS (dev);
  if (fpi_device_action_is_cancelled (dev))
    {
      fpi_ssm_mark_failed (ssm, g_error_new_literal (G_IO_ERROR, G_IO_ERROR_CANCELLED, "Operation was cancelled"));
      return;
    }
  switch (fpi_ssm_get_cur_state (ssm))
    {
    case CAP_PRE_REQUEST:
      if (self->prepared)
        fpi_ssm_jump_to_state (ssm, CAP_POLL_REQUEST);
      else if (self->fw_version < 0x0138)
        fpi_ssm_jump_to_state (ssm, CAP_LED_ON);
      else
        elanpress_send_cmd (ssm, dev, cmd_image, elanpress_prepare_cb);
      break;
    case CAP_PRE_READ:
      elanpress_read (ssm, dev, ELANPRESS_EP_IMG_IN, ELANPRESS_PIXELS * 2, elanpress_frame_cb);
      break;
    case CAP_MEAN_REQUEST:
      elanpress_send_cmd (ssm, dev, cmd_calib_mean, elanpress_prepare_cb);
      break;
    case CAP_MEAN_READ:
      elanpress_read (ssm, dev, ELANPRESS_EP_CMD_IN, 2, elanpress_prepare_cb);
      break;
    case CAP_CAL_REQUEST:
      elanpress_send_cmd (ssm, dev, cmd_calibrate, elanpress_prepare_cb);
      break;
    case CAP_CAL_READ:
      elanpress_read (ssm, dev, ELANPRESS_EP_CMD_IN, 1, elanpress_prepare_cb);
      break;
    case CAP_LED_ON:
      elanpress_send_cmd (ssm, dev, cmd_led_on, fpi_ssm_usb_transfer_cb);
      break;
    case CAP_BG_REQUEST:
      elanpress_send_cmd (ssm, dev, cmd_image, fpi_ssm_usb_transfer_cb);
      break;
    case CAP_BG_READ:
      elanpress_read (ssm, dev, ELANPRESS_EP_IMG_IN, ELANPRESS_PIXELS * 2, elanpress_frame_cb);
      break;
    case CAP_POLL_REQUEST:
      /* This state is reached only after CAP_BG_READ has completed. */
      if (self->prepared && !self->num_frames)
        fpi_device_report_finger_status (dev, self->wait_for_finger_off ?
                                         FP_FINGER_STATUS_PRESENT : FP_FINGER_STATUS_NEEDED);
      elanpress_send_cmd (ssm, dev, cmd_image, fpi_ssm_usb_transfer_cb);
      break;
    case CAP_POLL_READ:
      elanpress_read (ssm, dev, ELANPRESS_EP_IMG_IN, ELANPRESS_PIXELS * 2, elanpress_frame_cb);
      break;
    case CAP_DECIDE:
      elanpress_decide (ssm, dev);
      break;
    }
}

static void
elanpress_capture_touch (FpiDeviceElanPress *self, FpiSsmCompletedCallback done)
{
  elanpress_reset_burst (self);
  self->frames = g_new (guint16, ELANPRESS_BURST_MAX_FRAMES * ELANPRESS_PIXELS);
  self->timestamps = g_new (guint32, ELANPRESS_BURST_MAX_FRAMES);
  fpi_ssm_start (fpi_ssm_new (FP_DEVICE (self), capture_run_state, CAP_NUM_STATES), done);
}

static void
elanpress_finish (FpDevice *dev, FpPrint *enroll_print, GError *error)
{
  FpiDeviceElanPress *self = FPI_DEVICE_ELANPRESS (dev);
  FpiDeviceAction action = fpi_device_get_current_action (dev);
  self->wait_for_finger_off = TRUE;
  self->finger_off_frames = 0;
  elanpress_send_stop (dev);
  elanpress_cleanup (self);
  fpi_device_report_finger_status (dev, FP_FINGER_STATUS_NONE);
  if (action == FPI_DEVICE_ACTION_ENROLL)
    fpi_device_enroll_complete (dev, enroll_print, error);
  else if (action == FPI_DEVICE_ACTION_IDENTIFY)
    fpi_device_identify_complete (dev, error);
  else
    fpi_device_verify_complete (dev, error);
}

static FpPrint *
elanpress_progress_print (FpDevice *dev, const ElanpressEnrollReport *report, const guint8 *grid)
{
  /* This libfprint revision calls the constructor fp_print_new, not fpi_print_new. */
  FpPrint *print = fp_print_new (dev);
  FpImage *img = fp_image_new (80, 48);
  for (guint i = 0; i < ELANPRESS_GRID_SIZE; i++)
    img->data[i] = elanpress_grid_gray (grid[i]);
  /* FpImage is a GObject (not floating); sink then drop the constructor ref. */
  print->image = g_object_ref_sink (img);
  g_object_unref (img);
  fpi_print_set_type (print, FPI_PRINT_RAW);
  g_object_set (print, "fpi-data", elanpress_progress_data (report), NULL);
  return print;
}

static void
elanpress_wait_for_lift (FpiDeviceElanPress *self)
{
  self->wait_for_finger_off = TRUE;
  self->finger_off_frames = 0;
  fpi_device_report_finger_status (FP_DEVICE (self), FP_FINGER_STATUS_PRESENT);
}

/* Accepted progress is PercentComplete; retries reuse this stage unchanged. */
static void
elanpress_report_enroll_progress (FpiDeviceElanPress *self, const ElanpressEnrollReport *report,
                                 const guint8 *grid)
{
  self->enroll_stage = MAX (self->enroll_stage, MAX (1u, elanpress_coverage_percent (report)));
  fpi_device_enroll_progress (FP_DEVICE (self), self->enroll_stage,
                              elanpress_progress_print (FP_DEVICE (self), report, grid), NULL);
}

/* Numerical diagnostics only: no frames, templates or pixel values. */
static void
elanpress_press_summary (FpiDeviceElanPress *self, const char *action, guint stage,
                         int outcome, float score, float novelty, float contact, float clarity)
{
  guint duration_ms = self->num_frames ? (g_get_monotonic_time () - self->t0_us) / 1000 : 0;
  fp_dbg ("press action=%s stage=%u outcome=%d score=%.6f novelty=%.6f contact=%.6f clarity=%.6f frames=%u duration_ms=%u",
          action, stage, outcome, score, novelty, contact, clarity, self->num_frames, duration_ms);
}

/* Verify ABI v2 has no clarity: log only real verification evidence. */
static void
elanpress_verify_summary (FpiDeviceElanPress *self, const ElanpressVerifyReport *report,
                          gboolean matched, gboolean quality_ok)
{
  guint duration_ms = self->num_frames ? (g_get_monotonic_time () - self->t0_us) / 1000 : 0;
  fp_dbg ("press action=verify matched=%d score=%.6f quality_ok=%d overlap_pixels=%u consistent_neighbors=%u best_patch_index=%d contact=%.6f frames=%u duration_ms=%u",
          matched, report->score, quality_ok, report->overlap_pixels,
          report->consistent_neighbors, report->best_patch_index,
          report->contact_fraction, self->num_frames, duration_ms);
}


static void
elanpress_enroll_touch_done (FpiSsm *ssm, FpDevice *dev, GError *error)
{
  FpiDeviceElanPress *self = FPI_DEVICE_ELANPRESS (dev);
  ElanpressEnrollReport report = {0};
  guint8 grid[ELANPRESS_GRID_SIZE];
  (void) ssm;
  elanpress_wait_for_lift (self);
  if (error)
    {
      elanpress_press_summary (self, "enroll", self->enroll_stage, -1, 0, 0, 0, 0);
      if (error->domain != FP_DEVICE_RETRY)
        {
          elanpress_finish (dev, NULL, error);
          return;
        }
      fpi_device_enroll_progress (dev, self->enroll_stage, NULL, error);
    }
  else if (elanpress_enroll_feed_frames (self->enroll_session, self->frames, self->timestamps,
                                         self->num_frames, self->background, &report,
                                         grid, sizeof grid) != ELANPRESS_STATUS_OK)
    {
      elanpress_press_summary (self, "enroll", self->enroll_stage, -2, 0, 0, 0, 0);
      elanpress_finish (dev, NULL, fpi_device_error_new_msg (FP_DEVICE_ERROR_GENERAL, "Rust enrollment rejected burst"));
      return;
    }
  else if (report.outcome == ELANPRESS_ENROLL_OUTCOME_ACCEPTED ||
           report.outcome == ELANPRESS_ENROLL_OUTCOME_COMPLETED)
    {
      elanpress_press_summary (self, "enroll", report.accepted_patches, report.outcome,
                               report.match_score, report.novel_ratio, report.contact_fraction, report.quality_clarity);
      elanpress_report_enroll_progress (self, &report, grid);
      if (fpi_device_action_is_cancelled (dev))
        {
          elanpress_finish (dev, NULL, g_error_new_literal (G_IO_ERROR, G_IO_ERROR_CANCELLED,
                                                          "Enrollment was cancelled"));
          return;
        }
      if (report.outcome == ELANPRESS_ENROLL_OUTCOME_COMPLETED)
        {
          guint8 *blob = NULL;
          uintptr_t len = 0;
          FpPrint *enroll_print = NULL;
          if (elanpress_enroll_export_template (self->enroll_session, &blob, &len) != ELANPRESS_STATUS_OK)
            {
              elanpress_finish (dev, NULL, fpi_device_error_new_msg (FP_DEVICE_ERROR_GENERAL, "Rust template export failed"));
              return;
            }
          fpi_device_get_enroll_data (dev, &enroll_print);
          fpi_print_set_type (enroll_print, FPI_PRINT_RAW);
          g_object_set (enroll_print, "fpi-data", elanpress_pack_template (blob, len), NULL);
          elanpress_buffer_free (blob, len);
          enroll_print = g_object_ref (enroll_print);
          elanpress_finish (dev, g_steal_pointer (&enroll_print), NULL);
          return;
        }
    }
  else
    {
      elanpress_press_summary (self, "enroll", report.accepted_patches, report.outcome,
                               report.match_score, report.novel_ratio, report.contact_fraction, report.quality_clarity);
      g_autofree gchar *message = elanpress_retry_message (&report);
      FpDeviceRetry retry = report.outcome == ELANPRESS_ENROLL_OUTCOME_RETRY_MOVE_FINGER ?
        FP_DEVICE_RETRY_REMOVE_FINGER : FP_DEVICE_RETRY_CENTER_FINGER;
      fpi_device_enroll_progress (dev, self->enroll_stage, NULL,
                                  fpi_device_retry_new_msg (retry, "%s", message));
    }
  elanpress_capture_touch (self, elanpress_enroll_touch_done);
}

static void
elanpress_enroll (FpDevice *dev)
{
  FpiDeviceElanPress *self = FPI_DEVICE_ELANPRESS (dev);
  elanpress_cleanup (self);
  self->calib_attempts = 0;
  self->calib_busy = FALSE;
  self->enroll_stage = self->finger_off_frames = 0;
  self->enroll_session = elanpress_enroll_new (self->frame_width, self->frame_height, 0);
  if (!self->enroll_session)
    {
      fpi_device_enroll_complete (dev, NULL, fpi_device_error_new_msg (FP_DEVICE_ERROR_GENERAL, "Cannot create Rust enrollment session"));
      return;
    }
  elanpress_capture_touch (self, elanpress_enroll_touch_done);
}

static void
elanpress_match_touch_done (FpiSsm *ssm, FpDevice *dev, GError *error)
{
  FpiDeviceElanPress *self = FPI_DEVICE_ELANPRESS (dev);
  gboolean identify = fpi_device_get_current_action (dev) == FPI_DEVICE_ACTION_IDENTIFY;
  gboolean quality_ok = FALSE;
  float best_score = -1;
  ElanpressVerifyReport diagnostic = { .best_patch_index = -1 };
  gint best_index = -1;
  (void) ssm;
  elanpress_wait_for_lift (self);
  if (error && error->domain != FP_DEVICE_RETRY)
    {
      fp_dbg ("press action=verify error=%s frames=%u", error->message, self->num_frames);
      elanpress_finish (dev, NULL, error);
      return;
    }
  if (!error)
    for (guint i = 0; i < self->templates->len; i++)
      {
        ElanpressVerifyReport report = {0};
        if (elanpress_template_verify_frames (g_ptr_array_index (self->templates, i),
                                              self->frames, self->timestamps, self->num_frames,
                                              self->background, 4, &report) != ELANPRESS_STATUS_OK)
          {
            fp_dbg ("press action=verify error=core-rejected frames=%u", self->num_frames);
            elanpress_finish (dev, NULL, fpi_device_error_new_msg (FP_DEVICE_ERROR_GENERAL, "Rust verification rejected burst"));
            return;
          }
        fp_dbg ("candidate %u score=%.6f matched=%d quality_ok=%d overlap_pixels=%u consistent_neighbors=%u best_patch_index=%d",
                i, report.score, report.matched, report.quality_ok, report.overlap_pixels,
                report.consistent_neighbors, report.best_patch_index);
        if (report.score >= diagnostic.score)
          diagnostic = report;
        quality_ok |= report.quality_ok;
        if (report.quality_ok && report.matched && report.score > best_score)
          {
            best_score = report.score;
            best_index = i;
          }
      }
  elanpress_verify_summary (self, &diagnostic, best_index >= 0, quality_ok);
  if (!quality_ok)
    {
      /* verify/identify_report is ONCE per action (result_reported invariant).
       * Internal retries must not report before the final report + complete. */
      if (self->match_retries++ < ELANPRESS_MATCH_MAX_RETRIES)
        {
          g_clear_error (&error);
          elanpress_capture_touch (self, elanpress_match_touch_done);
          return;
        }
      if (!error)
        error = fpi_device_retry_new_msg (FP_DEVICE_RETRY_CENTER_FINGER,
                                          "Press firmer to cover more of the sensor [guidance=center]");
      if (identify)
        fpi_device_identify_report (dev, NULL, NULL, error);
      else
        fpi_device_verify_report (dev, FPI_MATCH_ERROR, NULL, error);
    }
  else if (identify)
    {
      GPtrArray *gallery = NULL;
      fpi_device_get_identify_data (dev, &gallery);
      fpi_device_identify_report (dev, best_index >= 0 ? g_ptr_array_index (gallery, best_index) : NULL,
                                  NULL, NULL);
    }
  else
    fpi_device_verify_report (dev, best_index >= 0 ? FPI_MATCH_SUCCESS : FPI_MATCH_FAIL, NULL, NULL);
  elanpress_finish (dev, NULL, NULL);
}

static void
elanpress_template_destroy (gpointer tpl)
{
  elanpress_template_free (tpl);
}

static void
elanpress_identify_verify (FpDevice *dev)
{
  FpiDeviceElanPress *self = FPI_DEVICE_ELANPRESS (dev);
  gboolean identify = fpi_device_get_current_action (dev) == FPI_DEVICE_ACTION_IDENTIFY;
  GPtrArray *gallery = NULL;
  FpPrint *print = NULL;
  GError *error = NULL;
  elanpress_cleanup (self);
  self->calib_attempts = self->match_retries = self->finger_off_frames = 0;
  self->calib_busy = FALSE;
  self->templates = g_ptr_array_new_with_free_func (elanpress_template_destroy);
  if (identify)
    fpi_device_get_identify_data (dev, &gallery);
  else
    fpi_device_get_verify_data (dev, &print);
  for (guint i = 0; i < (identify ? (gallery ? gallery->len : 0) : 1); i++)
    {
      ElanpressTemplate *tpl = elanpress_load_template (identify ? g_ptr_array_index (gallery, i) : print, &error);
      if (!tpl)
        {
          /* Fail fast: no LED, frame request or stop transfer has been sent. */
          elanpress_cleanup (self);
          if (identify)
            fpi_device_identify_complete (dev, error);
          else
            fpi_device_verify_complete (dev, error);
          return;
        }
      g_ptr_array_add (self->templates, tpl);
    }
  if (!self->templates->len)
    {
      elanpress_cleanup (self);
      fpi_device_identify_report (dev, NULL, NULL, NULL);
      fpi_device_identify_complete (dev, NULL);
      return;
    }
  elanpress_capture_touch (self, elanpress_match_touch_done);
}

/* Open is deliberately limited to ABI validation, dimensions and firmware. */
enum open_states { OPEN_DIM_SEND, OPEN_DIM_READ, OPEN_FW_SEND, OPEN_FW_READ, OPEN_NUM_STATES };

static void
elanpress_open_cb (FpiUsbTransfer *transfer, FpDevice *dev, gpointer user_data, GError *error)
{
  FpiDeviceElanPress *self = FPI_DEVICE_ELANPRESS (dev);
  (void) user_data;
  if (elanpress_transfer_error (transfer, dev, error))
    return;
  if (fpi_ssm_get_cur_state (transfer->ssm) == OPEN_DIM_READ)
    {
      self->frame_height = transfer->buffer[0];
      self->frame_width = transfer->buffer[2];
      if (self->frame_width % 2 && self->frame_height % 2)
        {
          self->frame_width++;
          self->frame_height++;
        }
      if (self->frame_width != ELANPRESS_WIDTH || self->frame_height != ELANPRESS_HEIGHT)
        {
          fpi_ssm_mark_failed (transfer->ssm,
                               fpi_device_error_new_msg (FP_DEVICE_ERROR_NOT_SUPPORTED,
                                                         "Rust core v2 requires 150x52; sensor is %ux%u",
                                                         self->frame_width, self->frame_height));
          return;
        }
    }
  else
    {
      self->fw_version = ((guint16) transfer->buffer[0] << 8) | transfer->buffer[1];
      fp_dbg ("sensor %ux%u fw_version=0x%04x", self->frame_width, self->frame_height, self->fw_version);
    }
  fpi_ssm_next_state (transfer->ssm);
}

static void
open_run_state (FpiSsm *ssm, FpDevice *dev)
{
  switch (fpi_ssm_get_cur_state (ssm))
    {
    case OPEN_DIM_SEND: elanpress_send_cmd (ssm, dev, cmd_dim, fpi_ssm_usb_transfer_cb); break;
    case OPEN_DIM_READ: elanpress_read (ssm, dev, ELANPRESS_EP_CMD_IN, 4, elanpress_open_cb); break;
    case OPEN_FW_SEND: elanpress_send_cmd (ssm, dev, cmd_fw, fpi_ssm_usb_transfer_cb); break;
    case OPEN_FW_READ: elanpress_read (ssm, dev, ELANPRESS_EP_CMD_IN, 2, elanpress_open_cb); break;
    }
}

static void
open_complete (FpiSsm *ssm, FpDevice *dev, GError *error)
{
  FpiDeviceElanPress *self = FPI_DEVICE_ELANPRESS (dev);
  (void) ssm;
  if (error && self->claimed)
    {
      g_usb_device_release_interface (fpi_device_get_usb_device (dev), 0, 0, NULL);
      self->claimed = FALSE;
    }
  fpi_device_open_complete (dev, error);
}

static void
elanpress_open (FpDevice *dev)
{
  FpiDeviceElanPress *self = FPI_DEVICE_ELANPRESS (dev);
  GError *error = NULL;
  if (elanpress_core_api_version () < 2)
    {
      fpi_device_open_complete (dev, fpi_device_error_new_msg (FP_DEVICE_ERROR_GENERAL, "elanpress requires Rust core C ABI v2"));
      return;
    }
  self->wait_for_finger_off = FALSE;
  if (!g_usb_device_claim_interface (fpi_device_get_usb_device (dev), 0, 0, &error))
    {
      fpi_device_open_complete (dev, error);
      return;
    }
  self->claimed = TRUE;
  fpi_ssm_start (fpi_ssm_new (dev, open_run_state, OPEN_NUM_STATES), open_complete);
}

static void
elanpress_close (FpDevice *dev)
{
  FpiDeviceElanPress *self = FPI_DEVICE_ELANPRESS (dev);
  GError *error = NULL;
  elanpress_cleanup (self);
  if (self->claimed)
    g_usb_device_release_interface (fpi_device_get_usb_device (dev), 0, 0, &error);
  self->claimed = FALSE;
  fpi_device_close_complete (dev, error);
}

static void
elanpress_cancel (FpDevice *dev)
{
  /* Pending transfers own their buffers. Callbacks check cancellation BEFORE
   * touching action resources; delayed SSM states do the same. Completion sends stop. */
  elanpress_cleanup (FPI_DEVICE_ELANPRESS (dev));
}

static void
elanpress_finalize (GObject *object)
{
  elanpress_cleanup (FPI_DEVICE_ELANPRESS (object));
  G_OBJECT_CLASS (fpi_device_elanpress_parent_class)->finalize (object);
}

static void
fpi_device_elanpress_init (FpiDeviceElanPress *self)
{
  (void) self;
}

static void
fpi_device_elanpress_class_init (FpiDeviceElanPressClass *klass)
{
  static const FpIdEntry id_table[] = {
    { .vid = 0x04f3, .pid = 0x0c4d },
    { .vid = 0, .pid = 0 }
  };
  FpDeviceClass *dev_class = FP_DEVICE_CLASS (klass);
  G_OBJECT_CLASS (klass)->finalize = elanpress_finalize;
  dev_class->id = "elanpress";
  dev_class->full_name = "ElanTech press-type fingerprint sensor (Rust core v2)";
  dev_class->type = FP_DEVICE_TYPE_USB;
  dev_class->id_table = id_table;
  dev_class->scan_type = FP_SCAN_TYPE_PRESS;
  dev_class->nr_enroll_stages = ELANPRESS_ENROLL_STAGES;
  dev_class->temp_hot_seconds = -1;
  dev_class->open = elanpress_open;
  dev_class->close = elanpress_close;
  dev_class->enroll = elanpress_enroll;
  dev_class->verify = elanpress_identify_verify;
  dev_class->identify = elanpress_identify_verify;
  dev_class->cancel = elanpress_cancel;
  fpi_device_class_auto_initialize_features (dev_class);
}
