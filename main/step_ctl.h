#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

// ------------------------------------------------------------
// Real step tracking on the BHI260AP smart sensor (Bosch BHY2
// firmware uploaded to the sensor hub at boot of this module).
//
// - Lives on the shared system I2C bus (0x28), powered by the
//   AXP2101 ALDO4 rail (1.8 V), enabled only while running.
// - The sensor's own step counter (BHY2_SENSOR_ID_STC) accumulates
//   in the FIFO; a poll task reads it, handles day rollover and
//   persists today's count + 7-day history into the "locked" NVS
//   partition every 15 min.
// - All work happens in the module's own task; the LVGL/UI side
//   only calls step_ctl_today().
// ------------------------------------------------------------

esp_err_t step_ctl_init(void);

// True once the sensor hub firmware is up and counting.
bool step_ctl_ready(void);

// Steps taken today (sensor counter + persisted base).
uint32_t step_ctl_today(void);

#ifdef __cplusplus
}
#endif
