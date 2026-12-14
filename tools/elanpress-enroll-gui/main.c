/* SPDX-License-Identifier: LGPL-2.1-or-later */
#include <gtk/gtk.h>
#include <glib-unix.h>
#include <sys/stat.h>
#include <unistd.h>
#include <signal.h>
#include <time.h>
#include "gui_state.h"
#include "gui_render.h"
#include "storage_helper.h"
#include "demo.h"

typedef struct {
  GuiState state;
  GtkApplication *app;
  GtkWindow *window;
  GtkWidget *canvas, *verify_button, *enroll_button;
  FpContext *context;
  FpDevice *device;
  FpPrint *saved;
  GCancellable *cancel;
  const char *storage, *finger_name;
  FpFinger finger;
  gboolean demo, verify_first, busy, stopping, closing;
  guint timer, sigint, sigterm, ticks, demo_stage;
} App;

static void start_action (App *a, gboolean verify);
static void close_and_quit (App *a);

static void
redraw (App *a)
{
  gtk_widget_set_sensitive (a->verify_button, !a->stopping && !a->busy && (a->saved || a->demo_stage >= 17));
  gtk_widget_set_sensitive (a->enroll_button, !a->stopping && !a->busy && (a->demo || (a->device && fp_device_is_open (a->device))));
  gtk_widget_queue_draw (a->canvas);
}

static void
show_error (App *a, const char *message)
{
  a->state.phase = GUI_PHASE_ERROR;
  a->state.finger_prompt = GUI_FINGER_NONE;
  a->state.next_guidance = GUI_GUIDANCE_CENTER;
  g_strlcpy (a->state.headline, "Sensor unavailable", sizeof a->state.headline);
  g_strlcpy (a->state.detail, message, sizeof a->state.detail);
  redraw (a);
}

static void
closed_cb (GObject *source, GAsyncResult *result, gpointer user_data)
{
  App *a = user_data;
  g_autoptr(GError) error = NULL;
  if (!fp_device_close_finish (FP_DEVICE (source), result, &error))
    g_printerr ("Device close failed: %s\n", error->message);
  gtk_window_destroy (a->window);
  g_application_quit (G_APPLICATION (a->app));
}

static void
close_and_quit (App *a)
{
  if (a->closing || a->busy)
    return;
  a->closing = TRUE;
  if (a->device && fp_device_is_open (a->device))
    fp_device_close (a->device, NULL, closed_cb, a);
  else {
    gtk_window_destroy (a->window);
    g_application_quit (G_APPLICATION (a->app));
  }
}

static void
request_stop (App *a)
{
  if (a->stopping)
    return;
  a->stopping = TRUE;
  if (a->cancel)
    g_cancellable_cancel (a->cancel);
  /* Wait for open/enroll/verify's completion callback before closing. Never
   * quit the event loop while the driver still owns pending USB transfers.
   */
  redraw (a);
  close_and_quit (a);
}

static gboolean
signal_cb (gpointer user_data)
{
  request_stop (user_data);
  return G_SOURCE_CONTINUE;
}

static gboolean
window_close_cb (GtkWindow *window, gpointer user_data)
{
  (void) window;
  request_stop (user_data);
  return TRUE;
}

static void
cancel_cb (GtkButton *button, gpointer user_data)
{
  (void) button;
  request_stop (user_data);
}

static void
progress_cb (FpDevice *device, gint completed, FpPrint *print, gpointer user_data, GError *error)
{
  App *a = user_data;
  (void) device;
  if (a->stopping)
    return;
  if (error)
    gui_state_apply_retry_message (&a->state, error->message);
  else
    gui_state_apply_progress_print (&a->state, completed, print);
  redraw (a);
}

static void
finger_cb (GObject *device, GParamSpec *pspec, gpointer user_data)
{
  App *a = user_data;
  (void) pspec;
  if (!a->stopping) {
    gui_state_apply_finger_status (&a->state, fp_device_get_finger_status (FP_DEVICE (device)));
    redraw (a);
  }
}

