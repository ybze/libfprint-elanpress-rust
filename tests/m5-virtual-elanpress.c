/* SPDX-License-Identifier: LGPL-2.1-or-later
 * M5 ISOLATED TEST ONLY. Copy over libfprint/drivers/elanpress.c and place
 * driver/elanpress/elanpress.c beside it as elanpress-real.c (plus its headers).
 * Enumerated only with M5_VIRTUAL_ELANPRESS=1; no socket, USB or input files.
 * The production SSM, finger-status, coverage, retries, template serialization
 * and Rust matching are unchanged. Only device setup and wire I/O are replaced.
 * Synthetic disconnected ridge fields follow test-libfprint-driver.c's geometry
 * fixture: this tests plumbing/coverage, NOT biometric identity or security.
 * Enrollment starts with one deliberately flat press, then ridge fields 0,1,...
 * Verification replays field 0 or presents a new field for a negative check.
 * Build ONLY into an isolated libfprint with USB discovery disabled separately.
 */
#include <math.h>
#include "drivers_api.h"

static void m5_submit (FpiUsbTransfer *, guint, GCancellable *, FpiUsbTransferCallback, gpointer);
static gboolean m5_submit_sync (FpiUsbTransfer *, guint, GError **);
static void m5_class_setup (FpDeviceClass *);

#define fpi_usb_transfer_submit m5_submit
#define fpi_usb_transfer_submit_sync m5_submit_sync
#define fpi_device_class_auto_initialize_features m5_class_setup
/* Defense in depth: even the unused production open/close cannot reach USB. */
#define fpi_device_get_usb_device(dev) NULL
#define g_usb_device_claim_interface(dev, iface, flags, error) FALSE
#define g_usb_device_release_interface(dev, iface, flags, error) ((void) 0)
#include "elanpress-real.c"
#undef fpi_usb_transfer_submit
#undef fpi_usb_transfer_submit_sync
#undef fpi_device_class_auto_initialize_features
#undef fpi_device_get_usb_device
#undef g_usb_device_claim_interface
#undef g_usb_device_release_interface

typedef struct {
  guint press;
  gboolean active;
} M5Sequence;

typedef struct {
  FpiUsbTransfer *transfer;
  GCancellable *cancel;
  FpiUsbTransferCallback callback;
  gpointer data;
} M5Pending;

static GQuark
m5_sequence_key (void)
{
  return g_quark_from_static_string ("m5-synthetic-sequence");
}

static void
m5_reset (FpDevice *dev)
{
  M5Sequence *seq = g_new0 (M5Sequence, 1);
  seq->press = G_MAXUINT;
  g_object_set_qdata_full (G_OBJECT (dev), m5_sequence_key (), seq, g_free);
}

static void
m5_open (FpDevice *dev)
{
  FpiDeviceElanPress *self = FPI_DEVICE_ELANPRESS (dev);
  if (g_strcmp0 (g_getenv ("M5_VIRTUAL_ELANPRESS"), "1") != 0 ||
      elanpress_core_api_version () < 2)
    {
      fpi_device_open_complete (dev, fpi_device_error_new_msg (
        FP_DEVICE_ERROR_NOT_SUPPORTED, "M5 synthetic fixture requires M5_VIRTUAL_ELANPRESS=1 and Rust ABI v2"));
      return;
    }
  self->frame_width = ELANPRESS_WIDTH;
  self->frame_height = ELANPRESS_HEIGHT;
  self->fw_version = 0x0187;
  self->wait_for_finger_off = FALSE;
  m5_reset (dev);
  fpi_device_open_complete (dev, NULL);
}

static void
m5_close (FpDevice *dev)
{
  elanpress_cleanup (FPI_DEVICE_ELANPRESS (dev));
  fpi_device_close_complete (dev, NULL);
}

static void
m5_enroll (FpDevice *dev)
{
  m5_reset (dev);
  elanpress_enroll (dev);
}

static void
m5_match (FpDevice *dev)
{
  m5_reset (dev);
  elanpress_identify_verify (dev);
}

static void
m5_class_setup (FpDeviceClass *klass)
{
  static const FpIdEntry ids[] = {
    { .virtual_envvar = "M5_VIRTUAL_ELANPRESS" },
    { .virtual_envvar = NULL }
  };
  klass->id = "elanpress";
  klass->full_name = "M5 synthetic ELAN press (isolated test only)";
  klass->type = FP_DEVICE_TYPE_VIRTUAL;
  klass->id_table = ids;
  klass->open = m5_open;
  klass->close = m5_close;
  klass->enroll = m5_enroll;
  klass->verify = m5_match;
  klass->identify = m5_match;
  fpi_device_class_auto_initialize_features (klass);
}

