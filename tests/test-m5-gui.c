/* SPDX-License-Identifier: LGPL-2.1-or-later */
/* Drive the actual installed-mode widgets on a private Broadway display. */
#define main gui_main
#include "main.c"
#undef main

static gboolean center, edge, retry, full, place, lift;

static void
observe (FprintdClient *client, const char *event, GVariant *data, gpointer user_data)
{
  App *a = user_data;
  system_event (client, event, data, a);
  const GuiState *s = &a->state;
  if (g_str_equal (event, "coverage")) {
    g_assert_cmpint (s->phase, ==, GUI_PHASE_ENROLLING);
    g_assert_cmpuint (gui_state_coverage_percent (s), <, 100);
    center |= s->sector_fill[0] > 0 && gui_state_coverage_step (s) == 1;
    edge |= gui_state_coverage_step (s) == 2 && s->next_guidance > GUI_GUIDANCE_CENTER &&
            s->next_guidance < GUI_GUIDANCE_COMPLETE;
    full |= gui_state_lit_zones (s) == 5;
  } else if (g_str_equal (event, "retry")) {
    retry |= s->retry_active && s->retry_reason == GUI_RETRY_LOW_CONTACT;
  } else if (g_str_equal (event, "finger")) {
    place |= s->finger_prompt == GUI_FINGER_PLACE;
    lift |= s->finger_prompt == GUI_FINGER_LIFT;
  }
}

static void
click (App *a, GtkWidget *button, GuiPhase expected)
{
  g_assert_true (gtk_widget_is_sensitive (button));
  g_signal_emit_by_name (button, "clicked");
  g_assert_false (gtk_widget_is_sensitive (a->selector));
  while (a->busy) {
    g_main_context_iteration (NULL, TRUE);
    if (a->cancel && !g_cancellable_is_cancelled (a->cancel)) {
      g_assert_cmpint (expected, ==, GUI_PHASE_READY);
      g_cancellable_cancel (a->cancel); /* Keep existing */
    }
  }
  if (a->state.phase != expected)
    g_error ("Unexpected phase %d: %s", a->state.phase, a->state.detail);
  g_assert_null (a->saved);
  g_assert_null (a->device);
  g_assert_null (a->context);
}

int
main (int argc, char **argv)
{
  const char *address = g_getenv ("DBUS_SYSTEM_BUS_ADDRESS");
  if (argc != 2 || geteuid () == 0 || !address ||
      !g_str_has_prefix (address, "unix:path=/tmp/dbusmock_data_") ||
      g_strcmp0 (address, g_getenv ("M5_PRIVATE_BUS")) != 0)
    return 2;
  gtk_init ();
  App a = {.finger_name = "left-thumb", .finger = FP_FINGER_LEFT_THUMB};
  a.app = gtk_application_new ("org.elanpress.Test", G_APPLICATION_NON_UNIQUE);
  g_assert_true (g_application_register (G_APPLICATION (a.app), NULL, NULL));
  a.client = fprintd_client_new (observe, &a);
  activate_cb (a.app, &a);
  gtk_drop_down_set_selected (GTK_DROP_DOWN (a.selector), FP_FINGER_RIGHT_MIDDLE - 1);
  g_assert_cmpstr (a.finger_name, ==, "right-middle");
  if (g_str_equal (argv[1], "denied")) {
    click (&a, a.enroll_button, GUI_PHASE_ERROR);
    g_assert_nonnull (strstr (a.state.detail, "Permission denied"));
    g_print ("PASS: GUI reports denied enrollment\n");
  } else {
    g_assert_cmpstr (argv[1], ==, "enroll");
    click (&a, a.enroll_button, GUI_PHASE_ENROLL_COMPLETE);
    g_assert_true (center && edge && full);
    g_assert_true (retry);
    g_assert_true (place && lift);
    g_assert_cmpuint (gui_state_coverage_percent (&a.state), ==, 100);
    click (&a, a.enroll_button, GUI_PHASE_READY);
    click (&a, a.verify_button, GUI_PHASE_VERIFY_MATCH);
    g_print ("PASS: GTK enrollment, place/lift, retry, center/edge coverage, keep existing and verify\n");
  }
  request_stop (&a);
  fprintd_client_free (a.client);
  g_object_unref (a.app);
  return 0;
}
