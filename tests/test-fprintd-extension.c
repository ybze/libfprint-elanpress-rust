/* SPDX-License-Identifier: GPL-2.0-or-later
 * Compile the patched daemon's actual device.c, not a copy of its parsers.
 * Only hardware/Polkit entry points are replaced. No FpContext, USB discovery,
 * system bus, storage backend, real prints, or private/ access is used.
 */
#define polkit_authority_get_sync test_authority_get_sync
#define polkit_authority_check_authorization_sync test_check_authorization
#define fp_device_get_driver test_driver
#define fp_device_get_name test_name
#define fp_device_get_nr_enroll_stages test_stages
#define fp_device_has_feature test_feature
#define fp_print_new test_print_new
#define fp_device_enroll test_enroll
#include "device.c"

static gboolean authorized = TRUE;
static guint authorization_checks, enroll_calls, load_calls;
static FpEnrollProgress progress_callback;
static gpointer progress_data;
static const char *driver_id = "elanpress";

PolkitAuthority *
test_authority_get_sync (GCancellable *cancellable, GError **error)
{
  return NULL; /* Never obtain a real authority or connect to the system bus. */
}

PolkitAuthorizationResult *
test_check_authorization (PolkitAuthority *authority, PolkitSubject *subject,
                          const gchar *action, PolkitDetails *details,
                          PolkitCheckAuthorizationFlags flags,
                          GCancellable *cancellable, GError **error)
{
  g_assert_cmpstr (action, ==, "net.reactivated.fprint.device.enroll");
  authorization_checks++;
  return polkit_authorization_result_new (authorized, FALSE, NULL);
}

const char *test_driver (FpDevice *device) { return driver_id; }
const char *test_name (FpDevice *device) { return "Synthetic ELAN"; }
gint test_stages (FpDevice *device) { return 100; }
gboolean test_feature (FpDevice *device, FpDeviceFeature feature)
{
  return feature == FP_DEVICE_FEATURE_DUPLICATES_CHECK;
}
FpPrint *test_print_new (FpDevice *device)
{
  return g_object_new (FP_TYPE_PRINT, "driver", "elanpress", "device-id", "synthetic", NULL);
}

void
test_enroll (FpDevice *device, FpPrint *template, GCancellable *cancellable,
             FpEnrollProgress callback, gpointer data, GDestroyNotify destroy,
             GAsyncReadyCallback done, gpointer done_data)
{
  enroll_calls++;
  progress_callback = callback;
  progress_data = data;
  g_object_unref (template);
}

static int
load_synthetic (FpDevice *device, FpFinger finger, const char *username, FpPrint **print)
{
  load_calls++;
  *print = NULL;
  return -ENOENT;
}

fp_storage store = { .print_data_load = load_synthetic };
GQuark fprint_error_quark (void) { return g_quark_from_static_string ("synthetic-fprint-error"); }

/* FpDeviceClass is intentionally private. Inherit its actual runtime size;
 * skip the parent's driver-vfunc checks, since no driver is loaded or probed. */
static void synthetic_constructed (GObject *object) { }
static void
synthetic_class_init (gpointer klass, gpointer data)
{
  G_OBJECT_CLASS (klass)->constructed = synthetic_constructed;
}
static FpDevice *
synthetic_device (void)
{
  static GType type;
  if (!type)
    {
      GTypeQuery query;
      g_type_query (FP_TYPE_DEVICE, &query);
      type = g_type_register_static_simple (FP_TYPE_DEVICE, "SyntheticM5Device",
                                             query.class_size, synthetic_class_init,
                                             query.instance_size, NULL, 0);
    }
  return g_object_new (type, NULL);
}

#define PATH "/net/reactivated/Fprint/Device/0"
typedef struct {
  GTestDBus *bus;
  GDBusConnection *server, *claimant, *observer;
  GDBusObjectManagerServer *manager;
  GDBusObjectSkeleton *object;
  FprintDevice *rdev;
  FpDevice *dev;
  guint claimant_sub, observer_sub;
  guint coverage, retries, standard, observed_extension, observed_standard;
  gint outgoing_extension;
  GVariant *last;
  GString *order;
} Fixture;

