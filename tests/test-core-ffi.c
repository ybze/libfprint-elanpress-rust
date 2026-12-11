/* Offline, deterministic end-to-end C consumer. No hardware or biometric files. */
#include "elanpress_core.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

_Static_assert (ELANPRESS_CORE_API_VERSION == 2, "ABI v2");
_Static_assert (sizeof (ElanpressEnrollReport) == 88, "ABI v2 report layout");
_Static_assert (offsetof (ElanpressEnrollReport, sector_fill) == 44, "ABI v2 sector offset");
_Static_assert (ELANPRESS_ENROLL_OUTCOME_COMPLETED == 1, "ABI v2 outcome");

#define NPIX (150 * 52)
#define NFRAMES 5
static uint16_t frames[NPIX * NFRAMES];
static uint8_t grid[80 * 48];
static const uint32_t times[NFRAMES] = {160, 180, 200, 220, 240};

static void
ridges (float angle, float dx, float dy, int other, int mirror)
{
  float s = sinf (angle * 3.14159265358979323846f / 180.0f);
  float c = cosf (angle * 3.14159265358979323846f / 180.0f);
  for (int y = 0; y < 52; y++)
    for (int x = 0; x < 150; x++)
      {
        float xx = (mirror ? 149 - x : x) - 74.5f - dx;
        float yy = y - 25.5f - dy;
        float u = c * xx + s * yy, v = -s * xx + c * yy;
        float bump = 0.6f * expf (-((u + 27) * (u + 27) + (v - 6) * (v - 6)) / 150)
          - 0.4f * expf (-((u - 38) * (u - 38) + (v + 8) * (v + 8)) / 100);
        float phase = other ? v / 7 + 0.003f * u * u
          : u / 9 + 0.0017f * v * v + 0.0008f * u * v + bump;
        frames[y * 150 + x] = (uint16_t) lroundf (4000 + 500 * sinf (6.283185307179586f * phase)
          + 110 * sinf (u * 1.4f + v * 0.7f) * cosf (u * 0.04f + v * 0.12f));
      }
  for (int k = 1; k < NFRAMES; k++)
    memcpy (frames + k * NPIX, frames, NPIX * sizeof (uint16_t));
}

