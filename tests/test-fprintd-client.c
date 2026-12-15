/* SPDX-License-Identifier: LGPL-2.1-or-later */
#include "fprintd_client.h"
#include <math.h>
#include <string.h>

#define SERVICE "net.reactivated.Fprint"
#define MANAGER "/net/reactivated/Fprint/Manager"
#define PATH "/net/reactivated/Fprint/Device/1"
#define OTHER "/net/reactivated/Fprint/Device/0"
#define DEVICE "net.reactivated.Fprint.Device"
#define EXT "io.github.ybze.Elanpress.Enrollment1"
#define PROPS "org.freedesktop.DBus.Properties"
#define OBJECT_MANAGER "org.freedesktop.DBus.ObjectManager"
#define OBJECT_ROOT "/net/reactivated/Fprint"
#define BUS "org.freedesktop.DBus"
#define BUS_PATH "/org/freedesktop/DBus"

static GTestDBus *test_bus;
static const char xml[] =
  "<node><interface name='net.reactivated.Fprint.Manager'>"
  "<method name='GetDevices'><arg type='ao' direction='out'/></method>"
  "</interface><interface name='" DEVICE "'>"
  "<method name='Claim'><arg type='s' direction='in'/></method>"
  "<method name='Release'/>"
  "<method name='ListEnrolledFingers'><arg type='s' direction='in'/><arg type='as' direction='out'/></method>"
  "<method name='EnrollStart'><arg type='s' direction='in'/></method>"
  "<method name='VerifyStart'><arg type='s' direction='in'/></method>"
  "<method name='EnrollStop'/><method name='VerifyStop'/>"
  "<signal name='EnrollStatus'><arg type='s'/><arg type='b'/></signal>"
  "<signal name='VerifyStatus'><arg type='s'/><arg type='b'/></signal>"
  "</interface><interface name='" EXT "'>"
  "<signal name='CoverageChanged'><arg type='u'/><arg type='y'/><arg type='ad'/></signal>"
  "<signal name='RetryReasonChanged'><arg type='y'/><arg type='s'/></signal>"
  "</interface></node>";
typedef struct {
  GDBusConnection *bus, *rogue;
  GDBusNodeInfo *node;
  FprintdClient *client;
  GPtrArray *calls, *events, *values;
  GHashTable *senders;
  guint registrations[4], watcher, departed, terminals, starts;
  gboolean enrolled, no_extension, hold_claim, hold_start, restart, free_terminal;
  gboolean cancel_event, free_event, verify;
  const char *hold_method;
  const char *error_method, *error_name, *auto_status;
  GDBusMethodInvocation *held;
  char *terminal, *message, *last_finger;
} Fixture;

