/* SPDX-License-Identifier: LGPL-2.1-or-later */
#include "fprintd_client.h"
#include <math.h>
#include <string.h>

#define SERVICE "net.reactivated.Fprint"
#define MANAGER "/net/reactivated/Fprint/Manager"
#define DEVICE "net.reactivated.Fprint.Device"
#define EXT "io.github.ybze.Elanpress.Enrollment1"
#define BUS "org.freedesktop.DBus"
#define BUS_PATH "/org/freedesktop/DBus"
#define PROPS "org.freedesktop.DBus.Properties"
#define OBJECT_MANAGER "org.freedesktop.DBus.ObjectManager"
#define OBJECT_ROOT "/net/reactivated/Fprint"
#define CALL_TIMEOUT 30000
#define CLEANUP_TIMEOUT 2000

typedef struct Round Round;
struct FprintdClient {
  guint refs;
  gboolean freed;
  FprintdEventFunc callback;
  gpointer user_data;
  GMainContext *context;
  Round *round;
};
typedef enum {
  GET_OWNER, ACTIVATE, GET_DEVICES, INTROSPECT, CLAIM, LIST, START,
  STOP, RELEASE
} Step;
struct Round {
  guint refs;
  FprintdClient *client;
  GCancellable *cancel;
  GDBusConnection *bus;
  char *owner, *path, *finger;
  char **devices;
  guint device_index;
  guint owner_sub, removed_sub, device_sub, ext_sub, props_sub;
  gulong closed_handler;
  gboolean activated;
  gboolean verify, replace, pending, finishing, cleaning, gone, closing;
  gboolean claim_attempted, start_attempted, suppress_retry;
  gboolean needed, present;
  Step step;
  char *terminal, *message;
};

static void cleanup (Round *r);
static void finish (Round *r, const char *event, const char *message);
static void call (Round *r, Step step, const char *destination, const char *path,
                  const char *interface, const char *method, GVariant *args,
                  const GVariantType *reply);

