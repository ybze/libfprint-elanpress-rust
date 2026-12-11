/* SPDX-License-Identifier: LGPL-2.1-or-later */
#include "gui_render.h"
#include <pango/pangocairo.h>
#include <math.h>

#define PI G_PI

static void
color (cairo_t *cr, guint rgb, double alpha)
{
  cairo_set_source_rgba (cr, ((rgb >> 16) & 255) / 255., ((rgb >> 8) & 255) / 255., (rgb & 255) / 255., alpha);
}

static void
rounded (cairo_t *cr, double x, double y, double w, double h, double r)
{
  cairo_new_sub_path (cr);
  cairo_arc (cr, x + w - r, y + r, r, -PI / 2, 0);
  cairo_arc (cr, x + w - r, y + h - r, r, 0, PI / 2);
  cairo_arc (cr, x + r, y + h - r, r, PI / 2, PI);
  cairo_arc (cr, x + r, y + r, r, PI, 3 * PI / 2);
  cairo_close_path (cr);
}

static void
text (cairo_t *cr, double x, double y, int width, const char *value, int size, gboolean bold, guint rgb)
{
  g_autoptr(PangoLayout) layout = pango_cairo_create_layout (cr);
  PangoFontDescription *font = pango_font_description_new ();
  pango_font_description_set_family (font, "Sans");
  pango_font_description_set_absolute_size (font, size * PANGO_SCALE);
  pango_font_description_set_weight (font, bold ? PANGO_WEIGHT_SEMIBOLD : PANGO_WEIGHT_NORMAL);
  pango_layout_set_font_description (layout, font);
  pango_font_description_free (font);
  pango_layout_set_text (layout, value, -1);
  pango_layout_set_width (layout, width * PANGO_SCALE);
  if (y >= 470) {
    pango_layout_set_wrap (layout, PANGO_WRAP_WORD_CHAR);
    pango_layout_set_height (layout, -2); /* Retry reasons remain readable, not ellipsized. */
  } else {
    pango_layout_set_single_paragraph_mode (layout, TRUE);
    pango_layout_set_ellipsize (layout, PANGO_ELLIPSIZE_END);
  }
  color (cr, rgb, 1);
  cairo_move_to (cr, x, y);
  pango_cairo_show_layout (cr, layout);
  cairo_new_path (cr); /* Pango's move_to must not join the next coverage arc. */
}

static void
heatmap (cairo_t *cr, const GuiState *s)
{
  /* Rust canvas: 320x192, four canvas pixels per cell, origin at center.
   * Cairo bilinear interpolation preserves all 80x48 telemetry cells.
   */
  cairo_surface_t *heat = cairo_image_surface_create (CAIRO_FORMAT_ARGB32, 80, 48);
  unsigned char *bytes = cairo_image_surface_get_data (heat);
  int stride = cairo_image_surface_get_stride (heat);
  for (int y = 0; y < 48; y++) {
    guint32 *row = (guint32 *) (bytes + y * stride);
    for (int x = 0; x < 80; x++) {
      guint v = s->coverage_grid[y * 80 + x];
      guint a = v ? 35 + v * 160 / 255 : 0;
      /* Premultiplied ARGB32. Reinforced cells are brighter and more cyan. */
      guint r = (20 + v / 3) * a / 255, g = (155 + v / 3) * a / 255, b = (200 + v / 5) * a / 255;
      row[x] = (a << 24) | (r << 16) | (g << 8) | b;
    }
  }
  cairo_surface_mark_dirty (heat);
  cairo_save (cr);
  cairo_translate (cr, -120, -72);
  cairo_scale (cr, 3, 3);
  cairo_set_source_surface (cr, heat, 0, 0);
  cairo_pattern_set_filter (cairo_get_source (cr), CAIRO_FILTER_BILINEAR);
  cairo_pattern_set_extend (cairo_get_source (cr), CAIRO_EXTEND_PAD);
  cairo_rectangle (cr, 0, 0, 80, 48);
  cairo_fill (cr);
  cairo_restore (cr);
  cairo_surface_destroy (heat);
}

