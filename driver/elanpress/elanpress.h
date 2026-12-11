/* SPDX-License-Identifier: LGPL-2.1-or-later
 * ELAN no-pre-scan USB transport; matching lives exclusively in the Rust core.
 * Based on Filip Spanne's 2026 elanpress driver.
 */
#pragma once

#include "fpi-device.h"
#include "fpi-usb-transfer.h"
#include "elanpress_core.h"

#define ELANPRESS_EP_CMD_OUT 0x01
#define ELANPRESS_EP_CMD_IN  0x83
#define ELANPRESS_EP_IMG_IN  0x82
#define ELANPRESS_CMD_TIMEOUT 5000
#define ELANPRESS_FRAME_TIMEOUT 2000
#define ELANPRESS_BURST_POLL_MS 5
#define ELANPRESS_BURST_MAX_FRAMES 26
#define ELANPRESS_BURST_MAX_MS 650
#define ELANPRESS_FINGER_OFF_FRAMES 10
#define ELANPRESS_ENROLL_STAGES 100 /* PercentComplete, not patch count. */
#define ELANPRESS_MATCH_MAX_RETRIES 3
#define ELANPRESS_PRINT_VERSION 2
#define ELANPRESS_WIDTH 150
#define ELANPRESS_HEIGHT 52
#define ELANPRESS_PIXELS (ELANPRESS_WIDTH * ELANPRESS_HEIGHT)
#define ELANPRESS_GRID_SIZE (80 * 48)

G_DECLARE_FINAL_TYPE (FpiDeviceElanPress, fpi_device_elanpress, FPI,
                      DEVICE_ELANPRESS, FpDevice);