/* Exact inverse of Rust rotate_column_major_le16; all values are 14-bit. */
static void
m5_frame (FpiUsbTransfer *t, gboolean touched, gboolean flat, guint press)
{
  const char *probe = g_getenv ("M5_NEGATIVE_PROBE");
  gboolean different = g_strcmp0 (probe, "waves") == 0;
  if (g_strcmp0 (probe, "field35") == 0)
    press = 35; /* Same formula, unseen parameters: matcher stress case. */
  double a = press * 1.13, sn = sin (a), cs = cos (a);
  for (guint y = 0; y < ELANPRESS_HEIGHT; y++)
    for (guint x = 0; x < ELANPRESS_WIDTH; x++)
      {
        guint16 value = 0;
        if (touched)
          {
            double xx = x - 74.5, yy = y - 25.5;
            double u = cs * xx + sn * yy, v = -sn * xx + cs * yy;
            double phase = u / (6. + .17 * press) + .0017 * v * v + .0008 * u * v;
            value = flat ? 6000 : (guint16) lround (6000 + 500 * sin (2 * G_PI * phase)
              + 110 * sin (u * 1.4 + v * .7) * cos (u * .04 + v * .12));
            if (different)
              {
                double wave = yy / 9. + .55 * sin (xx * .093) + .2 * sin (.13 * xx + .12 * yy);
                value = (guint16) lround (6000 + 500 * sin (2 * G_PI * wave)
                                         + 110 * cos (.77 * xx - .37 * yy));
              }
          }
        guint i = 2 * (y + x * ELANPRESS_HEIGHT);
        t->buffer[i] = value & 0xff;
        t->buffer[i + 1] = value >> 8;
      }
}

static gboolean
m5_deliver (gpointer data)
{
  M5Pending *p = data;
  FpiUsbTransfer *t = p->transfer;
  FpDevice *dev = t->device;
  FpiDeviceElanPress *self = FPI_DEVICE_ELANPRESS (dev);
  M5Sequence *seq = g_object_get_qdata (G_OBJECT (dev), m5_sequence_key ());
  GError *error = NULL;
  int state = fpi_ssm_get_cur_state (t->ssm);
  gboolean enrolling = fpi_device_get_current_action (dev) == FPI_DEVICE_ACTION_ENROLL;

  if (p->cancel && g_cancellable_is_cancelled (p->cancel))
    error = g_error_new_literal (G_IO_ERROR, G_IO_ERROR_CANCELLED, "M5 capture cancelled");
  else
    {
      t->actual_length = t->length;
      if (t->endpoint == ELANPRESS_EP_CMD_IN)
        {
          memset (t->buffer, 0, t->length);
          /* Pre-LED background and calibration mean both zero: no calibration. */
          if (state == CAP_CAL_READ)
            t->buffer[0] = 3;
        }
      else if (t->endpoint == ELANPRESS_EP_IMG_IN)
        {
          gboolean touched = state == CAP_POLL_READ && !self->wait_for_finger_off;
          if (self->wait_for_finger_off)
            seq->active = FALSE;
          if (touched && !seq->active)
            {
              seq->active = TRUE;
              seq->press++;
            }
          /* Bound broken enrollments instead of running an endless script. */
          if (touched && enrolling && seq->press > 80)
            error = fpi_device_error_new_msg (FP_DEVICE_ERROR_GENERAL, "M5 synthetic enrollment exceeded 80 presses");
          else
            m5_frame (t, touched, enrolling && seq->press == 0,
                      enrolling && touched && seq->press > 0 ? seq->press - 1 : 0);
        }
    }
  p->callback (t, dev, p->data, error);
  fpi_usb_transfer_unref (t);
  g_clear_object (&p->cancel);
  g_object_unref (dev);
  g_free (p);
  return G_SOURCE_REMOVE;
}

static void
m5_submit (FpiUsbTransfer *t, guint timeout, GCancellable *cancel,
           FpiUsbTransferCallback callback, gpointer data)
{
  M5Pending *p = g_new0 (M5Pending, 1);
  (void) timeout;
  p->transfer = t; /* submit consumes the production transfer reference */
  p->cancel = cancel ? g_object_ref (cancel) : NULL;
  p->callback = callback;
  p->data = data;
  g_object_ref (t->device);
  /* Real monotonic time/timestamps, no clock or status/report interception. */
  g_timeout_add_full (G_PRIORITY_DEFAULT, 3, m5_deliver, p, NULL);
}

static gboolean
m5_submit_sync (FpiUsbTransfer *t, guint timeout, GError **error)
{
  (void) timeout;
  (void) error;
  /* Production stop is the only synchronous command. Never touch USB. */
  g_assert_cmpuint (t->endpoint, ==, ELANPRESS_EP_CMD_OUT);
  g_assert_cmpmem (t->buffer, t->length, cmd_stop, sizeof cmd_stop);
  t->actual_length = t->length;
  return TRUE;
}