static void
mosaic_flow (void)
{
  assert (elanpress_enroll_new (149, 52, 2) == NULL);
  ElanpressEnrollSession *coverage = elanpress_enroll_new (150, 52, 0);
  assert (coverage);
  ridges (0, 0, 0, 0, 0);
  ElanpressEnrollReport coverage_report = {0};
  assert (elanpress_enroll_feed_frames (coverage, frames, times, NFRAMES, NULL,
                                      &coverage_report, NULL, 0) == ELANPRESS_STATUS_OK);
  assert (coverage_report.target_patches == 0 && coverage_report.accepted_patches == 1);
  assert (coverage_report.outcome == ELANPRESS_ENROLL_OUTCOME_ACCEPTED);
  elanpress_enroll_free (coverage);
  assert (elanpress_enroll_new (150, 52, 33) == NULL);
  assert (elanpress_enroll_new (150, 52, 29) == NULL);
  ElanpressEnrollSession *max_target = elanpress_enroll_new (150, 52, 28);
  assert (max_target);
  elanpress_enroll_free (max_target);
  ElanpressEnrollSession *session = elanpress_enroll_new (150, 52, 2);
  assert (session);
  ElanpressEnrollReport report = {0};
  uint8_t *blob = NULL;
  size_t len = 0;
  assert (elanpress_enroll_export_template (session, &blob, &len) == ELANPRESS_STATUS_INVALID_ARG);
  assert (blob == NULL && len == 0);
  ridges (0, 0, 0, 0, 0);
  assert (elanpress_enroll_feed_frames (session, frames, times, NFRAMES, NULL, &report, grid, 1) == ELANPRESS_STATUS_INVALID_ARG);
  assert (elanpress_enroll_feed_frames (session, frames, times, SIZE_MAX, NULL, &report, NULL, 0) == ELANPRESS_STATUS_INVALID_ARG);
  assert (elanpress_enroll_feed_frames (NULL, frames, times, NFRAMES, NULL, &report, NULL, 0) == ELANPRESS_STATUS_INVALID_ARG);
  assert (elanpress_enroll_feed_frames (session, NULL, times, NFRAMES, NULL, &report, NULL, 0) == ELANPRESS_STATUS_INVALID_ARG);
  assert (elanpress_enroll_feed_frames (session, frames, NULL, NFRAMES, NULL, &report, NULL, 0) == ELANPRESS_STATUS_INVALID_ARG);
  assert (elanpress_enroll_feed_frames (session, frames, times, NFRAMES, NULL, NULL, NULL, 0) == ELANPRESS_STATUS_INVALID_ARG);
  assert (elanpress_enroll_feed_frames (session, frames, times, NFRAMES, NULL, &report, grid, sizeof grid) == ELANPRESS_STATUS_OK);
  assert (report.outcome == ELANPRESS_ENROLL_OUTCOME_ACCEPTED);
  assert (report.accepted_patches == 1 && report.target_patches == 2);
  assert (report.canvas_x == 0 && report.canvas_y == 0 && report.canvas_angle_deg == 0);
  assert (report.grid_width == 80 && report.grid_height == 48);
  assert (report.next_guidance == ELANPRESS_GUIDANCE_CENTER);
  unsigned covered = 0;
  for (size_t i = 0; i < sizeof grid; i++) covered += grid[i] != 0;
  assert (covered > 300);
  /* Clean disconnected regions are accepted, not identity-screened at enrollment.
   * Keep this separate from the genuine-only verification gallery below. */
  ElanpressEnrollSession *disconnected = elanpress_enroll_new (150, 52, 3);
  assert (disconnected);
  assert (elanpress_enroll_feed_frames (disconnected, frames, times, NFRAMES, NULL, &report, NULL, 0) == ELANPRESS_STATUS_OK);
  assert (elanpress_enroll_feed_frames (disconnected, frames, times, NFRAMES, NULL, &report, NULL, 0) == ELANPRESS_STATUS_OK);
  assert (report.outcome == ELANPRESS_ENROLL_OUTCOME_ACCEPTED && report.accepted_patches == 2);
  assert (elanpress_enroll_feed_frames (disconnected, frames, times, NFRAMES, NULL, &report, NULL, 0) == ELANPRESS_STATUS_OK);
  assert (report.outcome == ELANPRESS_ENROLL_OUTCOME_RETRY_MOVE_FINGER && report.accepted_patches == 2);
  ridges (0, 0, 0, 1, 0);
  assert (elanpress_enroll_feed_frames (disconnected, frames, times, NFRAMES, NULL, &report, NULL, 0) == ELANPRESS_STATUS_OK);
  assert (report.outcome == ELANPRESS_ENROLL_OUTCOME_COMPLETED && report.match_score <= 0.70f);
  assert (report.accepted_patches == 3);
  elanpress_enroll_free (disconnected);
  memset (frames, 0, sizeof frames);
  assert (elanpress_enroll_feed_frames (session, frames, times, NFRAMES, NULL, &report, NULL, 0) == ELANPRESS_STATUS_OK);
  assert (report.outcome == ELANPRESS_ENROLL_OUTCOME_RETRY_QUALITY);
  assert (report.canvas_x == 0 && report.canvas_y == 0 && report.canvas_angle_deg == 0);
  ridges (3, 2, 9, 0, 0);
  assert (elanpress_enroll_feed_frames (session, frames, times, NFRAMES, NULL, &report, grid, sizeof grid) == ELANPRESS_STATUS_OK);
  assert (report.outcome == ELANPRESS_ENROLL_OUTCOME_COMPLETED);
  assert (report.accepted_patches == 2 && report.novel_ratio >= 0.12f);
  assert (report.next_guidance == ELANPRESS_GUIDANCE_COMPLETE);
  /* Matcher returns the inverse of the synthetic image transform. */
  assert (fabsf (report.canvas_y + 9) < 2 && fabsf (report.canvas_angle_deg + 3) < 2);
  assert (elanpress_enroll_export_template (session, &blob, &len) == ELANPRESS_STATUS_OK);
  assert (len == 17628 && memcmp (blob, "EPTPL001", 8) == 0);
  ElanpressTemplate *tpl = NULL;
  blob[len / 2] ^= 1;
  assert (elanpress_template_from_bytes (blob, len, &tpl) == ELANPRESS_STATUS_INVALID_ARG && tpl == NULL);
  blob[len / 2] ^= 1;
  assert (elanpress_template_from_bytes (blob, len - 1, &tpl) == ELANPRESS_STATUS_INVALID_ARG && tpl == NULL);
  assert (elanpress_template_from_bytes (NULL, len, &tpl) == ELANPRESS_STATUS_INVALID_ARG);
  assert (elanpress_template_from_bytes (blob, SIZE_MAX, &tpl) == ELANPRESS_STATUS_INVALID_ARG);
  assert (elanpress_template_from_bytes (blob, len, &tpl) == ELANPRESS_STATUS_OK && tpl);
  assert (elanpress_template_patch_count (tpl) == 2);
  assert (elanpress_template_patch_count (NULL) == 0);
  /* Template owns its reconstruction independently of the source/session. */
  elanpress_buffer_free (blob, len);
  elanpress_enroll_free (session);
  ridges (0, 0, 0, 0, 0);
  ElanpressVerifyReport verify = {0};
  assert (elanpress_template_verify_frames (tpl, frames, times, NFRAMES, NULL, 2, &verify) == ELANPRESS_STATUS_OK);
  assert (verify.matched && verify.quality_ok && verify.score > 0.70f && verify.consistent_neighbors >= 1);
  assert (verify.best_patch_index >= 0 && verify.best_patch_index < 2);
  assert (verify.overlap_pixels >= 1800);
  ridges (0, 0, 0, 1, 0);
  assert (elanpress_template_verify_frames (tpl, frames, times, NFRAMES, NULL, 1, &verify) == ELANPRESS_STATUS_OK);
  assert (!verify.matched);
  ridges (0, 0, 0, 0, 1);
  assert (elanpress_template_verify_frames (tpl, frames, times, NFRAMES, NULL, 2, &verify) == ELANPRESS_STATUS_OK);
  assert (!verify.matched);
  assert (elanpress_template_verify_frames (tpl, frames, times, 0, NULL, 1, &verify) == ELANPRESS_STATUS_INVALID_ARG);
  elanpress_template_free (tpl);
  elanpress_template_free (NULL);
  elanpress_enroll_free (NULL);
  elanpress_buffer_free (NULL, 0);
}