static GDBusConnection *
connect_private (GTestDBus *bus)
{
  g_autoptr(GError) error = NULL;
  GDBusConnection *connection = g_dbus_connection_new_for_address_sync (
      g_test_dbus_get_bus_address (bus),
      G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_CLIENT | G_DBUS_CONNECTION_FLAGS_MESSAGE_BUS_CONNECTION,
      NULL, NULL, &error);
  g_assert_no_error (error);
  return connection;
}

static void
received (GDBusConnection *connection, const gchar *sender, const gchar *path,
          const gchar *interface, const gchar *signal, GVariant *parameters, gpointer data)
{
  Fixture *f = data;
  if (g_str_equal (interface, ELANPRESS_ENROLLMENT_IFACE))
    {
      if (connection == f->observer)
        { f->observed_extension++; return; }
      g_clear_pointer (&f->last, g_variant_unref);
      f->last = g_variant_ref (parameters);
      if (g_str_equal (signal, "CoverageChanged"))
        {
          g_assert_true (g_variant_is_of_type (parameters, G_VARIANT_TYPE ("(uyad)")));
          f->coverage++;
          g_string_append_c (f->order, 'C');
        }
      else
        {
          g_assert_cmpstr (signal, ==, "RetryReasonChanged");
          g_assert_true (g_variant_is_of_type (parameters, G_VARIANT_TYPE ("(ys)")));
          f->retries++;
          g_string_append_c (f->order, 'R');
        }
    }
  else if (g_str_equal (signal, "EnrollStatus"))
    {
      if (connection == f->observer)
        f->observed_standard++;
      else
        { f->standard++; g_string_append_c (f->order, 'S'); }
    }
}

static GDBusMessage *
inspect_outgoing (GDBusConnection *connection, GDBusMessage *message,
                  gboolean incoming, gpointer data)
{
  Fixture *f = data;
  if (!incoming && g_dbus_message_get_message_type (message) == G_DBUS_MESSAGE_TYPE_SIGNAL &&
      g_strcmp0 (g_dbus_message_get_interface (message), ELANPRESS_ENROLLMENT_IFACE) == 0)
    {
      g_assert_cmpstr (g_dbus_message_get_destination (message), ==,
                       g_dbus_connection_get_unique_name (f->claimant));
      g_assert_cmpstr (g_dbus_message_get_path (message), ==, PATH);
      g_atomic_int_inc (&f->outgoing_extension);
    }
  return message;
}

/* A round-trip barrier on every connection, then dispatch all queued signals.
 * Avoid timing-only negative assertions on an observer that may not be ready. */
static void
barrier (Fixture *f)
{
  GDBusConnection *connections[] = { f->server, f->claimant, f->observer };
  for (guint i = 0; i < G_N_ELEMENTS (connections); i++)
    {
      g_autoptr(GError) error = NULL;
      g_autoptr(GVariant) reply = g_dbus_connection_call_sync (
          connections[i], "org.freedesktop.DBus", "/org/freedesktop/DBus",
          "org.freedesktop.DBus", "ListNames", NULL, NULL,
          G_DBUS_CALL_FLAGS_NONE, 3000, NULL, &error);
      g_assert_no_error (error);
      g_assert_nonnull (reply);
    }
  gint64 deadline = g_get_monotonic_time () + 30000;
  do {
    while (g_main_context_iteration (NULL, FALSE));
    g_usleep (1000);
  } while (g_get_monotonic_time () < deadline);
  g_assert_cmpuint (f->observed_extension, ==, 0);
}

static void
set_claimant (Fixture *f, const char *sender)
{
  FprintDevicePrivate *priv = fprint_device_get_instance_private (f->rdev);
  g_autoptr(SessionData) session = session_data_set_new (
      priv, sender ? g_strdup (sender) : NULL, sender ? g_strdup ("synthetic") : NULL);
}