static void
enrolled_cb (GObject *source, GAsyncResult *result, gpointer user_data)
{
  App *a = user_data;
  g_autoptr(GError) error = NULL;
  g_autoptr(FpPrint) print = fp_device_enroll_finish (FP_DEVICE (source), result, &error);
  a->busy = FALSE;
  if (a->stopping) {
    close_and_quit (a);
    return;
  }
  if (!print || !gui_storage_save (a->storage, print, a->finger, &error)) {
    show_error (a, error ? error->message : "Enrollment returned no print.");
    return;
  }
  g_set_object (&a->saved, print);
  gui_state_enroll_complete (&a->state);
  redraw (a);
}

static void
match_cb (FpDevice *device, FpPrint *match, FpPrint *print, gpointer user_data, GError *error)
{
  App *a = user_data;
  (void) device;
  (void) print;
  if (a->stopping)
    return;
  if (error)
    gui_state_apply_retry_message (&a->state, error->message);
  else
    a->state.last_verify_matched = match != NULL;
  redraw (a);
}

static void
verified_cb (GObject *source, GAsyncResult *result, gpointer user_data)
{
  App *a = user_data;
  g_autoptr(GError) error = NULL;
  g_autoptr(FpPrint) scanned = NULL;
  gboolean matched = FALSE;
  gboolean ok = fp_device_verify_finish (FP_DEVICE (source), result, &matched, &scanned, &error);
  a->busy = FALSE;
  if (a->stopping) {
    close_and_quit (a);
    return;
  }
  if (!ok) {
    if (error && error->domain == FP_DEVICE_RETRY) {
      gui_state_apply_retry_message (&a->state, error->message);
      a->state.phase = GUI_PHASE_READY;
      a->state.finger_prompt = GUI_FINGER_NONE;
      redraw (a);
    } else
      show_error (a, error ? error->message : "Verification failed.");
    return;
  }
  a->state.last_verify_matched = matched;
  a->state.phase = matched ? GUI_PHASE_VERIFY_MATCH : GUI_PHASE_VERIFY_NO_MATCH;
  a->state.retry_active = FALSE;
  a->state.finger_prompt = GUI_FINGER_NONE;
  a->state.next_guidance = matched ? GUI_GUIDANCE_COMPLETE : GUI_GUIDANCE_CENTER;
  g_strlcpy (a->state.headline, matched ? "Fingerprint recognized" : "Not recognized", sizeof a->state.headline);
  g_strlcpy (a->state.detail, matched ? "Single-press match succeeded." :
             "Try pressing again, or test another finger.", sizeof a->state.detail);
  redraw (a);
}

static void
start_action (App *a, gboolean verify)
{
  if (a->busy || a->stopping)
    return;
  if (a->demo) {
    a->ticks = 0;
    if (verify) {
      gui_state_begin_prepare (&a->state, TRUE);
      gui_state_apply_finger_status (&a->state, FP_FINGER_STATUS_NEEDED);
    } else {
      a->demo_stage = 0;
      gui_state_init (&a->state, a->finger_name, 0);
    }
    a->busy = TRUE;
    redraw (a);
    return;
  }
  if (!a->device || !fp_device_is_open (a->device))
    return;
  g_clear_object (&a->cancel);
  a->cancel = g_cancellable_new ();
  a->state.retry_active = FALSE;
  a->state.last_verify_matched = FALSE;
  a->state.next_guidance = GUI_GUIDANCE_CENTER;
  if (verify) {
    g_autoptr(GError) error = NULL;
    if (!a->saved)
      a->saved = gui_storage_load (a->storage, fp_device_get_driver (a->device),
                                  fp_device_get_device_id (a->device), a->finger, &error);
    if (!a->saved) {
      show_error (a, error->message);
      return;
    }
    gui_state_begin_prepare (&a->state, TRUE);
    a->busy = TRUE;
    fp_device_verify (a->device, a->saved, a->cancel, match_cb, a, NULL, verified_cb, a);
  } else {
    g_autoptr(FpPrint) print = g_object_ref_sink (fp_print_new (a->device));
    GDate date;
    g_date_clear (&date, 1);
    g_date_set_time_t (&date, time (NULL));
    fp_print_set_finger (print, a->finger);
    fp_print_set_username (print, g_get_user_name ());
    fp_print_set_description (print, a->finger_name);
    fp_print_set_enroll_date (print, &date);
    gui_state_init (&a->state, a->finger_name, fp_device_get_nr_enroll_stages (a->device));
    a->busy = TRUE;
    fp_device_enroll (a->device, print, a->cancel, progress_cb, a, NULL, enrolled_cb, a);
  }
  /* The driver signals readiness only after active background capture. */
  redraw (a);
}

