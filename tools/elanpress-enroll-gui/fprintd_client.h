/* SPDX-License-Identifier: LGPL-2.1-or-later */
#pragma once
#include <gio/gio.h>

G_BEGIN_DECLS

typedef struct FprintdClient FprintdClient;
typedef void (*FprintdEventFunc) (FprintdClient *client, const char *event,
                                 GVariant *data, gpointer user_data);

/* Main-context confined, fully asynchronous, pure GIO. The caller owns the
 * client; callback data is borrowed for the duration of the callback.
 * Events: coverage (uyad), retry (ys), finger (bb), status (s);
 * terminal events: existing (), cancelled (), done (s), error (s).
 * Terminal callbacks run after stop/release/connection close, and may start a
 * new round or free the client. free suppresses callbacks and cancels a round.
 * Each round uses its own system-bus connection (GTestDBus may redirect it via
 * DBUS_SYSTEM_BUS_ADDRESS). No device access occurs before start(). */
FprintdClient *fprintd_client_new (FprintdEventFunc callback, gpointer user_data);
/* finger: left/right-{thumb,index,middle,ring,little}. An active round must
 * finish (or report cancelled) before starting another round. */
void fprintd_client_start (FprintdClient *client, const char *finger,
                           gboolean verify, gboolean replace);
void fprintd_client_cancel (FprintdClient *client);
void fprintd_client_free (FprintdClient *client);

G_END_DECLS