static void
setup (Fixture *f, gconstpointer data)
{
  driver_id = data ? data : "elanpress";
  authorized = TRUE;
  authorization_checks = enroll_calls = load_calls = 0;
  progress_callback = NULL;
  progress_data = NULL;
  f->order = g_string_new (NULL);
  f->bus = g_test_dbus_new (G_TEST_DBUS_NONE);
  g_test_dbus_up (f->bus);
  f->server = connect_private (f->bus);
  g_autoptr(GError) name_error = NULL;
  g_autoptr(GVariant) name_reply = g_dbus_connection_call_sync (
      f->server, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus",
      "RequestName", g_variant_new ("(su)", FPRINT_SERVICE_NAME, 0u), NULL,
      G_DBUS_CALL_FLAGS_NONE, 3000, NULL, &name_error);
  g_assert_no_error (name_error);
  guint name_result;
  g_variant_get (name_reply, "(u)", &name_result);
  g_assert_cmpuint (name_result, ==, 1);
  f->claimant = connect_private (f->bus);
  f->observer = connect_private (f->bus);
  f->dev = synthetic_device ();
  f->rdev = fprint_device_new (f->dev);
  f->object = G_DBUS_OBJECT_SKELETON (fprint_dbus_object_skeleton_new (PATH));
  fprint_dbus_object_skeleton_set_device (FPRINT_DBUS_OBJECT_SKELETON (f->object),
                                         FPRINT_DBUS_DEVICE (f->rdev));
  /* Same helper and ownership/export path used by manager.c. */
  fprint_device_add_enrollment_interface (f->rdev, f->object);
  f->manager = g_dbus_object_manager_server_new ("/net/reactivated/Fprint");
  g_dbus_object_manager_server_export (f->manager, f->object);
  g_dbus_object_manager_server_set_connection (f->manager, f->server);
  g_dbus_connection_add_filter (f->server, inspect_outgoing, f, NULL);
  const char *sender = g_dbus_connection_get_unique_name (f->server);
  f->claimant_sub = g_dbus_connection_signal_subscribe (f->claimant, sender, NULL, NULL,
      PATH, NULL, G_DBUS_SIGNAL_FLAGS_NONE, received, f, NULL);
  f->observer_sub = g_dbus_connection_signal_subscribe (f->observer, sender, NULL, NULL,
      PATH, NULL, G_DBUS_SIGNAL_FLAGS_NONE, received, f, NULL);
  set_claimant (f, g_dbus_connection_get_unique_name (f->claimant));
  barrier (f);
}

static void
teardown (Fixture *f, gconstpointer data)
{
  FprintDevicePrivate *priv = fprint_device_get_instance_private (f->rdev);
  priv->current_action = ACTION_NONE;
  g_clear_object (&priv->current_cancellable);
  g_clear_object (&priv->current_cancel_invocation);
  set_claimant (f, NULL);
  g_dbus_object_manager_server_set_connection (f->manager, NULL);
  g_clear_object (&f->manager);
  g_clear_object (&f->object);
  g_clear_object (&f->rdev);
  g_clear_object (&f->dev);
  g_clear_pointer (&f->last, g_variant_unref);
  g_string_free (f->order, TRUE);
  g_dbus_connection_signal_unsubscribe (f->claimant, f->claimant_sub);
  g_dbus_connection_signal_unsubscribe (f->observer, f->observer_sub);
  GDBusConnection **connections[] = { &f->server, &f->claimant, &f->observer };
  for (guint i = 0; i < G_N_ELEMENTS (connections); i++)
    {
      g_dbus_connection_close_sync (*connections[i], NULL, NULL);
      g_clear_object (connections[i]);
    }
  g_test_dbus_down (f->bus);
  g_clear_object (&f->bus);
}

typedef struct { gboolean done; GVariant *reply; GError *error; } Reply;
static void
called (GObject *source, GAsyncResult *result, gpointer data)
{
  Reply *r = data;
  r->reply = g_dbus_connection_call_finish (G_DBUS_CONNECTION (source), result, &r->error);
  r->done = TRUE;
}

static GVariant *
call (Fixture *f, GDBusConnection *client, const char *interface,
      const char *method, GVariant *parameters, gboolean succeeds)
{
  Reply r = { 0 };
  g_dbus_connection_call (client, g_dbus_connection_get_unique_name (f->server), PATH,
      interface, method, parameters, NULL, G_DBUS_CALL_FLAGS_NONE, 3000, NULL, called, &r);
  while (!r.done) g_main_context_iteration (NULL, TRUE);
  if (succeeds) { g_assert_no_error (r.error); g_assert_nonnull (r.reply); }
  else { g_assert_nonnull (r.error); g_assert_null (r.reply); }
  g_clear_error (&r.error);
  return r.reply;
}

