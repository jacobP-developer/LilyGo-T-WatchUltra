#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

// ------------------------------------------------------------
// Side buttons (DOWN = BOOT / GPIO0, UP = AXP2101 PWR button).
//
// DOWN (BOOT, GPIO0):
//   - Debounced falling-edge interrupt (active low), every press
//     is reported to the worker task.
//   - Double-press within 500 ms triggers the "home" callback
//     (default: ui_home() of the unlocked UI; the locked UI
//     installs its own while active).
//   - A registered press callback (the locked-mode combo detector)
//     gets every press FIRST; if it consumes the press, the
//     double-press logic is skipped for that press. This is what
//     keeps the DOWN DOWN inside the UP UP DOWN DOWN UP unlock
//     combo from being mistaken for "return to home".
//
// UP (PWR button): short-press IRQ latched by the AXP2101
//   (PEK_SHORT), polled by lock_ctl. Long press is left to the
//   PMU hardware (6 s = power off).
// ------------------------------------------------------------

// Called on every debounced DOWN press with the press timestamp.
// Return true to consume the press (no double-press handling).
typedef bool (*button_press_cb_t)(int64_t now_us);
typedef void (*button_home_cb_t)(void);

esp_err_t button_ctl_init(void);

void button_ctl_set_press_cb(button_press_cb_t cb);
// NULL restores the default (unlocked) home behaviour.
void button_ctl_set_home_cb(button_home_cb_t cb);

// Default home action (unlocked UI).
void default_home_cb(void);

#ifdef __cplusplus
}
#endif