static void
verify_clicked (GtkButton *button, gpointer user_data)
{
  (void) button;
  start_action (user_data, TRUE);
}

static void
enroll_clicked (GtkButton *button, gpointer user_data)
{
  (void) button;
  start_action (user_data, FALSE);
}

static void
opened_cb (GObject *source, GAsyncResult *result, gpointer user_data)
{
  App *a = user_data;
  g_autoptr(GError) error = NULL;
  gboolean opened = fp_device_open_finish (FP_DEVICE (source), result, &error);
  a->busy = FALSE;
  if (a->stopping)
    close_and_quit (a);
  else if (!opened)
    show_error (a, error->message);
  else {
    a->state.phase = GUI_PHASE_READY;
    start_action (a, a->verify_first);
  }
}

/* Frame-clock rendering keeps bar easing and the target pulse smooth without
 * changing the demo/capture state machine's 100ms timer. */
static gboolean
animate_cb (GtkWidget *widget, GdkFrameClock *clock, gpointer user_data)
{
  const GuiState *s = user_data;
  (void) clock;
  if (s->phase == GUI_PHASE_ENROLLING || s->phase == GUI_PHASE_VERIFYING ||
      (s->progress_us && g_get_monotonic_time () - s->progress_us < 350000) ||
      (s->retry_us && g_get_monotonic_time () - s->retry_us < 280000))
    gtk_widget_queue_draw (widget);
  return G_SOURCE_CONTINUE;
}


static void
draw_cb (GtkDrawingArea *area, cairo_t *cr, int width, int height, gpointer user_data)
{
  App *a = user_data;
  (void) area;
  gui_render_canvas (cr, width, height, &a->state);
}

static gboolean
tick_cb (gpointer user_data)
{
  App *a = user_data;
  if (a->stopping) {
    if (a->demo) {
      a->busy = FALSE;
      close_and_quit (a);
    }
    return G_SOURCE_CONTINUE;
  }
  if (a->demo && a->busy) {
    a->ticks++;
    if (a->state.phase == GUI_PHASE_VERIFYING && a->ticks >= 20) {
      a->busy = FALSE;
      a->state.phase = GUI_PHASE_VERIFY_MATCH;
      a->state.last_verify_matched = TRUE;
      a->state.next_guidance = GUI_GUIDANCE_COMPLETE;
      a->state.finger_prompt = GUI_FINGER_NONE;
      g_strlcpy (a->state.headline, "Fingerprint recognized", sizeof a->state.headline);
      g_strlcpy (a->state.detail, "Single-press match succeeded.", sizeof a->state.detail);
    } else if (a->state.phase != GUI_PHASE_VERIFYING) {
      guint cycle = a->ticks % 24;
      if (cycle == 2 || cycle == 0)
        gui_state_apply_finger_status (&a->state, FP_FINGER_STATUS_NEEDED);
      else if (cycle == 8)
        gui_state_apply_finger_status (&a->state, FP_FINGER_STATUS_NEEDED | FP_FINGER_STATUS_PRESENT);
      else if (cycle == 16) {
        gui_demo_state (&a->state, a->finger_name, ++a->demo_stage);
        if (a->state.phase == GUI_PHASE_ENROLL_COMPLETE)
          a->busy = FALSE;
      }
    }
  }
  redraw (a);
  return G_SOURCE_CONTINUE;
}

