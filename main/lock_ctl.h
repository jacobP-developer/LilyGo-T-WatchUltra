#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

// ------------------------------------------------------------
// Lock-mode service.
//
// Boot flow (RTC memory survives soft reset and deep sleep, is
// lost on power-off — exactly the desired semantics):
//   - Every boot starts the LOCKED watch UI.
//   - If the locked UI fails to come up (crash "upon boot" — the
//     flag is set just before it starts and cleared only once the
//     home screen is fully running), the next boot goes straight
//     to the unlocked UI as a failsafe.
//   - The only way out of locked mode: the hidden button combo
//     UP UP DOWN DOWN UP (UP = AXP2101 PWR short press, DOWN =
//     BOOT button; each press within 500 ms of the previous one,
//     otherwise the sequence resets) opens the PIN UI, and the
//     correct PIN (one attempt) reboots into the unlocked state.
//     A runtime crash later reboots back into locked mode.
// ------------------------------------------------------------

#define LOCK_RTC_MAGIC 0x554B4E4CU // "UNLU"

typedef struct {
    uint32_t magic;
    uint32_t unlock_req;   // set before esp_restart(): next boot is unlocked
    uint32_t lockui_fail;  // set while the locked UI boots; !=0 at boot = crashed
} lock_rtc_t;

// RTC-memory lock state (readable from main.c without init ordering).
lock_rtc_t *lock_ctl_rtc(void);

// Starts the UP-button (PWR) poll task and the combo detector.
esp_err_t lock_ctl_init(void);

// True while the locked UI is the active UI (gates combo detection).
void lock_ctl_set_locked_mode(bool locked);

// Combo detector feeding, called from the button worker (DOWN) and the
// PWR poll task (UP). Returns true when the press was consumed by an
// in-progress sequence (so DOWN DOWN must not trigger "return home").
bool lock_ctl_feed_down(int64_t now_us);
void lock_ctl_feed_up(void);

// Fired (in a worker-task context) when the full combo is entered.
void lock_ctl_set_combo_cb(void (*cb)(void));

// Default PIN if the "locked" NVS partition has none.
#define LOCK_DEFAULT_PIN 6300u

// Idempotent init of the "locked" NVS partition (steps + PIN storage).
esp_err_t locked_nvs_init(void);

// PIN check (one attempt is enforced by the UI, not here).
esp_err_t lock_ctl_verify_pin(uint32_t pin, bool *ok);

// Set the unlock request and reboot into the unlocked UI.
void lock_ctl_unlock_and_reboot(void);

#ifdef __cplusplus
}
#endif
