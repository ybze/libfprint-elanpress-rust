/* SPDX-License-Identifier: LGPL-2.1-or-later */
#pragma once
#include "gui_state.h"
/* Synthetic only: no FpContext, USB, device, GTK or display access. */
FpPrint *gui_demo_progress (guint stage);
void gui_demo_state (GuiState *s, const char *finger_name, guint stage);