static void
start (Fixture *f)
{
  g_test_expect_message (G_LOG_DOMAIN, G_LOG_LEVEL_WARNING, "*does not support duplicate identification*");
  g_autoptr(GVariant) reply = call (f, f->claimant, "net.reactivated.Fprint.Device",
      "EnrollStart", g_variant_new ("(s)", "right-index-finger"), TRUE);
  g_test_assert_expected_messages ();
  g_assert_cmpuint (authorization_checks, ==, 1);
  g_assert_cmpuint (enroll_calls, ==, 1);
  g_assert_cmpuint (load_calls, ==, 1);
  g_assert_nonnull (progress_callback);
}

static GVariant *
progress_variant (guint outcome, guint accepted, guint target, guchar guidance,
                  double pose, const double sectors[9])
{
  return g_variant_new ("(uuuyddd(ddddddddd))", outcome, accepted, target, guidance,
      pose, 0.0, 0.0, sectors[0], sectors[1], sectors[2], sectors[3], sectors[4],
      sectors[5], sectors[6], sectors[7], sectors[8]);
}

static void
feed (Fixture *f, gint stage, GVariant *variant, GError *error)
{
  g_autoptr(FpPrint) print = NULL;
  if (variant)
    { print = test_print_new (f->dev); g_object_set (print, "fpi-data", variant, NULL); }
  /* Callback registered by the real, D-Bus-authorized EnrollStart path. */
  if (progress_callback && progress_data == f->rdev)
    progress_callback (f->dev, stage, print, progress_data, error);
  else
    enroll_progress_cb (f->dev, stage, print, f->rdev, error);
  barrier (f);
}

static const double fills[9] = { 0.0, 0.125, 0.25, 0.375, 0.5, 0.625, 0.75, 0.875, 1.0 };

static void
check_introspection (Fixture *f, gconstpointer data)
{
  g_autoptr(GVariant) reply = call (f, f->observer, "org.freedesktop.DBus.Introspectable",
      "Introspect", NULL, TRUE);
  const char *xml;
  g_variant_get (reply, "(&s)", &xml);
  g_autoptr(GDBusNodeInfo) node = g_dbus_node_info_new_for_xml (xml, NULL);
  GDBusInterfaceInfo *extension = g_dbus_node_info_lookup_interface (node, ELANPRESS_ENROLLMENT_IFACE);
  g_assert_nonnull (g_dbus_node_info_lookup_interface (node, "net.reactivated.Fprint.Device"));
  if (g_str_equal (driver_id, "elanpress"))
    {
      g_assert_nonnull (extension);
      g_assert_true (!extension->methods || !extension->methods[0]);
      g_assert_true (!extension->properties || !extension->properties[0]);
      g_assert_cmpstr (extension->signals[0]->name, ==, "CoverageChanged");
      g_assert_cmpstr (extension->signals[0]->args[0]->signature, ==, "u");
      g_assert_cmpstr (extension->signals[0]->args[1]->signature, ==, "y");
      g_assert_cmpstr (extension->signals[0]->args[2]->signature, ==, "ad");
      g_assert_cmpstr (extension->signals[1]->name, ==, "RetryReasonChanged");
      g_assert_cmpstr (extension->signals[1]->args[0]->signature, ==, "y");
      g_assert_cmpstr (extension->signals[1]->args[1]->signature, ==, "s");
      g_assert_null (extension->signals[2]);
      g_autoptr(GVariant) bad = call (f, f->observer, ELANPRESS_ENROLLMENT_IFACE,
          "EnrollStart", g_variant_new ("(s)", "right-index-finger"), FALSE);
    }
  else g_assert_null (extension);
}

