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
  cairo_translate (cr, -94, -133);
  cairo_scale (cr, 188. / 80, 266. / 48);
  cairo_set_source_surface (cr, heat, 0, 0);
  cairo_pattern_set_filter (cairo_get_source (cr), CAIRO_FILTER_BILINEAR);
  cairo_pattern_set_extend (cairo_get_source (cr), CAIRO_EXTEND_PAD);
  cairo_rectangle (cr, 0, 0, 80, 48);
  cairo_fill (cr);
  cairo_restore (cr);
  cairo_surface_destroy (heat);
}

/* All nine regions are parts of the same fingertip, never compass controls. */
static void
oval (cairo_t *cr, double rx, double ry)
{
  cairo_new_sub_path (cr);
  cairo_save (cr);
  cairo_scale (cr, rx, ry);
  cairo_arc (cr, 0, 0, 1, 0, 2 * PI);
  cairo_restore (cr);
}

static void
band_clip (cairo_t *cr, guint zone, guint band)
{
  /* The same elliptical boundaries drive lit ridges AND the guidance halo. */
  if (band == 0) {
    oval (cr, 36, 48);
    cairo_clip (cr);
    return;
  }
  oval (cr, band == 1 ? 76 : 112, band == 1 ? 100 : 148);
  oval (cr, band == 1 ? 36 : 76, band == 1 ? 48 : 100);
  cairo_set_fill_rule (cr, CAIRO_FILL_RULE_EVEN_ODD);
  cairo_clip (cr);
  cairo_set_fill_rule (cr, CAIRO_FILL_RULE_WINDING);
  double a = -PI / 2 + (zone - 1) * PI / 4;
  cairo_save (cr);
  cairo_scale (cr, 112, 148);
  cairo_move_to (cr, 0, 0);
  cairo_arc (cr, 0, 0, 2, a - PI / 8, a + PI / 8);
  cairo_close_path (cr);
  cairo_restore (cr);
  cairo_clip (cr);
}

static void
ridges (cairo_t *cr, guint rgb, double alpha, double width)
{
  color (cr, rgb, alpha);
  cairo_set_line_width (cr, width);
  cairo_set_line_cap (cr, CAIRO_LINE_CAP_ROUND);
  for (int i = 0; i < 13; i++) {
    double rx = 8 + i * 8, ry = 12 + i * 10.5;
    cairo_move_to (cr, -rx * .72, 12 + ry * .90);
    cairo_curve_to (cr, -rx * 1.1, 12 + ry * .15, -rx, 12 - ry * .9, -rx * .22, 12 - ry);
    cairo_curve_to (cr, rx * .9, 12 - ry * 1.12, rx * 1.1, 12 - ry * .1, rx * .62, 12 + ry * .86);
    if (i >= 2)
      cairo_curve_to (cr, rx * .38, 12 + ry * 1.05, -rx * .42, 12 + ry * 1.08, -rx * .72, 12 + ry * .90);
  }
  cairo_stroke (cr);
}