static void
finger (cairo_t *cr, const GuiState *s)
{
  rounded (cr, -126, -88, 252, 176, 78);
  color (cr, 0x101e30, 1);
  cairo_fill_preserve (cr);
  color (cr, 0x64748b, .65);
  cairo_set_line_width (cr, 1.2);
  cairo_stroke (cr);
  cairo_save (cr);
  rounded (cr, -125, -87, 250, 174, 77);
  cairo_clip (cr);
  for (int i = 0; i < 12; i++) {
    cairo_save (cr);
    cairo_scale (cr, 1.38, 1);
    cairo_arc (cr, 0, 0, 12 + i * 7, .15, 2 * PI - .15);
    color (cr, 0x71869e, .18);
    cairo_set_line_width (cr, .8);
    cairo_stroke (cr);
    cairo_restore (cr);
  }
  cairo_restore (cr); /* Clip only decorative ridges, NEVER telemetry/pose. */
  rounded (cr, -120, -72, 240, 144, 0);
  color (cr, 0x64748b, .35);
  cairo_set_line_width (cr, 1);
  cairo_stroke (cr);
  heatmap (cr, s);
  if (s->has_last_pose) {
    cairo_save (cr);
    cairo_scale (cr, .75, .75);
    cairo_translate (cr, s->last_x, s->last_y);
    cairo_rotate (cr, s->last_angle_deg * PI / 180);
    rounded (cr, -75, -26, 150, 52, 5);
    color (cr, 0x67e8f9, .15);
    cairo_fill_preserve (cr);
    color (cr, 0xa5f3fc, .95);
    cairo_set_line_width (cr, 1.6);
    cairo_stroke (cr);
    cairo_restore (cr);
  }
}

