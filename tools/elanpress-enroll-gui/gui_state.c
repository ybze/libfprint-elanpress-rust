/* SPDX-License-Identifier: LGPL-2.1-or-later */
#include "gui_state.h"
#include <math.h>
#include <string.h>

static const char *const labels[] = {
  "Center", "Up", "Up-Right", "Right", "Down-Right", "Down", "Down-Left", "Left", "Up-Left", "Complete"
};
static const char *const tokens[] = {
  "center", "up", "up-right", "right", "down-right", "down", "down-left", "left", "up-left"
};

const char *
gui_guidance_label (GuiGuidance guidance)
{
  return (guint) guidance < G_N_ELEMENTS (labels) ? labels[guidance] : labels[0];
}

gboolean
gui_state_coverage_driven (const GuiState *s)
{
  return s->target_stages == 0 || s->target_stages == 100;
}

guint
gui_state_lit_zones (const GuiState *s)
{
  return elanpress_lit_zones (s->sector_fill, s->accepted_stages);
}

guint
gui_state_coverage_percent (const GuiState *s)
{
  return elanpress_coverage_percent_values (s->sector_fill, s->accepted_stages,
                                           s->phase == GUI_PHASE_ENROLL_COMPLETE);
}

double
gui_state_progress_fraction (const GuiState *s)
{
  double target = gui_state_coverage_driven (s) ? gui_state_coverage_percent (s) / 100. :
                  CLAMP ((double) s->accepted_stages / MAX (1u, s->target_stages), 0., 1.);
  double t = s->progress_us ? CLAMP ((g_get_monotonic_time () - s->progress_us) / 350000., 0., 1.) : 1.;
  return s->progress_from + (target - s->progress_from) * t * t * (3 - 2 * t);
}

guint
gui_state_coverage_step (const GuiState *s)
{
  if (s->sector_fill[0] < .99)
    return 1;
  return 2;
}

void
gui_state_enroll_complete (GuiState *s)
{
  s->progress_from = gui_state_progress_fraction (s);
  s->progress_us = g_get_monotonic_time ();
  s->phase = GUI_PHASE_ENROLL_COMPLETE;
  s->finger_prompt = GUI_FINGER_NONE;
  s->next_guidance = GUI_GUIDANCE_COMPLETE;
  s->retry_active = FALSE;
  s->retry_reason = GUI_RETRY_NONE;
  gboolean full = gui_state_lit_zones (s) == 5;
  g_strlcpy (s->headline, "All set!", sizeof s->headline);
  gboolean capped = gui_state_coverage_driven (s) && !full;
  g_strlcpy (s->detail, capped ?
             "Enrollment limit reached. Test your fingerprint or re-enroll for better coverage." :
             "Your fingerprint is ready. Click Test Verify below to try it.", sizeof s->detail);
}

static void
enrollment_hint (GuiState *s)
{
  gboolean center = gui_state_coverage_driven (s) ? s->sector_fill[0] < .99 : s->accepted_stages < 3;
  g_strlcpy (s->headline, center ? (s->accepted_stages == 0 ? "Touch the fingerprint sensor" :
             "Lift and touch again") : "Now try another angle", sizeof s->headline);
  g_strlcpy (s->detail, center ? "Rest the center of your finger naturally, then lift." :
             "Shift or tilt your finger toward the highlighted edge.", sizeof s->detail);
}

void
gui_state_begin_prepare (GuiState *s, gboolean verifying)
{
  s->phase = GUI_PHASE_PREPARING;
  s->preparing_verify = verifying;
  s->finger_prompt = GUI_FINGER_NONE;
  s->retry_active = FALSE;
  s->retry_reason = GUI_RETRY_NONE;
  g_strlcpy (s->headline, verifying ? "Touch the sensor to test" : "Preparing sensor", sizeof s->headline);
  g_strlcpy (s->detail, verifying ? "Rest your enrolled finger on the sensor." :
             "Keep your finger off the sensor for a moment.", sizeof s->detail);
}

void
gui_state_init (GuiState *s, const char *finger_name, uint32_t target_stages)
{
  memset (s, 0, sizeof *s);
  s->target_stages = target_stages == 100 ? 0 : target_stages;
  g_strlcpy (s->finger_name, finger_name ? finger_name : "right-middle", sizeof s->finger_name);
  gui_state_begin_prepare (s, FALSE);
}