static void
finger (cairo_t *cr, const GuiState *s, guint accent)
{
  gboolean success = (s->phase == GUI_PHASE_ENROLL_COMPLETE && gui_state_lit_zones (s) == 9) ||
                     s->phase == GUI_PHASE_VERIFY_MATCH;
  gboolean failed = s->phase == GUI_PHASE_VERIFY_NO_MATCH || s->phase == GUI_PHASE_ERROR;
  cairo_save (cr);
  oval (cr, 112, 148);
  cairo_clip (cr);
  color (cr, 0x0d1524, 1);
  cairo_paint (cr);
  cairo_push_group (cr);
  heatmap (cr, s);
  cairo_pop_group_to_source (cr);
  cairo_paint_with_alpha (cr, .10);
  /* #8094b0 at .95: 5.44:1 over slate; >4.5 even over the density glow. */
  ridges (cr, 0x8094b0, .95, 2.6);
  for (guint z = 0; z < 9; z++) {
    for (guint band = z == 0 ? 0 : 1; band <= (z == 0 ? 0u : 2u); band++) {
      double fill = CLAMP (s->sector_fill[z], 0., 1.);
      gboolean lit = z == 0 ? fill >= .99 : fill >= (band == 1 ? .49 : .99);
      cairo_save (cr);
      band_clip (cr, z, band);
      if (success || failed || lit || (z == 0 && fill > 0)) {
        guint rgb = success ? 0x10b981 : failed ? 0xfb7185 : z == 0 ? 0x10b981 : 0x22d3ee;
        double light = success || failed || lit ? 1 : .4 + .5 * fill;
        ridges (cr, rgb, light * .07, 12);
        ridges (cr, rgb, light * .18, 6);
        ridges (cr, rgb, light, 2.8);
      }
      guint target_band = z == 0 ? 0 : fill < .49 ? 1 : 2;
      if (!success && !failed && !lit && z == (guint) s->next_guidance && band == target_band) {
        double pulse = .5 + .5 * sin (g_get_monotonic_time () / 450000.);
        guint rgb = s->retry_active ? 0xfbbf24 : 0x38bdf8;
        color (cr, rgb, .14 + pulse * .08);
        cairo_paint (cr);
        ridges (cr, rgb, .25, 12);
        ridges (cr, rgb, .85 + pulse * .15, 3.4);
      }
      cairo_restore (cr);
    }
  }
  (void) accent;
  cairo_restore (cr);
  cairo_save (cr);
  const double dash[] = {3, 5};
  cairo_set_dash (cr, dash, 2, 0);
  oval (cr, 115, 151);
  color (cr, success ? 0x10b981 : 0x7084a0, .65);
  cairo_set_line_width (cr, 1.2);
  cairo_stroke (cr);
  cairo_restore (cr);
  if (success) {
    cairo_arc (cr, 85, 96, 22, 0, 2 * PI);
    color (cr, 0x059669, 1);
    cairo_fill (cr);
    color (cr, 0xecfdf5, 1);
    cairo_set_line_width (cr, 3);
    cairo_move_to (cr, 75, 96);
    cairo_line_to (cr, 82, 103);
    cairo_line_to (cr, 96, 88);
    cairo_stroke (cr);
  }
}

void
gui_render_canvas (cairo_t *cr, int width, int height, const GuiState *s)
{
  double scale = MIN (width / 640., height / 520.);
  guint accent = s->phase == GUI_PHASE_ENROLL_COMPLETE || s->phase == GUI_PHASE_VERIFY_MATCH ? 0x10b981 :
                 s->phase == GUI_PHASE_ERROR || s->phase == GUI_PHASE_VERIFY_NO_MATCH ? 0xfb7185 :
                 s->retry_active ? 0xfbbf24 : 0x22d3ee;
  char progress[128];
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
  cairo_translate (cr, 320, 219);
  finger (cr, s, accent);
  cairo_restore (cr);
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
  double fraction;
  if (gui_state_coverage_driven (s)) {
    guint pct = gui_state_coverage_percent (s);
    fraction = pct / 100.;
    guint step = gui_state_coverage_step (s);
    const char *label = step == 1 ? "Step 1/3: Finger center" : step == 2 ?
                        "Step 2/3: Around center" : "Step 3/3: Outer edges & tips";
    if (s->phase == GUI_PHASE_ENROLL_COMPLETE)
      label = gui_state_lit_zones (s) == 9 ? "Full fingerprint ready" : "Enrollment limit reached";
    g_snprintf (progress, sizeof progress, "%u%% covered  ·  %s", pct, label);
  } else {
    fraction = CLAMP ((double) s->accepted_stages / MAX (1u, s->target_stages), 0., 1.);
    g_snprintf (progress, sizeof progress, "%u / %u scans accepted   %.0f%%", s->accepted_stages, s->target_stages, fraction * 100);
  }
  text (cr, 44, 372, 552, progress, 12, TRUE, 0xe2e8f0);
  g_snprintf (progress, sizeof progress, "%u / 9 full areas · two rings", gui_state_lit_zones (s));
  text (cr, 44, 403, 285, progress, 12, FALSE, 0xcbd5e1);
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
  text (cr, 44, 443, 552, s->headline, 16, TRUE, 0xf1f5f9);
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