int
main (void)
{
  assert (elanpress_core_api_version () == ELANPRESS_CORE_API_VERSION);
  const uint8_t raw[12] = {10, 0, 20, 0, 30, 0, 40, 0, 50, 0, 60, 0};
  uint16_t out[6] = {0};
  assert (elanpress_core_rotate_frame (raw, sizeof raw, 3, 2, out, 6) == ELANPRESS_STATUS_OK);
  assert (out[0] == 10 && out[1] == 30 && out[2] == 50);
  assert (out[3] == 20 && out[4] == 40 && out[5] == 60);
  assert (elanpress_core_rotate_frame (NULL, sizeof raw, 3, 2, out, 6) == ELANPRESS_STATUS_INVALID_ARG);
  assert (elanpress_core_rotate_frame (raw, sizeof raw - 2, 3, 2, out, 6) == ELANPRESS_STATUS_INVALID_ARG);
  uint16_t bg[4] = {1000, 1000, 1000, 1000};
  uint16_t touched[4] = {4000, 4000, 1000, 1000};
  TouchStats stats = {0};
  assert (elanpress_core_measure_touch (touched, bg, 4, 1200, 0.25f, &stats) == ELANPRESS_STATUS_OK);
  assert (stats.has_touch && fabsf (stats.coverage - 0.5f) < 1e-5f);
  assert (fabsf (stats.mean_delta - 1500) < 1e-3f);
  float diff = -1;
  assert (elanpress_core_frame_diff (touched, bg, 4, &diff) == ELANPRESS_STATUS_OK);
  assert (fabsf (diff - 1500) < 1e-3f);
  mosaic_flow ();
  puts ("PASS: M0 ABI and M3 enrollment/codec/verification/ownership");
  return 0;
}