static GDBusConnection *connect_private (void)
{
  g_autoptr(GError) error = NULL;
  GDBusConnection *bus = g_dbus_connection_new_for_address_sync (
      g_test_dbus_get_bus_address (test_bus),
      G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_CLIENT | G_DBUS_CONNECTION_FLAGS_MESSAGE_BUS_CONNECTION,
      NULL, NULL, &error);
  g_assert_no_error (error);
  g_dbus_connection_set_exit_on_close (bus, FALSE);
  return bus;
}
static void bus_method (Fixture *f, const char *method, GVariant *args)
{
  g_autoptr(GError) error = NULL;
  g_autoptr(GVariant) reply = g_dbus_connection_call_sync (f->bus, BUS, BUS_PATH,
      BUS, method, args, NULL, G_DBUS_CALL_FLAGS_NONE, 2000, NULL, &error);
  g_assert_no_error (error);
  g_assert_nonnull (reply);
}
static void send_signal (GDBusConnection *bus, const char *path,
                         const char *interface, const char *name, GVariant *args)
{
  g_autoptr(GError) error = NULL;
  g_assert_true (g_dbus_connection_emit_signal (bus, NULL, path, interface, name, args, &error));
  g_assert_no_error (error);
}
static void status (Fixture *f, const char *text, gboolean done)
{
  send_signal (f->bus, PATH, DEVICE, f->verify ? "VerifyStatus" : "EnrollStatus",
               g_variant_new ("(sb)", text, done));
}
static void coverage (Fixture *f, guint accepted, guint8 guidance, double fill, guint count)
{
  GVariantBuilder array;
  g_variant_builder_init (&array, G_VARIANT_TYPE ("ad"));
  for (guint i = 0; i < count; i++) g_variant_builder_add (&array, "d", fill);
  send_signal (f->bus, PATH, EXT, "CoverageChanged",
               g_variant_new ("(uyad)", accepted, guidance, &array));
}
static void retry (Fixture *f, guint8 guidance, const char *reason)
{
  send_signal (f->bus, PATH, EXT, "RetryReasonChanged", g_variant_new ("(ys)", guidance, reason));
}
static void finger (Fixture *f, const char *name, gboolean value)
{
  GVariantBuilder changed;
  g_variant_builder_init (&changed, G_VARIANT_TYPE_VARDICT);
  g_variant_builder_add (&changed, "{sv}", name, g_variant_new_boolean (value));
  send_signal (f->bus, PATH, PROPS, "PropertiesChanged",
               g_variant_new ("(sa{sv}as)", DEVICE, &changed, NULL));
}
static void method_call (GDBusConnection *connection, const char *sender,
                         const char *path, const char *interface, const char *method,
                         GVariant *args, GDBusMethodInvocation *invocation, gpointer data)
{
  Fixture *f = data;
  (void) connection; (void) interface;
  g_ptr_array_add (f->calls, g_strdup (method));
  if (g_str_equal (method, "GetDevices")) {
    const char *paths[] = { OTHER, PATH, NULL };
    if (f->no_extension) paths[1] = NULL;
    g_dbus_method_invocation_return_value (invocation, g_variant_new ("(^ao)", paths));
    return;
  }
  /* A client must never claim or otherwise operate the first, stock reader. */
  g_assert_cmpstr (path, ==, PATH);
  GDBusMessage *message = g_dbus_method_invocation_get_message (invocation);
  g_assert_true ((g_dbus_message_get_flags (message) & G_DBUS_MESSAGE_FLAGS_ALLOW_INTERACTIVE_AUTHORIZATION) != 0);
  if (g_str_equal (method, "Claim")) {
    const char *username;
    g_variant_get (args, "(&s)", &username);
    g_assert_cmpstr (username, ==, "");
    g_hash_table_add (f->senders, g_strdup (sender));
  }
  if (g_strcmp0 (method, f->error_method) == 0) {
    g_dbus_method_invocation_return_dbus_error (invocation, f->error_name, "Mock request rejected");
    return;
  }
  if ((f->hold_claim && g_str_equal (method, "Claim")) ||
      (f->hold_start && g_str_has_suffix (method, "Start")) ||
      g_strcmp0 (f->hold_method, method) == 0) {
    f->held = g_object_ref (invocation);
    return;
  }
  if (g_str_equal (method, "ListEnrolledFingers")) {
    const char *username;
    g_variant_get (args, "(&s)", &username);
    g_assert_cmpstr (username, ==, "");
    if (!f->enrolled)
      g_dbus_method_invocation_return_dbus_error (invocation,
          "net.reactivated.Fprint.Error.NoEnrolledPrints", "No prints");
    else {
      const char *fingers[] = { "right-middle-finger", NULL };
      g_dbus_method_invocation_return_value (invocation, g_variant_new ("(^as)", fingers));
    }
    return;
  }
  if (g_str_has_suffix (method, "Start")) {
    f->starts++;
    f->verify = g_str_equal (method, "VerifyStart");
    g_free (f->last_finger);
    g_variant_get (args, "(s)", &f->last_finger);
    /* Deliberately emit BEFORE replying to Start, not from a later idle. */
    if (f->auto_status) status (f, f->auto_status, TRUE);
  }
  g_dbus_method_invocation_return_value (invocation, g_variant_new ("()"));
}
static const GDBusInterfaceVTable vtable = { .method_call = method_call };
static void name_changed (GDBusConnection *bus, const char *sender, const char *path,
                          const char *interface, const char *signal, GVariant *args, gpointer data)
{
  Fixture *f = data;
  const char *name, *old, *now;
  (void) bus; (void) sender; (void) path; (void) interface; (void) signal;
  g_variant_get (args, "(&s&s&s)", &name, &old, &now);
  if (*old && !*now && g_hash_table_contains (f->senders, name)) f->departed++;
}
static gboolean terminal_event (const char *name)
{
  return !strcmp (name, "existing") || !strcmp (name, "cancelled") ||
         !strcmp (name, "done") || !strcmp (name, "error");
}
static guint count_call (Fixture *f, const char *method)
{
  guint count = 0;
  for (guint i = 0; i < f->calls->len; i++)
    count += !strcmp (g_ptr_array_index (f->calls, i), method);
  return count;
}
static void event (FprintdClient *client, const char *name, GVariant *value, gpointer data)
{
  Fixture *f = data;
  g_ptr_array_add (f->events, g_strdup (name));
  g_ptr_array_add (f->values, g_variant_ref (value));
  if (terminal_event (name)) {
    f->terminals++;
    g_free (f->terminal); f->terminal = g_strdup (name);
    g_free (f->message); f->message = NULL;
    if (g_variant_is_of_type (value, G_VARIANT_TYPE ("(s)"))) g_variant_get (value, "(s)", &f->message);
    else g_assert_true (g_variant_is_of_type (value, G_VARIANT_TYPE_UNIT));
    if (!strcmp (name, "existing")) g_assert_cmpuint (count_call (f, "Release"), >=, f->terminals);
    if (!strcmp (name, "done")) {
      g_assert_cmpuint (count_call (f, f->verify ? "VerifyStop" : "EnrollStop"), >=, 1);
      g_assert_cmpuint (count_call (f, "Release"), >=, 1);
    }
    if (f->restart && f->terminals == 1) {
      f->auto_status = "enroll-completed";
      fprintd_client_start (client, "right-middle", FALSE, TRUE);
    } else if (f->free_terminal) {
      f->client = NULL;
      fprintd_client_free (client);
    }
  } else if (f->cancel_event) fprintd_client_cancel (client);
  else if (f->free_event) {
    f->client = NULL;
    fprintd_client_free (client);
  }
}
static void pump (void)
{
  while (g_main_context_iteration (NULL, FALSE));
  g_usleep (1000);
}
static void wait_uint (guint *value, guint expected)
{
  gint64 deadline = g_get_monotonic_time () + 8 * G_TIME_SPAN_SECOND;
  while (*value < expected && g_get_monotonic_time () < deadline) pump ();
  g_assert_cmpuint (*value, >=, expected);
}
static void wait_call (Fixture *f, const char *method)
{
  gint64 deadline = g_get_monotonic_time () + 8 * G_TIME_SPAN_SECOND;
  while (!count_call (f, method) && g_get_monotonic_time () < deadline) pump ();
  g_assert_cmpuint (count_call (f, method), ==, 1);
}
static void drain (void)
{
  gint64 deadline = g_get_monotonic_time () + 50 * G_TIME_SPAN_MILLISECOND;
  while (g_get_monotonic_time () < deadline) pump ();
}
static void setup (Fixture *f, gconstpointer data)
{
  (void) data;
  f->calls = g_ptr_array_new_with_free_func (g_free);
  f->events = g_ptr_array_new_with_free_func (g_free);
  f->values = g_ptr_array_new_with_free_func ((GDestroyNotify) g_variant_unref);
  f->senders = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, NULL);
  f->bus = connect_private ();
  f->rogue = connect_private ();
  bus_method (f, "RequestName", g_variant_new ("(su)", SERVICE, 0u));
  f->node = g_dbus_node_info_new_for_xml (xml, NULL);
  g_assert_nonnull (f->node);
  const char *paths[] = { MANAGER, OTHER, PATH, PATH };
  const guint indices[] = { 0, 1, 1, 2 };
  for (guint i = 0; i < G_N_ELEMENTS (paths); i++) {
    g_autoptr(GError) error = NULL;
    f->registrations[i] = g_dbus_connection_register_object (f->bus, paths[i],
        f->node->interfaces[indices[i]], &vtable, f, NULL, &error);
    g_assert_no_error (error);
  }
  f->watcher = g_dbus_connection_signal_subscribe (f->bus, BUS, BUS, "NameOwnerChanged",
      BUS_PATH, NULL, G_DBUS_SIGNAL_FLAGS_NONE, name_changed, f, NULL);
  f->client = fprintd_client_new (event, f);
}
static void teardown (Fixture *f, gconstpointer data)
{
  (void) data;
  fprintd_client_free (f->client);
  if (f->held) {
    g_dbus_method_invocation_return_value (f->held, g_variant_new ("()"));
    g_clear_object (&f->held);
  }
  guint senders = g_hash_table_size (f->senders);
  if (senders && !g_dbus_connection_is_closed (f->bus)) wait_uint (&f->departed, senders);
  drain ();
  g_dbus_connection_signal_unsubscribe (f->bus, f->watcher);
  for (guint i = 0; i < G_N_ELEMENTS (f->registrations); i++)
    if (f->registrations[i]) g_dbus_connection_unregister_object (f->bus, f->registrations[i]);
  g_dbus_connection_close_sync (f->rogue, NULL, NULL);
  g_dbus_connection_close_sync (f->bus, NULL, NULL);
  g_object_unref (f->rogue); g_object_unref (f->bus);
  g_dbus_node_info_unref (f->node);
  g_ptr_array_unref (f->calls); g_ptr_array_unref (f->events); g_ptr_array_unref (f->values);
  g_hash_table_unref (f->senders);
  g_free (f->terminal); g_free (f->message); g_free (f->last_finger);
}
static void start (Fixture *f, gboolean verify, gboolean replace)
{
  fprintd_client_start (f->client, "right-middle", verify, replace);
}
static void assert_terminal (Fixture *f, const char *terminal)
{
  wait_uint (&f->terminals, 1);
  g_assert_cmpstr (f->terminal, ==, terminal);
  drain ();
  g_assert_cmpuint (f->terminals, ==, 1);
}
static void existing (Fixture *f, gconstpointer data)
{
  (void) data;
  f->enrolled = TRUE;
  start (f, FALSE, FALSE);
  assert_terminal (f, "existing");
  g_assert_cmpuint (f->calls->len, ==, 4);
  const char *expected[] = { "GetDevices", "Claim", "ListEnrolledFingers", "Release" };
  for (guint i = 0; i < G_N_ELEMENTS (expected); i++)
    g_assert_cmpstr (g_ptr_array_index (f->calls, i), ==, expected[i]);
}
static void early_done (Fixture *f, gconstpointer data)
{
  (void) data;
  f->auto_status = "enroll-completed";
  start (f, FALSE, FALSE);
  assert_terminal (f, "done");
  g_assert_cmpstr (f->message, ==, "enroll-completed");
  g_assert_cmpstr (f->last_finger, ==, "right-middle-finger");
}
static void replace_real (Fixture *f, gconstpointer data)
{
  (void) data;
  f->enrolled = TRUE; f->auto_status = "enroll-completed";
  start (f, FALSE, TRUE);
  assert_terminal (f, "done");
  g_assert_cmpuint (count_call (f, "EnrollStart"), ==, 1);
}
static void no_extension (Fixture *f, gconstpointer data)
{
  (void) data;
  f->no_extension = TRUE;
  start (f, FALSE, FALSE);
  assert_terminal (f, "error");
  g_assert_nonnull (strstr (f->message, "fprintd-elanpress"));
  g_assert_cmpuint (count_call (f, "Claim"), ==, 0);
}
static void method_error (Fixture *f, gconstpointer data)
{
  const char *which = data;
  f->error_method = which;
  f->error_name = !strcmp (which, "Claim") ? "net.reactivated.Fprint.Error.AlreadyInUse" :
                  "net.reactivated.Fprint.Error.PermissionDenied";
  start (f, FALSE, FALSE);
  assert_terminal (f, "error");
  g_assert_null (strstr (f->message, "GDBus.Error"));
  g_assert_nonnull (strstr (f->message, strcmp (which, "Claim") ? "Permission denied" : "busy"));
  g_assert_cmpuint (count_call (f, "Release"), ==, strcmp (which, "Claim") ? 1 : 0);
}
static void cancel_at (Fixture *f, gconstpointer data)
{
  const char *where = data;
  if (!strcmp (where, "Claim")) f->hold_claim = TRUE;
  if (!strcmp (where, "EnrollStart")) f->hold_start = TRUE;
  start (f, FALSE, FALSE);
  if (strcmp (where, "idle")) wait_call (f, where);
  fprintd_client_cancel (f->client);
  fprintd_client_cancel (f->client);
  assert_terminal (f, "cancelled");
  if (strcmp (where, "idle")) g_assert_cmpuint (count_call (f, "Release"), ==, 1);
  if (!strcmp (where, "EnrollStart")) g_assert_cmpuint (count_call (f, "EnrollStop"), ==, 1);
}
static void free_running (Fixture *f, gconstpointer data)
{
  start (f, FALSE, FALSE);
  if (data) wait_call (f, "EnrollStart");
  fprintd_client_free (f->client); f->client = NULL;
  if (data) wait_uint (&f->departed, 1);
  drain ();
  g_assert_cmpuint (f->terminals, ==, 0);
}
static void telemetry (Fixture *f, gconstpointer data)
{
  (void) data;
  start (f, FALSE, FALSE); wait_call (f, "EnrollStart");
  /* Duplicate checking emits standard retries and a stage but NO coverage. */
  status (f, "enroll-retry-scan", FALSE);
  status (f, "enroll-stage-passed", FALSE);
  drain ();
  g_assert_cmpuint (f->events->len, ==, 2);
  for (guint i = 0; i < 2; i++) g_assert_cmpstr (g_ptr_array_index (f->events, i), ==, "status");
  finger (f, "finger-needed", TRUE);
  finger (f, "finger-present", TRUE);
  retry (f, 3, "no-overlap");
  status (f, "enroll-retry-scan", FALSE); /* suppressed, not displayed twice */
  status (f, "enroll-retry-scan", FALSE); /* no extension: must not be hidden */
  coverage (f, 24, 9, 1.0, 9);
  /* Full coverage is not completion. Even a completion string needs done=true. */
  status (f, "enroll-completed", FALSE);
  drain ();
  g_assert_cmpuint (f->terminals, ==, 0);
  const char *names[] = { "status", "status", "finger", "finger", "retry", "status", "coverage", "status" };
  g_assert_cmpuint (f->events->len, ==, G_N_ELEMENTS (names));
  for (guint i = 0; i < G_N_ELEMENTS (names); i++)
    g_assert_cmpstr (g_ptr_array_index (f->events, i), ==, names[i]);
  gboolean needed, present;
  g_variant_get (g_ptr_array_index (f->values, 3), "(bb)", &needed, &present);
  g_assert_true (needed); g_assert_true (present);
  status (f, "enroll-completed", TRUE);
  assert_terminal (f, "done");
}
static void verify (Fixture *f, gconstpointer data)
{
  f->enrolled = TRUE; f->auto_status = data;
  start (f, TRUE, FALSE);
  assert_terminal (f, "done");
  g_assert_cmpstr (f->message, ==, data);
  g_assert_cmpuint (count_call (f, "VerifyStart"), ==, 1);
  g_assert_cmpuint (count_call (f, "EnrollStart"), ==, 0);
}
static void verify_missing (Fixture *f, gconstpointer data)
{
  (void) data;
  start (f, TRUE, FALSE);
  assert_terminal (f, "error");
  g_assert_nonnull (strstr (f->message, "No enrolled prints"));
  g_assert_cmpuint (count_call (f, "VerifyStart"), ==, 0);
}
static void duplicate (Fixture *f, gconstpointer data)
{
  (void) data;
  f->auto_status = "enroll-duplicate";
  start (f, FALSE, FALSE);
  assert_terminal (f, "done");
  g_assert_cmpstr (f->message, ==, "enroll-duplicate");
}
static void invalid_data (Fixture *f, gconstpointer data)
{
  const char *kind = data;
  start (f, FALSE, FALSE); wait_call (f, "EnrollStart");
  if (!strcmp (kind, "accepted-zero")) coverage (f, 0, 0, 0, 9);
  else if (!strcmp (kind, "accepted-high")) coverage (f, 25, 0, 0, 9);
  else if (!strcmp (kind, "guidance")) coverage (f, 1, 10, 0, 9);
  else if (!strcmp (kind, "length")) coverage (f, 1, 0, 0, 8);
  else if (!strcmp (kind, "nan")) coverage (f, 1, 0, NAN, 9);
  else if (!strcmp (kind, "infinity")) coverage (f, 1, 0, INFINITY, 9);
  else if (!strcmp (kind, "negative")) coverage (f, 1, 0, -0.1, 9);
  else if (!strcmp (kind, "overflow")) coverage (f, 1, 0, 1.1, 9);
  else if (!strcmp (kind, "retry-guidance")) retry (f, 10, "other");
  else if (!strcmp (kind, "retry-reason")) retry (f, 0, "unknown");
  else if (!strcmp (kind, "signature")) send_signal (f->bus, PATH, EXT, "CoverageChanged", g_variant_new ("(s)", "bad"));
  else status (f, "enroll-future-unknown", TRUE);
  assert_terminal (f, "error");
}
static void filtered (Fixture *f, gconstpointer data)
{
  (void) data;
  start (f, FALSE, FALSE); wait_call (f, "EnrollStart");
  send_signal (f->rogue, PATH, DEVICE, "EnrollStatus", g_variant_new ("(sb)", "enroll-completed", TRUE));
  send_signal (f->bus, OTHER, DEVICE, "EnrollStatus", g_variant_new ("(sb)", "enroll-completed", TRUE));
  send_signal (f->bus, PATH, DEVICE, "VerifyStatus", g_variant_new ("(sb)", "verify-match", TRUE));
  drain ();
  g_assert_cmpuint (f->events->len, ==, 0);
  status (f, "enroll-completed", TRUE);
  assert_terminal (f, "done");
}
static void owner_lost (Fixture *f, gconstpointer data)
{
  (void) data;
  start (f, FALSE, FALSE); wait_call (f, "EnrollStart");
  bus_method (f, "ReleaseName", g_variant_new ("(s)", SERVICE));
  assert_terminal (f, "error");
  g_assert_nonnull (strstr (f->message, "disappeared"));
  g_assert_cmpuint (count_call (f, "Release"), ==, 0);
}
static void reentrant (Fixture *f, gconstpointer data)
{
  (void) data;
  f->enrolled = TRUE; f->restart = TRUE; f->free_terminal = TRUE;
  start (f, FALSE, FALSE);
  wait_uint (&f->terminals, 2);
  g_assert_cmpstr (f->terminal, ==, "done");
  g_assert_null (f->client);
  g_assert_cmpuint (g_hash_table_size (f->senders), ==, 2);
}
static void callback_action (Fixture *f, gconstpointer data)
{
  f->cancel_event = data != NULL; f->free_event = data == NULL;
  start (f, FALSE, FALSE); wait_call (f, "EnrollStart");
  coverage (f, 1, 0, 0.0, 9);
  if (data) assert_terminal (f, "cancelled");
  else { wait_uint (&f->departed, 1); g_assert_cmpuint (f->terminals, ==, 0); }
}
static void invalid_finger (Fixture *f, gconstpointer data)
{
  (void) data;
  fprintd_client_start (f->client, "right-middle-finger", FALSE, FALSE);
  g_assert_cmpuint (f->events->len, ==, 0); /* never synchronous */
  assert_terminal (f, "error");
  g_assert_cmpuint (f->calls->len, ==, 0);
}
static void device_removed (Fixture *f, gconstpointer data)
{
  const char *kind = data;
  gboolean extension_only = !strcmp (kind, "extension");
  f->hold_start = !strcmp (kind, "pending-start");
  start (f, FALSE, FALSE); wait_call (f, "EnrollStart");
  const char *removed[] = { extension_only ? EXT : DEVICE, NULL };
  if (!extension_only) {
    for (guint i = 2; i < 4; i++) {
      g_dbus_connection_unregister_object (f->bus, f->registrations[i]);
      f->registrations[i] = 0;
    }
  }
  send_signal (f->bus, OBJECT_ROOT, OBJECT_MANAGER, "InterfacesRemoved",
               g_variant_new ("(o^as)", PATH, removed));
  assert_terminal (f, "error");
  g_assert_nonnull (strstr (f->message, "removed"));
  g_assert_cmpuint (count_call (f, "GetDevices"), ==, 1);
  g_assert_cmpuint (count_call (f, "EnrollStop"), ==, extension_only ? 1 : 0);
  g_assert_cmpuint (count_call (f, "Release"), ==, extension_only ? 1 : 0);
}
static void removal_filtered (Fixture *f, gconstpointer data)
{
  (void) data;
  start (f, FALSE, FALSE); wait_call (f, "EnrollStart");
  const char *device[] = { DEVICE, NULL };
  const char *unrelated[] = { "org.example.Unrelated", NULL };
  send_signal (f->rogue, OBJECT_ROOT, OBJECT_MANAGER, "InterfacesRemoved",
               g_variant_new ("(o^as)", PATH, device));
  send_signal (f->bus, MANAGER, OBJECT_MANAGER, "InterfacesRemoved",
               g_variant_new ("(o^as)", PATH, device));
  send_signal (f->bus, OBJECT_ROOT, OBJECT_MANAGER, "InterfacesRemoved",
               g_variant_new ("(o^as)", OTHER, device));
  send_signal (f->bus, OBJECT_ROOT, OBJECT_MANAGER, "InterfacesRemoved",
               g_variant_new ("(o^as)", PATH, unrelated));
  /* Staying idle longer than the former poll interval must make no requests. */
  gint64 deadline = g_get_monotonic_time () + 2200 * G_TIME_SPAN_MILLISECOND;
  while (g_get_monotonic_time () < deadline) pump ();
  g_assert_cmpuint (f->events->len, ==, 0);
  g_assert_cmpuint (f->calls->len, ==, 4);
  g_assert_cmpuint (count_call (f, "GetDevices"), ==, 1);
  status (f, "enroll-completed", TRUE);
  assert_terminal (f, "done");
}
static void cleanup_timeout (Fixture *f, gconstpointer data)
{
  f->auto_status = "enroll-completed"; f->hold_method = data;
  start (f, FALSE, FALSE);
  assert_terminal (f, "error");
  g_assert_cmpuint (count_call (f, "Release"), ==, 1);
}
static void mapped_finger (Fixture *f, gconstpointer data)
{
  const char *finger_name = data;
  f->auto_status = "enroll-completed";
  fprintd_client_start (f->client, finger_name, FALSE, FALSE);
  assert_terminal (f, "done");
  g_autofree char *expected = g_str_has_suffix (finger_name, "thumb") ?
      g_strdup (finger_name) : g_strconcat (finger_name, "-finger", NULL);
  g_assert_cmpstr (f->last_finger, ==, expected);
}
static void bus_disconnected (void)
{
  if (!g_test_subprocess ()) {
    g_test_trap_subprocess (NULL, 12 * G_TIME_SPAN_SECOND, G_TEST_SUBPROCESS_DEFAULT);
    g_test_trap_assert_passed ();
    return;
  }
  Fixture f = { 0 };
  setup (&f, NULL);
  start (&f, FALSE, FALSE); wait_call (&f, "EnrollStart");
  g_test_dbus_stop (test_bus);
  assert_terminal (&f, "error");
  teardown (&f, NULL);
}