static void
check_unicast_and_final (Fixture *f, gconstpointer data)
{
  start (f);
  for (guint guidance = 0; guidance <= 9; guidance++)
    feed (f, guidance + 1, progress_variant (0, guidance + 1, 0, guidance, 1.0, fills), NULL);
  g_assert_cmpuint (f->coverage, ==, 10);
  g_assert_cmpuint (f->standard, ==, 10);
  g_assert_cmpuint (f->observed_standard, ==, 10); /* Observer subscription really works. */
  g_assert_cmpstr (f->order->str, ==, "CSCSCSCSCSCSCSCSCSCS");
  g_string_truncate (f->order, 0);
  feed (f, 100, progress_variant (1, 24, 0, 9, 1.0, fills), NULL);
  g_assert_cmpstr (f->order->str, ==, "C"); /* Last progress survives upstream filter. */
  guint accepted;
  guchar guidance;
  g_autoptr(GVariant) sectors = NULL;
  g_variant_get (f->last, "(uy@ad)", &accepted, &guidance, &sectors);
  g_assert_cmpuint (accepted, ==, 24);
  g_assert_cmpuint (guidance, ==, 9);
  g_assert_cmpuint (g_variant_n_children (sectors), ==, 9);
  for (guint i = 0; i < 9; i++)
    { double value; g_variant_get_child (sectors, i, "d", &value); g_assert_cmpfloat (value, ==, fills[i]); }
  g_assert_cmpint (g_atomic_int_get (&f->outgoing_extension), ==, 11);
}

static void
check_invalid_coverage (Fixture *f, gconstpointer data)
{
  start (f);
  feed (f, 1, NULL, NULL);
  feed (f, 1, g_variant_new_string ("synthetic-not-a-template"), NULL);
  feed (f, 1, g_variant_new ("(uuuyddd(ad))", 0u, 1u, 0u, 0, 0.0, 0.0, 0.0,
      NULL), NULL);
  guint bad_accepted[] = { 0, 25, G_MAXUINT32 };
  for (guint i = 0; i < G_N_ELEMENTS (bad_accepted); i++)
    feed (f, 1, progress_variant (0, bad_accepted[i], 0, 0, 0, fills), NULL);
  feed (f, 1, progress_variant (2, 1, 0, 0, 0, fills), NULL);
  feed (f, 1, progress_variant (G_MAXUINT32, 1, 0, 0, 0, fills), NULL);
  feed (f, 1, progress_variant (0, 1, 1, 0, 0, fills), NULL);
  feed (f, 1, progress_variant (0, 1, 0, 10, 0, fills), NULL);
  feed (f, 1, progress_variant (0, 1, 0, 255, 0, fills), NULL);
  feed (f, 1, progress_variant (0, 1, 0, 0, NAN, fills), NULL);
  double invalid[] = { NAN, INFINITY, -INFINITY, -0.00001, 1.00001 };
  for (guint i = 0; i < 9; i++)
    for (guint j = 0; j < G_N_ELEMENTS (invalid); j++)
      {
        double sectors[9]; memcpy (sectors, fills, sizeof sectors); sectors[i] = invalid[j];
        feed (f, 1, progress_variant (0, 1, 0, 0, 0, sectors), NULL);
      }
  g_assert_cmpuint (f->coverage, ==, 0);
  g_assert_cmpint (g_atomic_int_get (&f->outgoing_extension), ==, 0);
  g_assert_cmpuint (f->standard, >, 50); /* Standard behavior unchanged for malformed telemetry. */
}

static void
check_retries (Fixture *f, gconstpointer data)
{
  static const char * const directions[] = {
    "center", "up", "up-right", "right", "down-right", "down", "down-left", "left", "up-left", "complete"
  };
  static const char * const reasons[] = { "duplicate", "low-contact", "too-short", "blurry", "no-overlap", "other" };
  start (f);
  for (guint i = 0; i < G_N_ELEMENTS (directions); i++)
    for (guint j = 0; j < G_N_ELEMENTS (reasons); j++)
      {
        g_autoptr(GError) error = g_error_new (FP_DEVICE_RETRY, FP_DEVICE_RETRY_GENERAL,
            "sensitive-prefix-not-exported [guidance=%s reason=%s]", directions[i], reasons[j]);
        g_string_truncate (f->order, 0);
        feed (f, 1, NULL, error);
        g_assert_cmpstr (f->order->str, ==, "RS");
        guchar guidance; const char *reason;
        g_variant_get (f->last, "(y&s)", &guidance, &reason);
        g_assert_cmpuint (guidance, ==, i);
        g_assert_cmpstr (reason, ==, reasons[j]);
      }
  const char *bad[] = {
    "raw secret", "[guidance=center reason=duplicate]", "x [guidance=unknown reason=duplicate]",
    "x [guidance=center reason=unknown]", "x [guidance=center reason=duplicate] extra",
    "x [guidance=center reason=duplicate]\n", "x [guidance=center  reason=duplicate]",
    "x [guidance=center reason=duplicate", "x [reason=duplicate guidance=center]"
  };
  for (guint i = 0; i < G_N_ELEMENTS (bad); i++)
    { g_autoptr(GError) error = g_error_new_literal (FP_DEVICE_RETRY, FP_DEVICE_RETRY_GENERAL, bad[i]); feed (f, 1, NULL, error); }
  g_autoptr(GError) non_retry = g_error_new_literal (G_IO_ERROR, G_IO_ERROR_CANCELLED,
      "x [guidance=center reason=duplicate]");
  feed (f, 1, NULL, non_retry);
  g_assert_cmpuint (f->retries, ==, 60);
}