static void client_unref (FprintdClient *c)
{
  if (--c->refs) return;
  g_main_context_unref (c->context);
  g_free (c);
}
static Round *round_ref (Round *r) { r->refs++; return r; }
static void round_unref (gpointer data)
{
  Round *r = data;
  if (--r->refs) return;
  g_clear_object (&r->bus);
  g_clear_object (&r->cancel);
  g_free (r->owner);
  g_free (r->path);
  g_free (r->finger);
  g_strfreev (r->devices);
  g_free (r->terminal);
  g_free (r->message);
  client_unref (r->client);
  g_free (r);
}
static void emit (Round *r, const char *event, GVariant *data)
{
  g_variant_ref_sink (data);
  if (!r->client->freed && r->client->callback)
    r->client->callback (r->client, event, data, r->client->user_data);
  g_variant_unref (data);
}
static void complete (Round *r)
{
  /* Detach before calling user code: start/free from a terminal callback is safe. */
  r->client->round = NULL;
  emit (r, r->terminal, r->message ? g_variant_new ("(s)", r->message)
                                 : g_variant_new ("()"));
  round_unref (r); /* round's base reference */
}
static void close_ready (GObject *source, GAsyncResult *result, gpointer data)
{
  Round *r = data;
  g_autoptr(GError) error = NULL;
  g_dbus_connection_close_finish (G_DBUS_CONNECTION (source), result, &error);
  complete (r);
  round_unref (r);
}
static void unsubscribe (Round *r, guint *id)
{
  if (*id) {
    g_dbus_connection_signal_unsubscribe (r->bus, *id);
    *id = 0;
  }
}
static void close_bus (Round *r)
{
  if (r->closing) return;
  r->closing = TRUE;
  if (r->bus && r->closed_handler) {
    g_signal_handler_disconnect (r->bus, r->closed_handler);
    r->closed_handler = 0;
  }
  if (r->bus && !g_dbus_connection_is_closed (r->bus))
    g_dbus_connection_close (r->bus, NULL, close_ready, round_ref (r));
  else
    complete (r);
}
static gboolean remote_error (GError *error, const char *name)
{
  g_autofree char *remote = error ? g_dbus_error_get_remote_error (error) : NULL;
  return g_strcmp0 (remote, name) == 0;
}
static void fail_error (Round *r, GError *error)
{
  const char *message = "Fingerprint service request failed. Try again.";
  if (error && (remote_error (error, "net.reactivated.Fprint.Error.PermissionDenied") ||
                g_error_matches (error, G_DBUS_ERROR, G_DBUS_ERROR_ACCESS_DENIED)))
    message = "Permission denied. Authorize fingerprint access and try again.";
  else if (error && remote_error (error, "net.reactivated.Fprint.Error.AlreadyInUse"))
    message = "Fingerprint reader is busy. Close other fingerprint applications and retry.";
  else if (error && (g_error_matches (error, G_DBUS_ERROR, G_DBUS_ERROR_SERVICE_UNKNOWN) ||
                     g_error_matches (error, G_DBUS_ERROR, G_DBUS_ERROR_NAME_HAS_NO_OWNER) ||
                     remote_error (error, "org.freedesktop.DBus.Error.Spawn.ServiceNotFound")))
    message = "Fingerprint service unavailable. Check that fprintd-elanpress is installed.";
  else if (error && (g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CLOSED) ||
                     g_error_matches (error, G_DBUS_ERROR, G_DBUS_ERROR_DISCONNECTED)))
    message = "Fingerprint service disconnected. Reconnect the reader and retry.";
  else if (error && (g_error_matches (error, G_IO_ERROR, G_IO_ERROR_TIMED_OUT) ||
                     g_error_matches (error, G_DBUS_ERROR, G_DBUS_ERROR_NO_REPLY) ||
                     g_error_matches (error, G_DBUS_ERROR, G_DBUS_ERROR_TIMEOUT)))
    message = "Fingerprint service did not respond. Try again.";
  else if (error && (g_error_matches (error, G_DBUS_ERROR, G_DBUS_ERROR_UNKNOWN_OBJECT) ||
                     g_error_matches (error, G_DBUS_ERROR, G_DBUS_ERROR_UNKNOWN_INTERFACE)))
    message = "Fingerprint reader was removed. Reconnect it and retry.";
  finish (r, "error", message);
}
static void finish (Round *r, const char *event, const char *message)
{
  if (r->finishing) return;
  r->finishing = TRUE;
  r->terminal = g_strdup (event);
  r->message = g_strdup (message);
  g_cancellable_cancel (r->cancel);
  /* An in-flight Claim/Start may already have taken effect server-side.
   * Wait for its local completion, attempt cleanup, then disconnect regardless. */
  if (!r->pending) cleanup (r);
}
static void cleanup (Round *r)
{
  if (!r->cleaning) {
    r->cleaning = TRUE;
    unsubscribe (r, &r->removed_sub);
    unsubscribe (r, &r->owner_sub);
    unsubscribe (r, &r->device_sub);
    unsubscribe (r, &r->ext_sub);
    unsubscribe (r, &r->props_sub);
  }
  if (!r->bus || r->gone || g_dbus_connection_is_closed (r->bus)) {
    close_bus (r);
    return;
  }
  if (r->start_attempted) {
    r->start_attempted = FALSE;
    call (r, STOP, r->owner, r->path, DEVICE,
          r->verify ? "VerifyStop" : "EnrollStop", NULL, G_VARIANT_TYPE_UNIT);
  } else if (r->claim_attempted) {
    r->claim_attempted = FALSE;
    call (r, RELEASE, r->owner, r->path, DEVICE, "Release", NULL, G_VARIANT_TYPE_UNIT);
  } else close_bus (r);
}
static void connection_closed (GDBusConnection *bus, gboolean remote,
                               GError *error, gpointer data)
{
  Round *r = data;
  (void) bus; (void) remote; (void) error;
  r->gone = TRUE;
  finish (r, "error", "Connection to fprintd was lost.");
}
static void owner_changed (GDBusConnection *bus, const char *sender,
                           const char *path, const char *interface,
                           const char *signal, GVariant *args, gpointer data)
{
  Round *r = data;
  const char *name, *old_owner, *new_owner;
  (void) bus; (void) sender; (void) path; (void) interface; (void) signal;
  if (!g_variant_is_of_type (args, G_VARIANT_TYPE ("(sss)"))) return;
  g_variant_get (args, "(&s&s&s)", &name, &old_owner, &new_owner);
  if (r->owner && g_str_equal (name, SERVICE) &&
      g_str_equal (old_owner, r->owner) && !g_str_equal (new_owner, r->owner)) {
    r->gone = TRUE;
    finish (r, "error", "The fprintd daemon disappeared or was replaced.");
  }
}
static void interfaces_removed (GDBusConnection *bus, const char *sender,
                                 const char *path, const char *interface,
                                 const char *signal, GVariant *args, gpointer data)
{
  Round *r = data;
  const char *removed_path;
  g_auto(GStrv) removed = NULL;
  (void) bus; (void) interface; (void) signal;
  if (r->finishing || !r->claim_attempted ||
      g_strcmp0 (sender, r->owner) || g_strcmp0 (path, OBJECT_ROOT)) return;
  if (!g_variant_is_of_type (args, G_VARIANT_TYPE ("(oas)"))) {
    finish (r, "error", "Invalid fingerprint device removal notification.");
    return;
  }
  g_variant_get (args, "(&o^as)", &removed_path, &removed);
  if (g_strcmp0 (removed_path, r->path)) return;
  gboolean device_removed = g_strv_contains ((const char *const *) removed, DEVICE);
  gboolean extension_removed = g_strv_contains ((const char *const *) removed, EXT);
  if (!device_removed && !extension_removed) return;
  /* An unexported device cannot accept Stop/Release; closing the independent
   * connection lets the daemon clean up any outstanding claim/action. If only
   * the extension vanished, still stop and release the standard interface. */
  r->gone = device_removed;
  finish (r, "error", "Fingerprint reader was removed. Reconnect it and retry.");
}
static gboolean in_list (const char *s, const char *const *list)
{
  for (guint i = 0; list[i]; i++) if (g_str_equal (s, list[i])) return TRUE;
  return FALSE;
}
static gboolean is_retry (const char *status)
{
  const char *suffix = strchr (status, '-');
  static const char *const retries[] = { "retry-scan", "swipe-too-short",
    "finger-not-centered", "remove-and-retry", "too-fast", NULL };
  return suffix && in_list (suffix + 1, retries);
}
static gboolean valid_status (Round *r, const char *status)
{
  static const char *const enroll[] = { "enroll-completed", "enroll-failed",
    "enroll-stage-passed", "enroll-retry-scan", "enroll-swipe-too-short",
    "enroll-too-fast", "enroll-finger-not-centered", "enroll-remove-and-retry",
    "enroll-data-full", "enroll-duplicate", "enroll-disconnected",
    "enroll-unknown-error", NULL };
  static const char *const verify[] = { "verify-match", "verify-no-match",
    "verify-retry-scan", "verify-swipe-too-short", "verify-too-fast",
    "verify-finger-not-centered", "verify-remove-and-retry",
    "verify-disconnected", "verify-unknown-error", NULL };
  return in_list (status, r->verify ? verify : enroll);
}
static void device_signal (GDBusConnection *bus, const char *sender,
                           const char *path, const char *interface,
                           const char *signal, GVariant *args, gpointer data)
{
  Round *r = data;
  (void) bus;
  if (r->finishing || !r->start_attempted ||
      g_strcmp0 (sender, r->owner) || g_strcmp0 (path, r->path)) return;
  if (g_str_equal (interface, EXT)) {
    if (r->verify) return;
    if (g_str_equal (signal, "CoverageChanged")) {
      guint accepted;
      guchar guidance;
      g_autoptr(GVariant) array = NULL;
      if (!g_variant_is_of_type (args, G_VARIANT_TYPE ("(uyad)"))) goto invalid;
      g_variant_get (args, "(uy@ad)", &accepted, &guidance, &array);
      if (accepted < 1 || accepted > 24 || guidance > 9 ||
          g_variant_n_children (array) != 9) goto invalid;
      for (guint i = 0; i < 9; i++) {
        double value;
        g_variant_get_child (array, i, "d", &value);
        if (!isfinite (value) || value < 0 || value > 1) goto invalid;
      }
      r->suppress_retry = FALSE;
      emit (r, "coverage", args);
    } else if (g_str_equal (signal, "RetryReasonChanged")) {
      guchar guidance;
      const char *reason;
      static const char *const reasons[] = { "duplicate", "low-contact",
        "too-short", "blurry", "no-overlap", "other", NULL };
      if (!g_variant_is_of_type (args, G_VARIANT_TYPE ("(ys)"))) goto invalid;
      g_variant_get (args, "(y&s)", &guidance, &reason);
      if (guidance > 9 || !in_list (reason, reasons)) goto invalid;
      r->suppress_retry = TRUE;
      emit (r, "retry", args);
    }
  } else if (g_str_equal (interface, DEVICE) &&
             g_str_equal (signal, r->verify ? "VerifyStatus" : "EnrollStatus")) {
    const char *status;
    gboolean done;
    if (!g_variant_is_of_type (args, G_VARIANT_TYPE ("(sb)"))) goto invalid;
    g_variant_get (args, "(&sb)", &status, &done);
    if (!valid_status (r, status)) goto invalid;
    if (done) {
      finish (r, "done", status);
    } else if (is_retry (status) && r->suppress_retry) {
      r->suppress_retry = FALSE;
    } else {
      r->suppress_retry = FALSE;
      emit (r, "status", g_variant_new ("(s)", status));
    }
  } else if (g_str_equal (interface, PROPS) && g_str_equal (signal, "PropertiesChanged")) {
    const char *changed_interface;
    g_autoptr(GVariant) changed = NULL;
    g_autoptr(GVariant) invalidated = NULL;
    g_autoptr(GVariant) needed = NULL;
    g_autoptr(GVariant) present = NULL;
    if (!g_variant_is_of_type (args, G_VARIANT_TYPE ("(sa{sv}as)"))) goto invalid;
    g_variant_get (args, "(&s@a{sv}@as)", &changed_interface, &changed, &invalidated);
    if (!g_str_equal (changed_interface, DEVICE)) return;
    needed = g_variant_lookup_value (changed, "finger-needed", NULL);
    present = g_variant_lookup_value (changed, "finger-present", NULL);
    if ((needed && !g_variant_is_of_type (needed, G_VARIANT_TYPE_BOOLEAN)) ||
        (present && !g_variant_is_of_type (present, G_VARIANT_TYPE_BOOLEAN))) goto invalid;
    if (needed) r->needed = g_variant_get_boolean (needed);
    if (present) r->present = g_variant_get_boolean (present);
    /* fprintd emits values, but invalidation must not leave a stale prompt. */
    GVariantIter iter;
    const char *name;
    g_variant_iter_init (&iter, invalidated);
    while (g_variant_iter_next (&iter, "&s", &name)) {
      if (g_str_equal (name, "finger-needed")) r->needed = FALSE;
      if (g_str_equal (name, "finger-present")) r->present = FALSE;
    }
    emit (r, "finger", g_variant_new ("(bb)", r->needed, r->present));
  }
  return;
invalid:
  finish (r, "error", "Invalid or unknown fprintd enrollment protocol data.");
}
static guint subscribe (Round *r, const char *interface, const char *signal)
{
  return g_dbus_connection_signal_subscribe (r->bus, r->owner, interface,
      signal, r->path, NULL, G_DBUS_SIGNAL_FLAGS_NONE, device_signal,
      round_ref (r), round_unref);
}
static gboolean signal_signature (GDBusInterfaceInfo *info, const char *name,
                                  const char *signature)
{
  GDBusSignalInfo *signal = g_dbus_interface_info_lookup_signal (info, name);
  g_autoptr(GString) s = g_string_new (NULL);
  if (!signal) return FALSE;
  for (guint i = 0; signal->args && signal->args[i]; i++)
    g_string_append (s, signal->args[i]->signature);
  return g_str_equal (s->str, signature);
}
static gboolean has_extension (const char *xml)
{
  g_autoptr(GDBusNodeInfo) node = g_dbus_node_info_new_for_xml (xml, NULL);
  GDBusInterfaceInfo *info;
  if (!node || !g_dbus_node_info_lookup_interface (node, DEVICE)) return FALSE;
  info = g_dbus_node_info_lookup_interface (node, EXT);
  return info && (!info->methods || !info->methods[0]) &&
    (!info->properties || !info->properties[0]) &&
    signal_signature (info, "CoverageChanged", "uyad") &&
    signal_signature (info, "RetryReasonChanged", "ys");
}
static void next_device (Round *r)
{
  g_free (r->path);
  r->path = g_strdup (r->devices[r->device_index++]);
  if (!r->path) {
    finish (r, "error", "No compatible reader found. Install fprintd-elanpress with the Enrollment1 extension.");
    return;
  }
  call (r, INTROSPECT, r->owner, r->path, "org.freedesktop.DBus.Introspectable",
        "Introspect", NULL, G_VARIANT_TYPE ("(s)"));
}
static void begin_scan (Round *r)
{
  r->device_sub = subscribe (r, DEVICE, NULL);
  r->ext_sub = subscribe (r, EXT, NULL);
  r->props_sub = subscribe (r, PROPS, "PropertiesChanged");
  /* AddMatch and Start share one connection, so subscription precedes Start. */
  r->start_attempted = TRUE;
  call (r, START, r->owner, r->path, DEVICE,
        r->verify ? "VerifyStart" : "EnrollStart",
        g_variant_new ("(s)", r->finger), G_VARIANT_TYPE_UNIT);
}
static void call_ready (GObject *source, GAsyncResult *result, gpointer data)
{
  Round *r = data;
  Step step = r->step;
  g_autoptr(GError) error = NULL;
  g_autoptr(GVariant) reply = g_dbus_connection_call_finish (G_DBUS_CONNECTION (source), result, &error);
  r->pending = FALSE;
  if (step == STOP || step == RELEASE) {
    /* NoActionInProgress after an unsuccessful Start is harmless. Other cleanup
     * errors must never turn a failed release into a reported success. Closing
     * the independent connection is the final fail-safe in every case. */
    if (error && !remote_error (error, "net.reactivated.Fprint.Error.NoActionInProgress") &&
        !remote_error (error, "net.reactivated.Fprint.Error.ClaimDevice") &&
        g_strcmp0 (r->terminal, "cancelled") && g_strcmp0 (r->terminal, "error")) {
      g_free (r->terminal); r->terminal = g_strdup ("error");
      g_free (r->message); r->message = g_strdup ("Could not release the fingerprint reader. The connection was closed; try again.");
    }
    cleanup (r);
    goto out;
  }
  if (r->finishing) { cleanup (r); goto out; }
  if (error) {
    if (step == GET_OWNER && !r->activated && remote_error (error, "org.freedesktop.DBus.Error.NameHasNoOwner")) {
      r->activated = TRUE;
      call (r, ACTIVATE, BUS, BUS_PATH, BUS, "StartServiceByName",
            g_variant_new ("(su)", SERVICE, 0u), G_VARIANT_TYPE ("(u)"));
    } else if (step == LIST && remote_error (error, "net.reactivated.Fprint.Error.NoEnrolledPrints")) {
      if (r->verify) finish (r, "error", "No enrolled prints exist for this user. Enroll a finger first.");
      else begin_scan (r);
    } else {
      /* A rejected Claim cannot have claimed the sensor. Do not release another
       * client's claim on permission/busy errors. Transport errors are uncertain. */
      if (step == CLAIM && g_dbus_error_is_remote_error (error)) r->claim_attempted = FALSE;
      fail_error (r, error);
    }
    goto out;
  }
  switch (step) {
  case ACTIVATE:
    call (r, GET_OWNER, BUS, BUS_PATH, BUS, "GetNameOwner",
          g_variant_new ("(s)", SERVICE), G_VARIANT_TYPE ("(s)"));
    break;
  case GET_OWNER:
    g_variant_get (reply, "(s)", &r->owner);
    if (!g_dbus_is_unique_name (r->owner)) { finish (r, "error", "Invalid fprintd owner."); break; }
    r->removed_sub = g_dbus_connection_signal_subscribe (r->bus, r->owner,
        OBJECT_MANAGER, "InterfacesRemoved", OBJECT_ROOT, NULL,
        G_DBUS_SIGNAL_FLAGS_NONE, interfaces_removed, round_ref (r), round_unref);
    call (r, GET_DEVICES, r->owner, MANAGER, "net.reactivated.Fprint.Manager",
          "GetDevices", NULL, G_VARIANT_TYPE ("(ao)"));
    break;
  case GET_DEVICES:
    g_variant_get (reply, "(^ao)", &r->devices);
    next_device (r);
    break;
  case INTROSPECT: {
    const char *xml;
    g_variant_get (reply, "(&s)", &xml);
    if (!has_extension (xml)) { next_device (r); break; }
    r->claim_attempted = TRUE;
    call (r, CLAIM, r->owner, r->path, DEVICE, "Claim",
          g_variant_new ("(s)", ""), G_VARIANT_TYPE_UNIT);
    break;
  }
  case CLAIM:
    call (r, LIST, r->owner, r->path, DEVICE, "ListEnrolledFingers",
          g_variant_new ("(s)", ""), G_VARIANT_TYPE ("(as)"));
    break;
  case LIST: {
    g_auto(GStrv) fingers = NULL;
    g_variant_get (reply, "(^as)", &fingers);
    gboolean exists = g_strv_contains ((const char *const *) fingers, r->finger);
    if (!r->verify && exists && !r->replace) finish (r, "existing", NULL);
    else if (r->verify && !exists) finish (r, "error", "The selected finger has no enrolled print. Enroll it first.");
    else begin_scan (r);
    break;
  }
  case START: break; /* Only a standard status with done=true ends scanning. */
  default: g_assert_not_reached ();
  }
out:
  round_unref (r);
}
static void call (Round *r, Step step, const char *destination, const char *path,
                  const char *interface, const char *method, GVariant *args,
                  const GVariantType *reply)
{
  r->step = step;
  r->pending = TRUE;
  g_dbus_connection_call (r->bus, destination, path, interface, method, args, reply,
      G_DBUS_CALL_FLAGS_ALLOW_INTERACTIVE_AUTHORIZATION,
      r->cleaning ? CLEANUP_TIMEOUT : CALL_TIMEOUT,
      r->cleaning ? NULL : r->cancel, call_ready, round_ref (r));
}
static void connected (GObject *source, GAsyncResult *result, gpointer data)
{
  Round *r = data;
  g_autoptr(GError) error = NULL;
  (void) source;
  r->bus = g_dbus_connection_new_for_address_finish (result, &error);
  r->pending = FALSE;
  if (r->bus) g_dbus_connection_set_exit_on_close (r->bus, FALSE);
  if (r->finishing) cleanup (r);
  else if (!r->bus) fail_error (r, error);
  else {
    r->closed_handler = g_signal_connect (r->bus, "closed", G_CALLBACK (connection_closed), r);
    r->owner_sub = g_dbus_connection_signal_subscribe (r->bus, BUS, BUS,
        "NameOwnerChanged", BUS_PATH, SERVICE, G_DBUS_SIGNAL_FLAGS_NONE,
        owner_changed, round_ref (r), round_unref);
    call (r, GET_OWNER, BUS, BUS_PATH, BUS, "GetNameOwner",
          g_variant_new ("(s)", SERVICE), G_VARIANT_TYPE ("(s)"));
  }
  round_unref (r);
}
static gboolean start_idle (gpointer data)
{
  Round *r = data;
  r->pending = FALSE;
  if (r->finishing) cleanup (r);
  else if (!r->finger) finish (r, "error", "Invalid finger name. Use right-middle or another of the ten GUI finger names.");
  else {
    g_autoptr(GError) error = NULL;
    /* SYSTEM only reads the configured address, never autolaunches a bus. */
    g_autofree char *address = g_dbus_address_get_for_bus_sync (G_BUS_TYPE_SYSTEM, r->cancel, &error);
    if (!address) fail_error (r, error);
    else {
      r->pending = TRUE;
      g_dbus_connection_new_for_address (address,
          G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_CLIENT | G_DBUS_CONNECTION_FLAGS_MESSAGE_BUS_CONNECTION,
          NULL, r->cancel, connected, round_ref (r));
    }
  }
  return G_SOURCE_REMOVE;
}
FprintdClient *fprintd_client_new (FprintdEventFunc callback, gpointer user_data)
{
  FprintdClient *c = g_new0 (FprintdClient, 1);
  c->refs = 1;
  c->callback = callback;
  c->user_data = user_data;
  c->context = g_main_context_ref_thread_default ();
  return c;
}
void fprintd_client_start (FprintdClient *c, const char *finger, gboolean verify, gboolean replace)
{
  static const char *const fingers[] = { "left-thumb", "left-index", "left-middle",
    "left-ring", "left-little", "right-thumb", "right-index", "right-middle",
    "right-ring", "right-little", NULL };
  g_return_if_fail (c && !c->freed && !c->round);
  Round *r = g_new0 (Round, 1);
  r->refs = 1;
  r->client = c; c->refs++;
  r->cancel = g_cancellable_new ();
  r->verify = verify; r->replace = replace;
  if (finger && in_list (finger, fingers))
    r->finger = g_str_has_suffix (finger, "thumb") ? g_strdup (finger) : g_strconcat (finger, "-finger", NULL);
  c->round = r;
  r->pending = TRUE;
  GSource *idle = g_idle_source_new ();
  g_source_set_callback (idle, start_idle, round_ref (r), round_unref);
  g_source_attach (idle, c->context);
  g_source_unref (idle);
}
void fprintd_client_cancel (FprintdClient *c)
{
  g_return_if_fail (c && !c->freed);
  if (c->round) finish (c->round, "cancelled", NULL);
}
void fprintd_client_free (FprintdClient *c)
{
  if (!c) return;
  g_return_if_fail (!c->freed);
  c->freed = TRUE;
  if (c->round) finish (c->round, "cancelled", NULL);
  client_unref (c);
}
