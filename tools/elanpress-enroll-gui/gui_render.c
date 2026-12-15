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

static PangoLayout *
layout_new (cairo_t *cr, const char *value, int size, PangoWeight weight)
{
  PangoLayout *layout = pango_cairo_create_layout (cr);
  PangoFontDescription *font = pango_font_description_new ();
  pango_font_description_set_family (font, "Sans");
  pango_font_description_set_absolute_size (font, size * PANGO_SCALE);
  pango_font_description_set_weight (font, weight);
  pango_layout_set_font_description (layout, font);
  pango_font_description_free (font);
  pango_layout_set_text (layout, value, -1);
  return layout;
}

static void
text (cairo_t *cr, double y, const char *value, int size, PangoWeight weight, guint rgb)
{
  g_autoptr(PangoLayout) layout = layout_new (cr, value, size, weight);
  pango_layout_set_width (layout, 440 * PANGO_SCALE);
  pango_layout_set_alignment (layout, PANGO_ALIGN_CENTER);
  pango_layout_set_wrap (layout, PANGO_WRAP_WORD_CHAR);
  pango_layout_set_height (layout, -2);
  pango_layout_set_ellipsize (layout, PANGO_ELLIPSIZE_END);
  color (cr, rgb, 1);
  cairo_move_to (cr, 40, y);
  pango_cairo_show_layout (cr, layout);
  cairo_new_path (cr);
}

static void
oval (cairo_t *cr, double rx, double ry)
{
  cairo_new_sub_path (cr);
  cairo_save (cr);
  cairo_scale (cr, rx, ry);
  cairo_arc (cr, 0, 0, 1, 0, 2 * PI);
  cairo_restore (cr);
}

/* One core and four cardinal quadrants, sharing exactly the same three bands
 * for credited ridges and the next uncovered target. Diagonals are not regions. */
static void
band_clip (cairo_t *cr, guint zone, guint band)
{
  const double rx[] = {26, 43, 60, 78}, ry[] = {36, 59, 82, 106};
  oval (cr, rx[band], ry[band]);
  if (band == 0) {
    cairo_clip (cr);
    return;
  }
  oval (cr, rx[band - 1], ry[band - 1]);
  cairo_set_fill_rule (cr, CAIRO_FILL_RULE_EVEN_ODD);
  cairo_clip (cr);
  cairo_set_fill_rule (cr, CAIRO_FILL_RULE_WINDING);
  double a = -PI / 2 + (zone - 1) * PI / 4;
  cairo_save (cr);
  cairo_scale (cr, 78, 106);
  cairo_move_to (cr, 0, 0);
  cairo_arc (cr, 0, 0, 2, a - PI / 4, a + PI / 4);
  cairo_close_path (cr);
  cairo_restore (cr);
  cairo_clip (cr);
}

/* Analytic organic ovals, drawn as tangent-continuous cubic Beziers. The
 * asymmetric arch and rounded base have no polygonal turns, including at the
 * seam. Three short outer ridge breaks give the glyph natural rounded ends. */
static void
ridge_point (double a, double rx, double ry, double *x, double *y, double *dx, double *dy)
{
  *x = rx * (sin (a) + .055 * sin (2 * a));
  *y = -ry * cos (a) + .025 * ry * sin (a);
  *dx = rx * (cos (a) + .11 * cos (2 * a));
  *dy = ry * sin (a) + .025 * ry * cos (a);
}

static void
ridges (cairo_t *cr, guint rgb)
{
  color (cr, rgb, 1);
  cairo_set_line_width (cr, 3.0);
  cairo_set_line_cap (cr, CAIRO_LINE_CAP_ROUND);
  cairo_set_line_join (cr, CAIRO_LINE_JOIN_ROUND);
  for (guint i = 0; i < 11; i++) {
    double rx = 6 + 7 * i, ry = 8 + 9.6 * i;
    double start = i < 8 ? 0 : 2.35 + .22 * (i - 8);
    double span = 2 * PI - (i < 8 ? 0 : .20);
    double step = span / 32;
    double x, y, dx, dy;
    ridge_point (start, rx, ry, &x, &y, &dx, &dy);
    cairo_move_to (cr, x, y);
    for (guint j = 1; j <= 32; j++) {
      double nx, ny, ndx, ndy;
      ridge_point (start + j * step, rx, ry, &nx, &ny, &ndx, &ndy);
      cairo_curve_to (cr, x + dx * step / 3, y + dy * step / 3,
                      nx - ndx * step / 3, ny - ndy * step / 3, nx, ny);
      x = nx; y = ny; dx = ndx; dy = ndy;
    }
    if (i < 8)
      cairo_close_path (cr);
  }
  cairo_stroke (cr);
}