static void
activate_cb (GtkApplication *application, gpointer user_data)
{
  App *a = user_data;
  a->window = GTK_WINDOW (gtk_application_window_new (application));
  gtk_widget_add_css_class (GTK_WIDGET (a->window), "elanpress-window");
  g_autoptr(GtkCssProvider) css = gtk_css_provider_new ();
  gtk_css_provider_load_from_string (css,
    "window.elanpress-window, window.elanpress-window headerbar { background: #F9FAFB; color: #111827; }"
    "window.elanpress-window .enroll-footer { background: #FFFFFF; border-top: 1px solid #E5E7EB;"
    " padding: 12px 20px; min-height: 31px; }"
    "window.elanpress-window .footer-label { color: #6B7280; font-size: 12px; }"
    "window.elanpress-window button { background: #FFFFFF; background-image: none; color: #1F2937;"
    " border: 1px solid #D1D5DB; border-radius: 6px; padding: 6px 14px; min-height: 16px;"
    " box-shadow: none; text-shadow: none; font-size: 13px; }"
    "window.elanpress-window button:hover { background: #F3F4F6; }"
    "window.elanpress-window button.suggested-action { background: #0067C0;"
    " border-color: #0067C0; color: #FFFFFF; }"
    "window.elanpress-window button.suggested-action:hover { background: #005A9E; border-color: #005A9E; }"
    "window.elanpress-window button:disabled { opacity: 0.45; }");
  g_object_set (gtk_settings_get_default (), "gtk-application-prefer-dark-theme", FALSE, NULL);
  gtk_style_context_add_provider_for_display (gtk_widget_get_display (GTK_WIDGET (a->window)),
                                             GTK_STYLE_PROVIDER (css), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
  gtk_window_set_title (a->window, a->demo ? "ELAN Fingerprint - Simulation" : "ELAN Fingerprint - Isolated Test");
  gtk_window_set_default_size (a->window, 520, 560);
  GtkWidget *box = gtk_box_new (GTK_ORIENTATION_VERTICAL, 0);
  a->canvas = gtk_drawing_area_new ();
  gtk_drawing_area_set_content_width (GTK_DRAWING_AREA (a->canvas), 520);
  gtk_drawing_area_set_content_height (GTK_DRAWING_AREA (a->canvas), 504);
  gtk_widget_set_hexpand (a->canvas, TRUE);
  gtk_widget_set_vexpand (a->canvas, TRUE);
  gtk_drawing_area_set_draw_func (GTK_DRAWING_AREA (a->canvas), draw_cb, a, NULL);
  gtk_widget_add_tick_callback (a->canvas, animate_cb, &a->state, NULL);
  gtk_box_append (GTK_BOX (box), a->canvas);
  GtkWidget *bar = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 8);
  gtk_widget_add_css_class (bar, "enroll-footer");
  g_autofree char *footer_text = g_strdup_printf ("%s · Isolated test", a->finger_name);
  GtkWidget *label = gtk_label_new (footer_text);
  gtk_widget_add_css_class (label, "footer-label");
  gtk_widget_set_hexpand (label, TRUE);
  gtk_widget_set_halign (label, GTK_ALIGN_START);
  gtk_box_append (GTK_BOX (bar), label);
  a->verify_button = gtk_button_new_with_label ("Test Verify");
  a->enroll_button = gtk_button_new_with_label ("Re-enroll");
  GtkWidget *cancel = gtk_button_new_with_label ("Close");
  gtk_widget_add_css_class (a->verify_button, "suggested-action");
  gtk_box_append (GTK_BOX (bar), a->enroll_button);
  gtk_box_append (GTK_BOX (bar), a->verify_button);
  gtk_box_append (GTK_BOX (bar), cancel);
  gtk_box_append (GTK_BOX (box), bar);
  gtk_window_set_child (a->window, box);
  g_signal_connect (a->window, "close-request", G_CALLBACK (window_close_cb), a);
  g_signal_connect (cancel, "clicked", G_CALLBACK (cancel_cb), a);
  g_signal_connect (a->verify_button, "clicked", G_CALLBACK (verify_clicked), a);
  g_signal_connect (a->enroll_button, "clicked", G_CALLBACK (enroll_clicked), a);
  a->sigint = g_unix_signal_add (SIGINT, signal_cb, a);
  a->sigterm = g_unix_signal_add (SIGTERM, signal_cb, a);
  a->timer = g_timeout_add (100, tick_cb, a);
  redraw (a);
  gtk_window_present (a->window);
  if (a->demo) {
    start_action (a, FALSE);
    return;
  }
  /* The ONLY enumeration path. Neither --demo-* branch constructs a context. */
  a->context = fp_context_new ();
  GPtrArray *devices = fp_context_get_devices (a->context);
  for (guint i = 0; i < devices->len; i++) {
    FpDevice *device = g_ptr_array_index (devices, i);
    if (g_str_equal (fp_device_get_driver (device), "elanpress")) {
      a->device = g_object_ref (device);
      break;
    }
  }
  if (!a->device) {
    show_error (a, "No elanpress device available. Check the per-device USB ACL.");
    return;
  }
  g_signal_connect (a->device, "notify::finger-status", G_CALLBACK (finger_cb), a);
  gui_state_begin_prepare (&a->state, a->verify_first);
  a->cancel = g_cancellable_new ();
  a->busy = TRUE;
  redraw (a);
  fp_device_open (a->device, a->cancel, opened_cb, a);
}