static void
check_gates (Fixture *f, gconstpointer data)
{
  /* Real method dispatch must reject both unauthorized enrollment and a
   * non-claimant, without ever calling the hardware enrollment entry point. */
  authorized = FALSE;
  g_test_expect_message (G_LOG_DOMAIN, G_LOG_LEVEL_WARNING, "*Authorization denied*");
  g_autoptr(GVariant) denied = call (f, f->claimant, "net.reactivated.Fprint.Device",
      "EnrollStart", g_variant_new ("(s)", "right-index-finger"), FALSE);
  g_test_assert_expected_messages ();
  feed (f, 100, progress_variant (0, 1, 0, 0, 0, fills), NULL);
  g_assert_cmpuint (enroll_calls, ==, 0);
  authorized = TRUE;
  g_test_expect_message (G_LOG_DOMAIN, G_LOG_LEVEL_WARNING, "*Authorization denied*");
  g_autoptr(GVariant) wrong = call (f, f->observer, "net.reactivated.Fprint.Device",
      "EnrollStart", g_variant_new ("(s)", "right-index-finger"), FALSE);
  g_test_assert_expected_messages ();
  authorization_checks = 0;
  start (f);
  FprintDevicePrivate *priv = fprint_device_get_instance_private (f->rdev);
  set_claimant (f, NULL);
  feed (f, 100, progress_variant (0, 1, 0, 0, 0, fills), NULL);
  set_claimant (f, "net.reactivated.NotAUniqueName");
  feed (f, 100, progress_variant (0, 1, 0, 0, 0, fills), NULL);
  set_claimant (f, g_dbus_connection_get_unique_name (f->claimant));
  g_autoptr(SessionData) session = session_data_get (priv);
  session->invocation = (GDBusMethodInvocation *) g_object_ref (f->claimant); /* Busy-claim marker only. */
  feed (f, 100, progress_variant (0, 1, 0, 0, 0, fills), NULL);
  g_clear_object (&session->invocation);
  FprintDeviceAction actions[] = { ACTION_NONE, ACTION_VERIFY, ACTION_IDENTIFY, ACTION_OPEN, ACTION_CLOSE, ACTION_DELETE };
  for (guint i = 0; i < G_N_ELEMENTS (actions); i++)
    { priv->current_action = actions[i]; feed (f, 100, progress_variant (0, 1, 0, 0, 0, fills), NULL); }
  priv->current_action = ACTION_ENROLL;
  g_clear_object (&priv->current_cancellable);
  feed (f, 100, progress_variant (0, 1, 0, 0, 0, fills), NULL);
  priv->current_cancellable = g_cancellable_new ();
  stoppable_action_stop (f->rdev, NULL); /* Actual cancellation implementation. */
  feed (f, 100, progress_variant (1, 24, 0, 9, 0, fills), NULL);
  g_autoptr(GError) retry = g_error_new_literal (FP_DEVICE_RETRY, FP_DEVICE_RETRY_GENERAL,
      "x [guidance=center reason=duplicate]");
  feed (f, 1, NULL, retry);
  g_assert_cmpint (g_atomic_int_get (&f->outgoing_extension), ==, 0);
}