static void
coverage (cairo_t *cr, const GuiState *s, guint accent)
{
  static const char *const compass[] = {"N", "NE", "E", "SE", "S", "SW", "W", "NW"};
  for (guint i = 1; i < 9; i++) {
    double a = -PI / 2 + (i - 1) * PI / 4;
    double fill = CLAMP (s->sector_fill[i], 0., 1.);
    cairo_set_line_width (cr, 9);
    cairo_arc (cr, 0, 0, 126, a - .30, a + .30);
    color (cr, 0x334155, .65);
    cairo_stroke (cr);
    cairo_set_line_width (cr, 16);
    cairo_arc (cr, 0, 0, 126, a - .30, a + .30);
    color (cr, 0x2dd4bf, fill * .16);
    cairo_stroke (cr);
    cairo_set_line_width (cr, 7);
    cairo_arc (cr, 0, 0, 126, a - .30, a + .30);
    color (cr, 0x2dd4bf, .08 + fill * .85);
    cairo_stroke (cr);
    if (fill > 0) {
      cairo_set_line_width (cr, 1.4);
      cairo_arc (cr, 0, 0, 133, a - .30, a - .30 + .60 * fill);
      color (cr, 0x99f6e4, .8);
      cairo_stroke (cr);
    }
    text (cr, cos (a) * 160 - 12, sin (a) * 156 - 7, 30, compass[i - 1], 10, TRUE, 0x94a3b8);
  }
  /* Center is the ninth zone, visible independently of the outer sectors. */
  cairo_arc (cr, 0, 0, 23, 0, 2 * PI);
  color (cr, 0x2dd4bf, .10 + .25 * CLAMP (s->sector_fill[0], 0., 1.));
  cairo_fill_preserve (cr);
  color (cr, 0x5eead4, .6);
  cairo_set_line_width (cr, 1.5);
  cairo_stroke (cr);
  if (s->sector_fill[0] > 0) {
    cairo_arc (cr, 0, 0, 27, -PI / 2, -PI / 2 + 2 * PI * CLAMP (s->sector_fill[0], 0., 1.));
    cairo_stroke (cr);
  }
  if (s->phase == GUI_PHASE_VERIFY_MATCH || s->next_guidance == GUI_GUIDANCE_COMPLETE) {
    cairo_arc (cr, 84, -70, 22, 0, 2 * PI);
    color (cr, 0x059669, 1);
    cairo_fill (cr);
    color (cr, 0xecfdf5, 1);
    cairo_set_line_width (cr, 3);
    cairo_move_to (cr, 74, -70);
    cairo_line_to (cr, 81, -63);
    cairo_line_to (cr, 95, -78);
    cairo_stroke (cr);
  }
  if (s->phase == GUI_PHASE_VERIFY_NO_MATCH || s->phase == GUI_PHASE_ERROR || s->retry_border) {
    cairo_arc (cr, 0, 0, 138, 0, 2 * PI);
    color (cr, accent, .8);
    cairo_set_line_width (cr, 2);
    cairo_stroke (cr);
  }
  /* Retry feedback must NEVER hide the target uncovered map zone. */
  if (s->next_guidance == GUI_GUIDANCE_CENTER) {
    /* Animation uses only monotonic time, leaving GuiState GTK-free. */
    double pulse = .5 + .5 * sin (g_get_monotonic_time () / 450000.);
    cairo_arc (cr, 0, 0, 32 + 5 * pulse, 0, 2 * PI);
    color (cr, accent, .35 + .4 * pulse);
    cairo_set_line_width (cr, 2);
    cairo_stroke (cr);
  } else if (s->next_guidance <= GUI_GUIDANCE_UP_LEFT) {
    double a = -PI / 2 + (s->next_guidance - 1) * PI / 4;
    cairo_arc (cr, 0, 0, 138, a - .27, a + .27);
    color (cr, accent, .12);
    cairo_set_line_width (cr, 13);
    cairo_stroke (cr);
    cairo_arc (cr, 0, 0, 138, a - .27, a + .27);
    color (cr, accent, 1);
    cairo_set_line_width (cr, 2.5);
    cairo_stroke (cr);
    cairo_save (cr);
    cairo_rotate (cr, a);
    /* A zone marker, not an outward physical-motion arrow. */
    cairo_arc (cr, 112, 0, 3.5, 0, 2 * PI);
    cairo_fill (cr);
    cairo_move_to (cr, 127, -4);
    cairo_line_to (cr, 121, 0);
    cairo_line_to (cr, 127, 4);
    cairo_stroke (cr);
    cairo_restore (cr);
  }
  double age = (g_get_monotonic_time () - s->feedback_us) / 1000000.;
  if (s->feedback_us && age >= 0 && age < .65) {
    cairo_arc (cr, 0, 0, 139 + 10 * age / .65, 0, 2 * PI);
    color (cr, accent, (1 - age / .65) * .8);
    cairo_set_line_width (cr, 3);
    cairo_stroke (cr);
  }
}