static void
direction (cairo_t *cr, GuiGuidance target, guint rgb)
{
  if (target != GUI_GUIDANCE_UP && target != GUI_GUIDANCE_RIGHT &&
      target != GUI_GUIDANCE_DOWN && target != GUI_GUIDANCE_LEFT)
    return;
  double a = -PI / 2 + (target - 1) * PI / 4;
  cairo_save (cr);
  cairo_translate (cr, cos (a) * 90, sin (a) * 118);
  cairo_rotate (cr, a);
  color (cr, rgb, 1);
  cairo_set_line_width (cr, 2);
  cairo_move_to (cr, -3, -4);
  cairo_line_to (cr, 1, 0);
  cairo_line_to (cr, -3, 4);
  cairo_stroke (cr);
  cairo_restore (cr);
}

static void
finger (cairo_t *cr, const GuiState *s, double pulse)
{
  gboolean success = s->phase == GUI_PHASE_ENROLL_COMPLETE || s->phase == GUI_PHASE_VERIFY_MATCH;
  gboolean failed = s->phase == GUI_PHASE_VERIFY_NO_MATCH || s->phase == GUI_PHASE_ERROR;
  gboolean enrolling = s->phase == GUI_PHASE_ENROLLING;
  if (success || failed) {
    ridges (cr, success ? 0x16a34a : 0xdc2626);
  } else {
    ridges (cr, 0xcbd5e1);
    for (guint z = 0; z < 9; z += z == 0 ? 1 : 2) {
      double fill = CLAMP (s->sector_fill[z], 0., 1.);
      guint target_band = z == 0 ? 0 : MIN (3u, (guint) floor ((fill + .001) * 3) + 1);
      for (guint band = z == 0 ? 0 : 1; band <= (z == 0 ? 0u : 3u); band++) {
        gboolean lit = z == 0 ? fill >= .99 : fill + .001 >= band / 3.;
        cairo_save (cr);
        band_clip (cr, z, band);
        if (enrolling && !lit && z == (guint) s->next_guidance && band == target_band) {
          color (cr, s->retry_active ? 0xfef3c7 : 0xdbeafe,
                 s->retry_active ? .85 + .15 * pulse : .65 + .25 * pulse);
          cairo_paint (cr);
          guint tint = s->retry_active ? 0xd97706 :
                       ((guint) (37 + 22 * pulse) << 16) | ((guint) (99 + 31 * pulse) << 8) | (guint) (235 + 11 * pulse);
          ridges (cr, tint);
        }
        if (lit || (z == 0 && fill > 0)) {
          if (z == 0 && !lit) {
            double scale = .35 + .65 * fill;
            oval (cr, 26 * scale, 36 * scale);
            cairo_clip (cr);
          }
          ridges (cr, 0x16a34a);
        }
        cairo_restore (cr);
      }
    }
    if (enrolling)
      direction (cr, s->next_guidance, s->retry_active ? 0xd97706 : 0x0067c0);
  }
  /* Accepted presses pulse once; retries use their own timestamp and never
   * replay the acceptance ring. Animation does not affect coverage telemetry. */
  double t = s->progress_us ? (g_get_monotonic_time () - s->progress_us) / 1000000. : 1;
  if (enrolling && !s->retry_active && t >= 0 && t < .28) {
    oval (cr, 78 + 12 * t / .28, 106 + 12 * t / .28);
    color (cr, 0x16a34a, .28 * (1 - t / .28));
    cairo_set_line_width (cr, 1.5);
    cairo_stroke (cr);
  }
  if (success) {
    cairo_arc (cr, 63, 82, 17.5, 0, 2 * PI);
    color (cr, 0xf9fafb, 1);
    cairo_set_line_width (cr, 3);
    cairo_stroke (cr);
    cairo_arc (cr, 63, 82, 16, 0, 2 * PI);
    color (cr, 0x16a34a, 1);
    cairo_fill (cr);
    color (cr, 0xffffff, 1);
    cairo_set_line_width (cr, 2.5);
    cairo_move_to (cr, 56, 82);
    cairo_line_to (cr, 61, 87);
    cairo_line_to (cr, 71, 77);
    cairo_stroke (cr);
  }
}