static void
begin_progress (GuiState *s)
{
  s->progress_from = gui_state_progress_fraction (s);
  s->progress_us = g_get_monotonic_time ();
  s->phase = GUI_PHASE_ENROLLING;
  s->retry_active = FALSE;
  s->retry_reason = GUI_RETRY_NONE;
  s->retry_border = FALSE;
  s->feedback_us = g_get_monotonic_time ();
}

static void
finish_progress (GuiState *s)
{
  s->finger_prompt = GUI_FINGER_LIFT;
  enrollment_hint (s);
  if (s->next_guidance == GUI_GUIDANCE_COMPLETE)
    g_strlcpy (s->detail, "Lift finger. Finishing and securely saving your print...", sizeof s->detail);
}

/* fprintd passes a snapshot, not a delta. Never infer progress from stage-passed:
 * that signal also fires after the initial duplicate check. */
void
gui_state_apply_coverage (GuiState *s, guint accepted, GuiGuidance guidance, const double sectors[9])
{
  begin_progress (s);
  s->accepted_stages = accepted;
  s->next_guidance = guidance;
  memcpy (s->sector_fill, sectors, sizeof s->sector_fill);
  finish_progress (s);
}

void
gui_state_apply_progress_print (GuiState *s, int completed_stages, FpPrint *print)
{
  g_autoptr(GVariant) data = NULL;
  begin_progress (s);
  if (!gui_state_coverage_driven (s))
    s->accepted_stages = MIN ((guint) MAX (0, completed_stages), s->target_stages);
  if (print) {
    FpImage *image = fp_print_get_image (print);
    if (image && fp_image_get_width (image) == 80 && fp_image_get_height (image) == 48) {
      gsize len = 0;
      const guchar *pixels = fp_image_get_data (image, &len);
      if (pixels && len == sizeof s->coverage_grid)
        memcpy (s->coverage_grid, pixels, len);
    }
    g_object_get (print, "fpi-data", &data, NULL);
  }
  if (data && g_variant_is_of_type (data, G_VARIANT_TYPE ("(uuuyddd(ddddddddd))"))) {
    guint32 outcome, accepted, target;
    guchar guidance;
    double x, y, angle;
    g_autoptr(GVariant) sectors = NULL;
    g_variant_get (data, "(uuuyddd@(ddddddddd))", &outcome, &accepted, &target,
                   &guidance, &x, &y, &angle, &sectors);
    /* Telemetry is diagnostic, never a matching or persistence decision. */
    (void) outcome;
    if (target == 0) {
      s->target_stages = 0;
      s->accepted_stages = MIN (accepted, COVERAGE_MAX_PATCHES);
    } else if (target <= 28) {
      s->target_stages = target;
      s->accepted_stages = MIN (accepted, target);
    }
    if (guidance <= GUI_GUIDANCE_COMPLETE)
      s->next_guidance = guidance;
    s->has_last_pose = isfinite (x) && isfinite (y) && isfinite (angle) &&
                       fabs (x) <= 320 && fabs (y) <= 192 && fabs (angle) <= 360;
    if (s->has_last_pose) {
      s->last_x = x;
      s->last_y = y;
      s->last_angle_deg = angle;
    }
    for (guint i = 0; i < 9; i++) {
      double value;
      g_variant_get_child (sectors, i, "d", &value);
      s->sector_fill[i] = isfinite (value) ? CLAMP (value, 0., 1.) : 0.;
    }
  }
  finish_progress (s);
}

static GuiRetryReason
retry_reason (const char *token)
{
  static const char *const reasons[] = {"duplicate", "low-contact", "too-short", "blurry"};
  for (guint i = 0; i < G_N_ELEMENTS (reasons); i++)
    if (g_str_equal (token, reasons[i]))
      return GUI_RETRY_DUPLICATE + i;
  return GUI_RETRY_OTHER;
}

