/* SPDX-License-Identifier: LGPL-2.1-or-later */
#pragma once
#include <cairo.h>
#include "gui_state.h"

void gui_render_canvas (cairo_t *cr, int width, int height, const GuiState *state);
cairo_status_t gui_render_to_png (const char *path, int width, int height, const GuiState *state);