static void
live_status (cairo_t *cr, const GuiState *s, double pulse)
{
  const char *value = "Keep finger off sensor...";
  guint rgb = 0x6b7280, dot = 0x9ca3af;
  double alpha = 1;
  if (s->phase == GUI_PHASE_ENROLL_COMPLETE || s->phase == GUI_PHASE_VERIFY_MATCH) {
    value = s->phase == GUI_PHASE_ENROLL_COMPLETE ? "Fingerprint saved" : "Match confirmed";
    rgb = 0x15803d; dot = 0x16a34a;
  } else if (s->phase == GUI_PHASE_VERIFY_NO_MATCH || s->phase == GUI_PHASE_ERROR) {
    value = s->phase == GUI_PHASE_ERROR ? "Action stopped" : "Not recognized — try again";
    rgb = 0xb91c1c; dot = 0xdc2626;
  } else if (s->phase == GUI_PHASE_READY && !s->retry_active) {
    value = "Ready to enroll or verify";
  } else if (s->phase != GUI_PHASE_PREPARING && s->phase != GUI_PHASE_CONNECTING) {
    value = "Place your finger on the sensor";
    rgb = dot = 0x0067c0;
    alpha = .65 + .35 * pulse;
    if (s->finger_prompt == GUI_FINGER_HOLD) {
      value = "Hold steady...";
      alpha = 1;
    } else if (s->finger_prompt == GUI_FINGER_LIFT) {
      value = s->retry_active ? "Lift your finger, then adjust" : "Lift your finger";
      rgb = dot = 0x111827;
      alpha = 1;
    }
    if (s->retry_active)
      rgb = dot = 0xb45309;
  }
  g_autoptr(PangoLayout) layout = layout_new (cr, value, 15, PANGO_WEIGHT_SEMIBOLD);
  int w, h;
  pango_layout_get_pixel_size (layout, &w, &h);
  double x = (520 - (w + 21)) / 2.;
  color (cr, dot, alpha);
  cairo_arc (cr, x + 4.5, 394 + h / 2., 4.5, 0, 2 * PI);
  cairo_fill (cr);
  color (cr, rgb, 1);
  cairo_move_to (cr, x + 21, 394);
  pango_cairo_show_layout (cr, layout);
  cairo_new_path (cr);
}

void
gui_render_canvas (cairo_t *cr, int width, int height, const GuiState *s)
{
  color (cr, 0xf9fafb, 1);
  cairo_paint (cr);
  double scale = MIN (width / 520., height / 504.);
  if (scale <= 0)
    return;
  cairo_save (cr);
  cairo_translate (cr, (width - 520 * scale) / 2, (height - 504 * scale) / 2);
  cairo_scale (cr, scale, scale);
  gboolean success = s->phase == GUI_PHASE_ENROLL_COMPLETE || s->phase == GUI_PHASE_VERIFY_MATCH;
  gboolean failed = s->phase == GUI_PHASE_ERROR || s->phase == GUI_PHASE_VERIFY_NO_MATCH;
  gboolean verifying = s->preparing_verify || s->phase == GUI_PHASE_VERIFYING ||
                       s->phase == GUI_PHASE_VERIFY_MATCH || s->phase == GUI_PHASE_VERIFY_NO_MATCH;
  guint title = success ? 0x15803d : failed ? 0xb91c1c : s->retry_active ? 0xb45309 : 0x111827;
  double pulse = .5 + .5 * sin (g_get_monotonic_time () / 450000.);
  text (cr, 28, s->headline, 22, PANGO_WEIGHT_BOLD, title);
  text (cr, 62, s->detail, 14, PANGO_WEIGHT_NORMAL, 0x4b5563);
  cairo_save (cr);
  double t = s->retry_us ? (g_get_monotonic_time () - s->retry_us) / 1000000. : 1;
  double dx = s->retry_active && t >= 0 && t < .28 ? sin (t * 28) * exp (-t * 10) * 6.0 : 0;
  cairo_translate (cr, 260 + dx, 248);
  finger (cr, s, pulse);
  cairo_restore (cr);
  live_status (cr, s, pulse);
  if (!verifying && s->phase != GUI_PHASE_READY) {
    rounded (cr, 130, 438, 260, 5, 2.5);
    color (cr, 0xe5e7eb, 1);
    cairo_fill_preserve (cr);
    cairo_save (cr);
    cairo_clip (cr);
    double fraction = gui_state_progress_fraction (s);
    if (fraction > 0) {
      rounded (cr, 130, 438, MAX (5, 260 * fraction), 5, 2.5);
      color (cr, success ? 0x16a34a : s->retry_active ? 0xd97706 : 0x0067c0, 1);
      cairo_fill (cr);
    }
    cairo_restore (cr);
  }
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