int
main (int argc, char **argv)
{
  g_autofree char *finger_name = NULL, *storage = NULL, *demo_png = NULL, *demo_outer_png = NULL, *demo_retry_png = NULL, *demo_complete_png = NULL;
  g_autofree char *export_fp3 = NULL, *validate_fp3 = NULL;
  gboolean verify = FALSE, demo_window = FALSE;
  g_autoptr(GError) error = NULL;
  GOptionEntry options[] = {
    {"finger", 0, 0, G_OPTION_ARG_STRING, &finger_name, "Finger: left/right-thumb/index/middle/ring/little (default right-middle)", "NAME"},
    {"storage", 0, 0, G_OPTION_ARG_FILENAME, &storage, "Variant dictionary (private/ in repo; installed: XDG application data)", "PATH"},
    {"export-fp3", 0, 0, G_OPTION_ARG_FILENAME, &export_fp3, "Export validated fprintd FP3 bytes; no display or USB", "OUTPUT_PATH"},
    {"validate-fp3", 0, 0, G_OPTION_ARG_FILENAME, &validate_fp3, "Validate FP3 metadata; no display or USB", "FILE"},
    {"verify", 0, 0, G_OPTION_ARG_NONE, &verify, "Test a saved print without system authentication", NULL},
    {"demo-render", 0, 0, G_OPTION_ARG_FILENAME, &demo_png, "Render synthetic coverage PNG without GTK display or USB", "PNG_PATH"},
    {"demo-render-outer", 0, 0, G_OPTION_ARG_FILENAME, &demo_outer_png, "Render synthetic outer-edge PNG without GTK display or USB", "PNG_PATH"},
    {"demo-render-retry", 0, 0, G_OPTION_ARG_FILENAME, &demo_retry_png, "Render synthetic retry PNG without GTK display or USB", "PNG_PATH"},
    {"demo-render-complete", 0, 0, G_OPTION_ARG_FILENAME, &demo_complete_png, "Render synthetic completed PNG without GTK display or USB", "PNG_PATH"},
    {"demo-window", 0, 0, G_OPTION_ARG_NONE, &demo_window, "Simulated enrollment window; no USB or storage access", NULL},
    {NULL, 0, 0, 0, NULL, NULL, NULL}
  };
  g_autoptr(GOptionContext) options_ctx = g_option_context_new ("- guided, isolated ELAN enrollment and verification");
  g_option_context_add_main_entries (options_ctx, options, NULL);
  if (!g_option_context_parse (options_ctx, &argc, &argv, &error)) {
    g_printerr ("%s\n", error->message);
    return 2;
  }
  if (argc != 1 ||
      ((!!verify + !!export_fp3 + !!validate_fp3 + !!demo_png + !!demo_outer_png + !!demo_retry_png + !!demo_complete_png + !!demo_window) > 1)) {
    g_printerr ("Choose enrollment, --verify, --export-fp3 OUTPUT, --validate-fp3 FILE, or one --demo-* mode. See --help.\n");
    return 2;
  }
  if (geteuid () == 0) {
    g_printerr ("Refusing root; run as your ordinary user.\n");
    return 1;
  }
  umask (0077);
  if (!finger_name)
    finger_name = g_strdup ("right-middle");
  if (!storage)
    storage = gui_storage_default_path ();
  static const char *const fingers[] = {
    "left-thumb", "left-index", "left-middle", "left-ring", "left-little",
    "right-thumb", "right-index", "right-middle", "right-ring", "right-little"
  };
  FpFinger finger = FP_FINGER_UNKNOWN;
  for (guint i = 0; i < G_N_ELEMENTS (fingers); i++)
    if (g_str_equal (finger_name, fingers[i]))
      finger = i + 1;
  if (finger == FP_FINGER_UNKNOWN) {
    g_printerr ("Unknown finger name; see --help.\n");
    return 2;
  }
  if (export_fp3) {
    gsize bytes = 0;
    g_autofree char *username = NULL;
    if (!gui_storage_export_fp3 (storage, finger, export_fp3, &bytes, &username, &error)) {
      g_printerr ("Export failed: %s\n", error->message);
      return 1;
    }
    g_print ("driver=elanpress device_id=0 finger_hex=%x username=%s bytes=%" G_GSIZE_FORMAT " path=%s\n",
             finger, username, bytes, export_fp3);
    return 0;
  }
  if (validate_fp3) {
    if (!gui_fp3_validate_file (validate_fp3, finger, &error)) {
      g_printerr ("Invalid FP3: %s\n", error->message);
      return 1;
    }
    return 0;
  }
  App a = {.storage = storage, .finger_name = finger_name, .finger = finger,
           .demo = demo_window, .verify_first = verify};
  gui_state_init (&a.state, finger_name, 0);
  if (demo_png || demo_outer_png || demo_retry_png || demo_complete_png) {
    gui_demo_state (&a.state, finger_name, demo_complete_png ? 17 : demo_outer_png || demo_retry_png ? 11 : 3);
    if (demo_retry_png) {
      static const char *const tokens[] = {"center", "up", "up-right", "right", "down-right", "down", "down-left", "left", "up-left"};
      g_autofree char *message = g_strdup_printf (
        "Already scanned — shift further or tilt finger toward the highlighted area [guidance=%s reason=duplicate]",
        tokens[MIN ((guint) a.state.next_guidance, 8u)]);
      gui_state_apply_retry_message (&a.state, message);
      gui_state_apply_finger_status (&a.state, FP_FINGER_STATUS_NEEDED);
    }
    a.state.retry_us = 0; /* Static previews show settled feedback, not a shaken pose. */
    cairo_status_t status = gui_render_to_png (demo_png ? demo_png : demo_outer_png ? demo_outer_png : demo_retry_png ? demo_retry_png : demo_complete_png, 520, 504, &a.state);
    if (status != CAIRO_STATUS_SUCCESS)
      g_printerr ("PNG render failed: %s\n", cairo_status_to_string (status));
    return status == CAIRO_STATUS_SUCCESS ? 0 : 1;
  }
  if (!demo_window && !gui_storage_validate (storage, &error)) {
    g_printerr ("Unsafe storage: %s\n", error->message);
    return 1;
  }
  g_setenv ("FP_DRIVERS_ALLOWLIST", "elanpress", TRUE);
  a.app = gtk_application_new ("org.elanpress.EnrollGui", G_APPLICATION_NON_UNIQUE);
  g_signal_connect (a.app, "activate", G_CALLBACK (activate_cb), &a);
  int status = g_application_run (G_APPLICATION (a.app), 1, argv);
  g_clear_handle_id (&a.timer, g_source_remove);
  g_clear_handle_id (&a.sigint, g_source_remove);
  g_clear_handle_id (&a.sigterm, g_source_remove);
  if (a.device)
    g_signal_handlers_disconnect_by_data (a.device, &a);
  g_clear_object (&a.saved);
  g_clear_object (&a.cancel);
  g_clear_object (&a.device);
  g_clear_object (&a.context);
  g_clear_object (&a.app);
  return status;
}