void
gui_render_canvas (cairo_t *cr, int width, int height, const GuiState *s)
{
  double scale = MIN (width / 640., height / 520.);
  guint accent = s->phase == GUI_PHASE_ERROR || s->phase == GUI_PHASE_VERIFY_NO_MATCH ? 0xfb7185 :
                 s->retry_active ? 0xfbbf24 : 0x22d3ee;
  char progress[80];
  const char *pill = "CONNECTING";
  color (cr, 0x0b1120, 1);
  cairo_paint (cr);
  if (scale <= 0)
    return;
  cairo_save (cr);
  cairo_translate (cr, (width - 640 * scale) / 2, (height - 520 * scale) / 2);
  cairo_scale (cr, scale, scale);
  rounded (cr, 12, 12, 616, 496, 20);
  color (cr, 0x111827, 1);
  cairo_fill (cr);
  gboolean verifying = s->phase == GUI_PHASE_VERIFYING || s->phase == GUI_PHASE_VERIFY_MATCH || s->phase == GUI_PHASE_VERIFY_NO_MATCH;
  text (cr, 32, 25, 430, verifying ? "Test your fingerprint" : "Set up your fingerprint", 24, TRUE, 0xf1f5f9);
  g_autofree char *subtitle = g_strdup_printf ("%s  /  ELAN press sensor", s->finger_name);
  text (cr, 33, 59, 430, subtitle, 13, FALSE, 0x94a3b8);
  text (cr, 490, 32, 112, "ISOLATED TEST", 11, TRUE, 0x5eead4);
  cairo_save (cr);
  cairo_translate (cr, 320, 225);
  finger (cr, s);
  coverage (cr, s, accent);
  cairo_restore (cr);
  text (cr, 32, 365, 175, "80 x 48 coverage map", 11, FALSE, 0x64748b);
  text (cr, 423, 365, 185, "Outline = last accepted scan", 11, FALSE, 0x94a3b8);
  rounded (cr, 28, 390, 584, 114, 12);
  color (cr, 0x1e293b, 1);
  cairo_fill (cr);
  if (s->phase == GUI_PHASE_ENROLL_COMPLETE || s->phase == GUI_PHASE_VERIFY_MATCH)
    pill = "COMPLETE";
  else if (s->phase == GUI_PHASE_ERROR)
    pill = "ERROR";
  else if (s->phase == GUI_PHASE_PREPARING)
    pill = "KEEP CLEAR";
  else if (s->phase == GUI_PHASE_VERIFY_NO_MATCH)
    pill = "NO MATCH";
  else if (s->finger_prompt == GUI_FINGER_LIFT)
    pill = "LIFT FINGER";
  else if (s->finger_prompt == GUI_FINGER_HOLD)
    pill = "HOLD STILL";
  else if (s->finger_prompt == GUI_FINGER_PLACE)
    pill = "PLACE FINGER";
  else if (s->phase == GUI_PHASE_READY)
    pill = "READY";
  double fraction = s->target_stages ? CLAMP ((double) s->accepted_stages / s->target_stages, 0., 1.) : 0;
  g_snprintf (progress, sizeof progress, "%u / %u scans accepted   %.0f%%", s->accepted_stages, s->target_stages, fraction * 100);
  text (cr, 44, 400, 285, progress, 12, FALSE, 0xcbd5e1);
  if (s->retry_count > 0) {
    char badge[40];
    g_snprintf (badge, sizeof badge, "Retry #%u", s->retry_count);
    rounded (cr, 334, 398, 110, 25, 12);
    color (cr, 0xfbbf24, 1);
    cairo_fill (cr);
    text (cr, 345, 403, 95, badge, 12, TRUE, 0x111827);
  }
  rounded (cr, 458, 398, 138, 25, 12);
  color (cr, accent, 1);
  cairo_fill (cr);
  text (cr, 469, 403, 124, pill, 11, TRUE, 0x0b1120);
  rounded (cr, 44, 429, 552, 4, 2);
  color (cr, 0x475569, 1);
  cairo_fill (cr);
  if (fraction > 0) {
    rounded (cr, 44, 429, MAX (4, 552 * fraction), 4, 2);
    color (cr, accent, 1);
    cairo_fill (cr);
  }
  text (cr, 44, 443, 552, s->headline, 17, TRUE, 0xf1f5f9);
  text (cr, 44, 470, 552, s->detail, 12, FALSE, 0xcbd5e1);
  cairo_restore (cr);
}

cairo_status_t
gui_render_to_png (const char *path, int width, int height, const GuiState *state)
{
  cairo_surface_t *surface = cairo_image_surface_create (CAIRO_FORMAT_ARGB32, width, height);
  cairo_t *cr = cairo_create (surface);
  gui_render_canvas (cr, width, height, state);
  cairo_status_t status = cairo_status (cr);
  if (status == CAIRO_STATUS_SUCCESS)
    status = cairo_surface_write_to_png (surface, path);
  cairo_destroy (cr);
  cairo_surface_destroy (surface);
  return status;
}
