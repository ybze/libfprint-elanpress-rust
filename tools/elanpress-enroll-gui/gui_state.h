/* SPDX-License-Identifier: LGPL-2.1-or-later */
#pragma once
#include <stdint.h>
#include "fprint.h"
#include "elanpress-coverage.h"

typedef enum {
  GUI_PHASE_CONNECTING, GUI_PHASE_PREPARING, GUI_PHASE_READY, GUI_PHASE_ENROLLING,
  GUI_PHASE_ENROLL_COMPLETE, GUI_PHASE_VERIFYING, GUI_PHASE_VERIFY_MATCH,
  GUI_PHASE_VERIFY_NO_MATCH, GUI_PHASE_ERROR
} GuiPhase;
typedef enum { GUI_FINGER_NONE, GUI_FINGER_PLACE, GUI_FINGER_HOLD, GUI_FINGER_LIFT } GuiFingerPrompt;
typedef enum {
  GUI_GUIDANCE_CENTER, GUI_GUIDANCE_UP, GUI_GUIDANCE_UP_RIGHT, GUI_GUIDANCE_RIGHT,
  GUI_GUIDANCE_DOWN_RIGHT, GUI_GUIDANCE_DOWN, GUI_GUIDANCE_DOWN_LEFT,
  GUI_GUIDANCE_LEFT, GUI_GUIDANCE_UP_LEFT, GUI_GUIDANCE_COMPLETE
} GuiGuidance;
typedef enum {
  GUI_RETRY_NONE, GUI_RETRY_DUPLICATE, GUI_RETRY_LOW_CONTACT,
  GUI_RETRY_TOO_SHORT, GUI_RETRY_BLURRY, GUI_RETRY_OTHER
} GuiRetryReason;
typedef struct {
  GuiPhase phase;
  GuiFingerPrompt finger_prompt;
  char finger_name[32];
  uint32_t accepted_stages, target_stages;
  uint8_t coverage_grid[80 * 48];
  double sector_fill[9];
  gboolean has_last_pose;
  double last_x, last_y, last_angle_deg;
  /* Target uncovered map zone, never a physical finger-slide command. */
  GuiGuidance next_guidance;
  char headline[128], detail[256];
  gboolean last_verify_matched;
  uint32_t retry_count;
  gboolean retry_active;
  GuiRetryReason retry_reason;
  gint64 retry_us; /* Rejected press micro-shake, independent of accepted progress. */
  gboolean retry_border, preparing_verify;
  gint64 feedback_us; /* Completed press pulse; no GTK dependency. */
  double progress_from;
  gint64 progress_us; /* UI-only bar animation; never changes telemetry. */
} GuiState;

void gui_state_init (GuiState *s, const char *finger_name, uint32_t target_stages);
void gui_state_begin_prepare (GuiState *s, gboolean verifying);
void gui_state_apply_progress_print (GuiState *s, int completed_stages, FpPrint *print);
void gui_state_apply_coverage (GuiState *s, guint accepted, GuiGuidance guidance, const double sectors[9]);
void gui_state_apply_retry (GuiState *s, GuiGuidance guidance, const char *reason);
void gui_state_apply_retry_message (GuiState *s, const char *raw_message);
void gui_state_apply_finger_status (GuiState *s, FpFingerStatusFlags status);
const char *gui_guidance_label (GuiGuidance guidance);
gboolean gui_state_coverage_driven (const GuiState *s);
guint gui_state_lit_zones (const GuiState *s);
guint gui_state_coverage_percent (const GuiState *s);
guint gui_state_coverage_step (const GuiState *s);
double gui_state_progress_fraction (const GuiState *s);
void gui_state_enroll_complete (GuiState *s);