static void
check_dbus_stop (Fixture *f, gconstpointer data)
{
  start (f);
  FprintDevicePrivate *priv = fprint_device_get_instance_private (f->rdev);
  Reply r = { 0 };
  g_dbus_connection_call (f->claimant, FPRINT_SERVICE_NAME, PATH,
      "net.reactivated.Fprint.Device", "EnrollStop", NULL, NULL,
      G_DBUS_CALL_FLAGS_NONE, 3000, NULL, called, &r);
  while (!g_cancellable_is_cancelled (priv->current_cancellable) && !r.done)
    g_main_context_iteration (NULL, TRUE);
  g_assert_false (r.done);
  g_assert_nonnull (priv->current_cancel_invocation);
  feed (f, 100, progress_variant (1, 24, 0, 9, 0, fills), NULL);
  g_autoptr(GError) retry = g_error_new_literal (FP_DEVICE_RETRY, FP_DEVICE_RETRY_GENERAL,
      "x [guidance=up reason=duplicate]");
  feed (f, 1, NULL, retry);
  g_assert_cmpint (g_atomic_int_get (&f->outgoing_extension), ==, 0);
  /* Same completion path reached by the hardware callback after cancellation. */
  stoppable_action_completed (f->rdev);
  while (!r.done) g_main_context_iteration (NULL, TRUE);
  g_assert_no_error (r.error);
  g_assert_nonnull (r.reply);
  g_variant_unref (r.reply);
  g_assert_cmpint (priv->current_action, ==, ACTION_NONE);
  g_assert_null (priv->current_cancellable);
  feed (f, 100, progress_variant (1, 24, 0, 9, 0, fills), NULL);
  g_assert_cmpint (g_atomic_int_get (&f->outgoing_extension), ==, 0);
}


static void
check_lifecycle (Fixture *f, gconstpointer data)
{
  start (f);
  g_assert_true (g_dbus_object_manager_server_unexport (f->manager, PATH));
  feed (f, 100, progress_variant (0, 1, 0, 0, 0, fills), NULL);
  g_assert_cmpuint (f->coverage, ==, 0);
  g_autoptr(GVariant) absent = call (f, f->observer, "org.freedesktop.DBus.Introspectable",
      "Introspect", NULL, TRUE);
  const char *xml; g_variant_get (absent, "(&s)", &xml);
  g_assert_null (strstr (xml, ELANPRESS_ENROLLMENT_IFACE));
  g_dbus_object_manager_server_export (f->manager, f->object);
  feed (f, 100, progress_variant (0, 1, 0, 0, 0, fills), NULL);
  g_assert_cmpuint (f->coverage, ==, 1);
  g_dbus_object_skeleton_remove_interface_by_name (f->object, ELANPRESS_ENROLLMENT_IFACE);
  feed (f, 100, progress_variant (0, 1, 0, 0, 0, fills), NULL);
  g_assert_cmpuint (f->coverage, ==, 1);
}

static void
check_other_driver (Fixture *f, gconstpointer data)
{
  check_introspection (f, data);
  start (f);
  feed (f, 1, progress_variant (0, 1, 0, 0, 0, fills), NULL);
  g_assert_cmpuint (f->standard, ==, 1);
  g_assert_cmpint (g_atomic_int_get (&f->outgoing_extension), ==, 0);
}

int
main (int argc, char **argv)
{
  g_test_init (&argc, &argv, NULL);
  /* A defensive tripwire: even accidental G_BUS_TYPE_SYSTEM use cannot reach
   * the host bus; this address never names a running socket. */
  g_setenv ("DBUS_SYSTEM_BUS_ADDRESS", "unix:path=/nonexistent/m5-no-system-bus", TRUE);
  g_test_add ("/extension/introspection", Fixture, NULL, setup, check_introspection, teardown);
  g_test_add ("/extension/unicast-final-order", Fixture, NULL, setup, check_unicast_and_final, teardown);
  g_test_add ("/extension/invalid-coverage", Fixture, NULL, setup, check_invalid_coverage, teardown);
  g_test_add ("/extension/strict-retries", Fixture, NULL, setup, check_retries, teardown);
  g_test_add ("/extension/authorization-session-cancel", Fixture, NULL, setup, check_gates, teardown);
  g_test_add ("/extension/dbus-stop-late-progress", Fixture, NULL, setup, check_dbus_stop, teardown);
  g_test_add ("/extension/export-remove-lifecycle", Fixture, NULL, setup, check_lifecycle, teardown);
  g_test_add ("/extension/other-driver", Fixture, "elan", setup, check_other_driver, teardown);
  return g_test_run ();
}