static void
show_retry (GuiState *s, const char *clean)
{
  static const char *const headlines[] = {
    "Try again", "Move your finger slightly", "Press a bit firmer",
    "Hold a moment longer", "Hold your finger still", "Try again"
  };
  static const char *const details[] = {
    "", "That area is already captured — shift further toward the highlighted edge.",
    "Cover more of the sensor surface with your fingertip.",
    "Rest your finger steady for about half a second.",
    "Keep your finger steady until prompted to lift.", ""
  };
  s->retry_count++;
  s->retry_active = TRUE;
  s->retry_border = TRUE;
  s->retry_us = g_get_monotonic_time ();
  s->feedback_us = s->retry_us;
  s->finger_prompt = s->finger_prompt == GUI_FINGER_HOLD || s->finger_prompt == GUI_FINGER_LIFT ?
                     GUI_FINGER_LIFT : GUI_FINGER_PLACE;
  g_strlcpy (s->headline, headlines[s->retry_reason], sizeof s->headline);
  g_strlcpy (s->detail, *details[s->retry_reason] ? details[s->retry_reason] :
             *clean ? clean : "Lift finger, then press steadily again.", sizeof s->detail);
  const char *invalid;
  if (!g_utf8_validate (s->detail, -1, &invalid))
    s->detail[invalid - s->detail] = '\0'; /* Never cut a UTF-8 character in half. */
}

void
gui_state_apply_retry (GuiState *s, GuiGuidance guidance, const char *reason)
{
  s->next_guidance = guidance;
  s->retry_reason = retry_reason (reason);
  show_retry (s, g_str_equal (reason, "no-overlap") ? "Move closer to the highlighted area." : "");
}

void
gui_state_apply_retry_message (GuiState *s, const char *raw_message)
{
  g_autofree char *clean = g_utf8_make_valid (raw_message ? raw_message : "Try again with a steady press.", -1);
  g_strchomp (clean);
  char *tag = g_strrstr (clean, "[guidance=");
  s->retry_reason = GUI_RETRY_OTHER;
  if (tag) {
    char *end = strchr (tag, ']');
    if (end && end[1] == '\0') {
      *end = '\0';
      g_auto(GStrv) fields = g_strsplit_set (tag + 1, " \t", -1);
      for (guint j = 0; fields[j]; j++) {
        if (g_str_has_prefix (fields[j], "guidance=")) {
          for (guint i = 0; i < G_N_ELEMENTS (tokens); i++)
            if (g_str_equal (fields[j] + strlen ("guidance="), tokens[i]))
              s->next_guidance = i;
        } else if (g_str_has_prefix (fields[j], "reason="))
          s->retry_reason = retry_reason (fields[j] + strlen ("reason="));
      }
      *tag = '\0';
      g_strchomp (clean);
    }
  }
  show_retry (s, clean);
}

void
gui_state_apply_finger_status (GuiState *s, FpFingerStatusFlags status)
{
  if (s->phase == GUI_PHASE_PREPARING && (status & FP_FINGER_STATUS_NEEDED)) {
    s->phase = s->preparing_verify ? GUI_PHASE_VERIFYING : GUI_PHASE_ENROLLING;
    if (s->preparing_verify) {
      g_strlcpy (s->headline, "Touch the sensor to test", sizeof s->headline);
      g_strlcpy (s->detail, "Rest your enrolled finger on the sensor.", sizeof s->detail);
    } else
      enrollment_hint (s);
  }
  if (s->phase != GUI_PHASE_ENROLLING && s->phase != GUI_PHASE_VERIFYING &&
      s->phase != GUI_PHASE_READY && s->phase != GUI_PHASE_PREPARING) {
    s->finger_prompt = GUI_FINGER_NONE;
    return;
  }
  /* Clear only the transient border after lift. Keep the retry explanation
   * and amber target until the NEXT completed press replaces them. */
  if (status == FP_FINGER_STATUS_NEEDED)
    s->retry_border = FALSE;
  if (status & FP_FINGER_STATUS_PRESENT)
    s->finger_prompt = (status & FP_FINGER_STATUS_NEEDED) ? GUI_FINGER_HOLD : GUI_FINGER_LIFT;
  else
    s->finger_prompt = (status & FP_FINGER_STATUS_NEEDED) ? GUI_FINGER_PLACE : GUI_FINGER_NONE;
}