int main (int argc, char **argv)
{
  g_test_init (&argc, &argv, NULL);
  /* Never use the real system/session bus, even if invoked outside the script. */
  test_bus = g_test_dbus_new (G_TEST_DBUS_NONE);
  g_test_dbus_up (test_bus);
  g_setenv ("DBUS_SYSTEM_BUS_ADDRESS", g_test_dbus_get_bus_address (test_bus), TRUE);
#define TEST(name, fn, arg) g_test_add ("/fprintd-client/" name, Fixture, arg, setup, fn, teardown)
  TEST ("existing-preserved", existing, NULL);
  TEST ("early-done", early_done, NULL);
  TEST ("replace", replace_real, NULL);
  TEST ("missing-extension", no_extension, NULL);
  TEST ("busy", method_error, "Claim");
  TEST ("list-permission-denied", method_error, "ListEnrolledFingers");
  TEST ("start-permission-denied", method_error, "EnrollStart");
  TEST ("cancel-idle", cancel_at, "idle");
  TEST ("cancel-claim", cancel_at, "Claim");
  TEST ("cancel-start", cancel_at, "EnrollStart");
  TEST ("free-idle", free_running, NULL);
  TEST ("free-active", free_running, "active");
  TEST ("telemetry-and-dedup-retry", telemetry, NULL);
  TEST ("verify-match", verify, "verify-match");
  TEST ("verify-no-match", verify, "verify-no-match");
  TEST ("verify-no-prints", verify_missing, NULL);
  TEST ("duplicate", duplicate, NULL);
  TEST ("sender-path-filter", filtered, NULL);
  TEST ("owner-lost", owner_lost, NULL);
  TEST ("reentrant-start-free", reentrant, NULL);
  TEST ("cancel-from-callback", callback_action, "cancel");
  TEST ("free-from-callback", callback_action, NULL);
  TEST ("invalid-finger", invalid_finger, NULL);
  TEST ("device-removed", device_removed, "device");
  TEST ("extension-removed", device_removed, "extension");
  TEST ("removed-during-start", device_removed, "pending-start");
  TEST ("removal-filter-no-polling", removal_filtered, NULL);
  TEST ("stop-timeout", cleanup_timeout, "EnrollStop");
  TEST ("release-timeout", cleanup_timeout, "Release");
  g_test_add_func ("/fprintd-client/bus-disconnected", bus_disconnected);
  const char *finger_names[] = { "left-thumb", "left-index", "left-middle", "left-ring",
    "left-little", "right-thumb", "right-index", "right-middle", "right-ring", "right-little" };
  for (guint i = 0; i < G_N_ELEMENTS (finger_names); i++) {
    g_autofree char *name = g_strconcat ("/fprintd-client/finger/", finger_names[i], NULL);
    g_test_add (name, Fixture, finger_names[i], setup, mapped_finger, teardown);
  }
  const char *invalid[] = { "accepted-zero", "accepted-high", "guidance", "length",
    "nan", "infinity", "negative", "overflow", "retry-guidance", "retry-reason", "signature", "unknown-status" };
  for (guint i = 0; i < G_N_ELEMENTS (invalid); i++) {
    g_autofree char *name = g_strconcat ("/fprintd-client/invalid/", invalid[i], NULL);
    g_test_add (name, Fixture, invalid[i], setup, invalid_data, teardown);
  }
  int result = g_test_run ();
  g_test_dbus_down (test_bus);
  g_object_unref (test_bus);
  return result;
}
