#pragma once

#include <stdbool.h>
#include "esp_err.h"
#include "esp_lcd_types.h"
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

// ------------------------------------------------------------
// Multi-tier power management (AXP2101 + ESP32-S3).
//
//  Sleep      : brightness to 0, ESP32-S3 light sleep, wake on BOOT
//               (GPIO0) or touch interrupt (GPIO12) via EXT1.
//  Shutdown   : AXP2101 PWR_OFF (reg 0x10 bit0). All power channels
//               drop; the PMU's VRTC/always-on domain keeps the
//               PCF85063A ticking. Wake: press the power button ~1 s.
//               ~77 uA PMU draw ~ 1.8 mAh/day.
//  Cold shut. : BATFET off (reg 0x12 bit3) disconnects the battery -
//               truly 0 draw. Wake: reconnect USB/battery power.
// ------------------------------------------------------------

esp_err_t power_ctl_init(esp_lcd_panel_handle_t panel);

// Screen off + light sleep. Stops any active radio first (light sleep is
// impossible with Wi-Fi/BLE up). Returns after the device wakes.
esp_err_t power_screen_sleep(void);

// True while the screen is off / device asleep.
bool power_is_sleeping(void);

// Start the auto-sleep monitor: a background task that light-sleeps the
// watch after 15 s without touch/button activity. Shared by the locked
// and unlocked UIs. Call once after the LVGL display exists.
esp_err_t power_ctl_autosleep_start(lv_display_t *disp);

// Feed user activity to the auto-sleep monitor. Physical buttons are not
// LVGL input devices, so their presses never reset the inactivity timer
// on their own - button handlers must call this.
void power_ctl_note_activity(void);

// Enable/disable the auto-sleep inactivity monitor (persisted in NVS).
// The manual Sleep button is unaffected. Default: enabled.
void power_ctl_autosleep_set_enabled(bool enabled);
bool power_ctl_autosleep_is_enabled(void);

// PMU shutdown. keep_battery=true: normal shutdown, RTC domain stays
// powered. keep_battery=false: also opens BATFET (battery disconnected).
void power_shutdown(bool keep_battery);

// Screen brightness, 0..100 % (via the CO5300's internal brightness
// register). Used by the quick-settings shade slider.
void power_set_brightness(uint8_t percent);
uint8_t power_get_brightness(void);

#ifdef __cplusplus
}
#endif
